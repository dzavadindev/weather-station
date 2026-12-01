#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include "driver/rmt_rx.h"
#include "driver/spi_common.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

#define MISO_PIN 13
#define MOSI_PIN 12
#define SCLK_PIN 11
#define CS_PIN   10
#define GD0_PIN  8

// Trial values: verify the module crystal and transmitter settings before relying on captures.
// "433 MHz" often refers to 433.92 MHz; 433.000 MHz is a different channel.
#define RADIO_XOSC_HZ 26000000U
#define RADIO_CENTER_HZ 433920000U
#define RADIO_MDMCFG4 0x47 // 406.25 kHz RX bandwidth, data-rate exponent 7 (26 MHz XOSC)
#define RADIO_MDMCFG3 0x83 // ~4.798 kBaud data-rate mantissa (26 MHz XOSC)

#define RMT_RESOLUTION_HZ 1000000
#define RMT_IDLE_TIMEOUT_NS 10000000
#define CAPTURE_SYMBOLS 1024


/**
 * @brief Read one CC1101 status register over SPI and print the SPI exchange.
 * @param[in] radio SPI device handle for the radio.
 * @param[in] address Status-register address (without SPI read/burst bits).
 * @return Register value; SPI failures abort via ESP_ERROR_CHECK.
 */
static uint8_t read_status_register(spi_device_handle_t radio, uint8_t address)
{
    spi_transaction_t transaction = {
        .flags = SPI_TRANS_USE_TXDATA | SPI_TRANS_USE_RXDATA,
        .length = 16,                  // Command byte + response byte
    };
    transaction.tx_data[0] = 0xC0 | address; // CC1101 status-register read
    transaction.tx_data[1] = 0x00;           // Clock out the response

    ESP_ERROR_CHECK(spi_device_polling_transmit(radio, &transaction));
    printf("SPI TX: %02X %02X | RX: %02X %02X\n",
           transaction.tx_data[0], transaction.tx_data[1],
           transaction.rx_data[0], transaction.rx_data[1]);
    return transaction.rx_data[1];
}


/**
 * @brief Write one byte to a CC1101 configuration register.
 * @param[in] radio SPI device handle for the radio.
 * @param[in] address Configuration-register address (without SPI command bits).
 * @param[in] value Byte to write.
 * @return ESP-IDF SPI result, not the CC1101 chip-status byte.
 */
static esp_err_t write_config_register(
    spi_device_handle_t radio, uint8_t address, uint8_t value)
{
    spi_transaction_t transaction = {
        .flags = SPI_TRANS_USE_TXDATA,
        .length = 16,
    };
    transaction.tx_data[0] = address; // Single write: read and burst bits are clear
    transaction.tx_data[1] = value;

    return spi_device_polling_transmit(radio, &transaction);
}


/**
 * @brief Set up SPI2 in mode 0 at 1 MHz and attach the CC1101 device.
 * @return SPI device handle; initialization failures abort via ESP_ERROR_CHECK.
 */
static spi_device_handle_t configure_spi(void)
{
    spi_bus_config_t bus = {
        .mosi_io_num = MOSI_PIN,
        .miso_io_num = MISO_PIN,
        .sclk_io_num = SCLK_PIN,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    ESP_ERROR_CHECK(spi_bus_initialize(SPI2_HOST, &bus, SPI_DMA_DISABLED));

    spi_device_interface_config_t device = {
        .clock_speed_hz = 1000000,
        .mode = 0,
        .spics_io_num = CS_PIN,
        .queue_size = 1,
    };
    spi_device_handle_t radio;
    ESP_ERROR_CHECK(spi_bus_add_device(SPI2_HOST, &device, &radio));
    return radio;
}


/**
 * @brief Set trial RF settings and route asynchronous ASK/OOK data to GDO0.
 * @note Assumes a 26 MHz radio crystal and an approximately 433.92 MHz ASK/OOK
 *       transmitter at 4.8 kBaud. This function does not enter RX.
 * @param[in] radio SPI device handle for the radio.
 */
static void configure_cc1101(spi_device_handle_t radio)
{
    // Datasheet section 21: carrier = XOSC * FREQ / 2^16, with CHANNR = 0.
    uint32_t freq_word = ((uint64_t)RADIO_CENTER_HZ * 65536U + RADIO_XOSC_HZ / 2U) /
                         RADIO_XOSC_HZ;
    ESP_ERROR_CHECK(write_config_register(radio, 0x0A, 0x00)); // CHANNR: base frequency, no channel offset
    ESP_ERROR_CHECK(write_config_register(radio, 0x0C, 0x00)); // FSCTRL0: no frequency offset
    ESP_ERROR_CHECK(write_config_register(radio, 0x0D, (freq_word >> 16) & 0xFF)); // FREQ2
    ESP_ERROR_CHECK(write_config_register(radio, 0x0E, (freq_word >> 8) & 0xFF));  // FREQ1
    ESP_ERROR_CHECK(write_config_register(radio, 0x0F, freq_word & 0xFF));         // FREQ0
    ESP_ERROR_CHECK(write_config_register(radio, 0x10, RADIO_MDMCFG4)); // RX bandwidth and rate exponent
    ESP_ERROR_CHECK(write_config_register(radio, 0x11, RADIO_MDMCFG3)); // Rate mantissa
    ESP_ERROR_CHECK(write_config_register(radio, 0x18, 0x14)); // MCSM0: calibrate on IDLE -> RX
    ESP_ERROR_CHECK(write_config_register(radio, 0x08, 0x30)); // PKTCTRL0: asynchronous serial mode
    ESP_ERROR_CHECK(write_config_register(radio, 0x02, 0x0D)); // IOCFG0: serial data output on GDO0
    ESP_ERROR_CHECK(write_config_register(radio, 0x12, 0x30)); // MDMCFG2: ASK/OOK, no sync word
    printf("Trial RF: %u Hz (26 MHz XOSC), ~4.8 kBaud ASK/OOK, 406 kHz RX bandwidth\n",
           RADIO_CENTER_HZ);
}


/**
 * @brief Send a one-byte CC1101 command strobe (for example, 0x34 = SRX).
 * @note Command strobes change radio state; this helper does not inspect the
 *       chip-status byte returned over MISO.
 * @param[in] radio SPI device handle for the radio.
 * @param[in] command CC1101 strobe opcode.
 * @return ESP-IDF SPI result.
 */
static esp_err_t strobe(spi_device_handle_t radio, uint8_t command)
{
    spi_transaction_t transaction = {
        .flags = SPI_TRANS_USE_TXDATA,
        .length = 8,
    };
    transaction.tx_data[0] = command;
    return spi_device_polling_transmit(radio, &transaction);
}


/**
 * @brief Notify the capture task that an RMT receive operation has finished.
 * @note Runs in interrupt context. Only the event descriptor is queued; its
 *       received_symbols pointer refers to the caller's buffer, which must not
 *       be reused until the task has processed the capture.
 * @param[in] channel RMT RX channel (unused here).
 * @param[in] event Completed receive event, including symbol count and buffer pointer.
 * @param[in] user_data FreeRTOS queue supplied when registering the callback.
 * @return True if the ISR should yield to a woken higher-priority task.
 */
static bool on_rmt_receive_done(
    rmt_channel_handle_t channel, const rmt_rx_done_event_data_t *event, void *user_data)
{
    (void)channel;
    BaseType_t high_task_wakeup = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user_data, event, &high_task_wakeup);
    return high_task_wakeup == pdTRUE;
}


/**
 * @brief Configure an RMT RX channel to measure pulses from GDO0 on an ESP GPIO.
 * @param[in] gdo0 ESP32 GPIO connected to the radio's GDO0 output.
 * @param[in] receive_queue Queue used by the receive-done ISR callback.
 * @return Enabled RMT RX channel; setup failures abort via ESP_ERROR_CHECK.
 */
static rmt_channel_handle_t configure_rmt(gpio_num_t gdo0, QueueHandle_t receive_queue)
{
    rmt_rx_channel_config_t channel_config = {
        .gpio_num = gdo0,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48,
    };
    rmt_channel_handle_t channel;
    ESP_ERROR_CHECK(rmt_new_rx_channel(&channel_config, &channel));

    rmt_rx_event_callbacks_t callbacks = {
        .on_recv_done = on_rmt_receive_done,
    };
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(channel, &callbacks, receive_queue));
    ESP_ERROR_CHECK(rmt_enable(channel));
    return channel;
}

/**
 * @brief Print the initial GDO0 level and each captured transition as CSV.
 * @note EDGE rows contain frame number, elapsed microseconds since capture
 *       start, the new pin state, and the duration of the preceding state.
 *       At 1 MHz, one RMT duration tick is one microsecond. These are stored
 *       levels measured by RMT, not live GPIO reads during printing.
 * @param[in] capture RMT event pointing into the receive symbol buffer.
 * @param[in] frame One-based capture number to print if transitions were seen.
 * @return True if a capture was printed; false for idle-only timeouts.
 */
static bool print_capture(
    const rmt_rx_done_event_data_t *capture, unsigned int frame)
{
    // A single level with no transition is just the idle timeout, not a frame.
    if (capture->num_symbols == 0 ||
        (capture->num_symbols == 1 && capture->received_symbols[0].duration1 == 0)) {
        return false;
    }

    printf("CAPTURE,%u,%zu\n", frame, capture->num_symbols);
    uint32_t elapsed_us = 0;
    uint32_t last_edge_us = 0;
    unsigned int last_level = 0;
    bool started = false;
    for (size_t i = 0; i < capture->num_symbols; ++i) {
        rmt_symbol_word_t symbol = capture->received_symbols[i];
        for (int half = 0; half < 2; ++half) {
            uint32_t duration_us = half == 0 ? symbol.duration0 : symbol.duration1;
            unsigned int level = half == 0 ? symbol.level0 : symbol.level1;
            if (duration_us == 0) {
                continue;
            }
            if (!started) {
                printf("START,%u,0,%u,0\n", frame, level);
                last_level = level;
                started = true;
            } else if (level != last_level) {
                printf("EDGE,%u,%lu,%u,%lu\n", frame, (unsigned long)elapsed_us, level,
                       (unsigned long)(elapsed_us - last_edge_us));
                last_edge_us = elapsed_us;
                last_level = level;
            }
            elapsed_us += duration_us;
        }
    }
    if (capture->num_symbols == CAPTURE_SYMBOLS) {
        printf("warning: capture buffer full; longer signals may have been truncated\n");
    }
    return true;
}

/**
 * @brief Configure the radio and continuously capture GDO0 pulses until 10 ms idle.
 * @note Printing blocks rearming RMT, so bursts arriving during console output
 *       may be missed. RF modem parameters still need to match the transmitter.
 */
void app_main(void)
{
    printf("Starting CC1101 receiver; GDO0 must be connected to GPIO %d\n", GD0_PIN);
    static rmt_symbol_word_t symbols[CAPTURE_SYMBOLS];
    QueueHandle_t receive_queue = xQueueCreate(1, sizeof(rmt_rx_done_event_data_t));
    ESP_ERROR_CHECK(receive_queue != NULL ? ESP_OK : ESP_ERR_NO_MEM);

    spi_device_handle_t radio = configure_spi();
    vTaskDelay(pdMS_TO_TICKS(20)); // Allow the radio to power up
    ESP_ERROR_CHECK(strobe(radio, 0x36)); // SIDLE: configure the synthesizer while idle
    configure_cc1101(radio);

    uint8_t partnum = read_status_register(radio, 0x30);
    uint8_t version = read_status_register(radio, 0x31);
    printf("Radio PARTNUM=0x%02X VERSION=0x%02X\n", partnum, version);

    rmt_channel_handle_t channel = configure_rmt(GD0_PIN, receive_queue);
    rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 1000, // 1 us: keep short pulses for timing analysis
        .signal_range_max_ns = RMT_IDLE_TIMEOUT_NS,
    };
    ESP_ERROR_CHECK(rmt_receive(channel, symbols, sizeof(symbols), &receive_config));
    ESP_ERROR_CHECK(strobe(radio, 0x34)); // SRX: start receiving after RMT is armed
    vTaskDelay(pdMS_TO_TICKS(5)); // Allow synthesizer calibration and RX settling
    uint8_t state = read_status_register(radio, 0x35) & 0x1F;
    printf("Radio MARCSTATE=0x%02X (%s); waiting for GDO0 pulses\n",
           state, state == 0x0D ? "RX" : "not RX");

    rmt_rx_done_event_data_t capture;
    unsigned int frame = 0;
    TickType_t last_status_tick = xTaskGetTickCount();
    while (true) {
        if (xQueueReceive(receive_queue, &capture, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (print_capture(&capture, frame + 1)) {
                frame++;
            }
            // The event points into symbols, so rearm only after printing it.
            ESP_ERROR_CHECK(rmt_receive(channel, symbols, sizeof(symbols), &receive_config));
        }
        // Report liveness even when RMT produces repeated idle-only events.
        TickType_t now = xTaskGetTickCount();
        if (now - last_status_tick >= pdMS_TO_TICKS(5000)) {
            state = read_status_register(radio, 0x35) & 0x1F;
            printf("Radio MARCSTATE=0x%02X (%s); captures=%u\n",
                   state, state == 0x0D ? "RX" : "not RX", frame);
            last_status_tick = now;
        }
    }
}
