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
#include "oregon_v3.h"

#define MISO_PIN 13
#define MOSI_PIN 12
#define SCLK_PIN 11
#define CS_PIN   10
#define GD0_PIN  8

// The radio's ~4.8 kBaud setting is not the measured Oregon v3 bit rate (~1.024 kbit/s).
#define RADIO_XOSC_HZ 26000000U
#define RADIO_CENTER_HZ 433920000U
#define RADIO_MDMCFG4 0x47 // 406.25 kHz RX bandwidth, data-rate exponent 7 (26 MHz XOSC)
#define RADIO_MDMCFG3 0x83 // ~4.798 kBaud data-rate mantissa (26 MHz XOSC)

#define RMT_RESOLUTION_HZ 1000000
#define RMT_IDLE_TIMEOUT_NS 10000000

#define CAPTURE_SYMBOLS 1024
#define CAPTURE_PULSES (2 * CAPTURE_SYMBOLS)
#define MAX_DECODED_PACKETS 8


/**
 * @brief Read one CC1101 status register over SPI and print the SPI exchange.
 * @param[in] radio - SPI device handle for the radio.
 * @param[in] address - Status-register address (without SPI read/burst bits).
 * @return Register value; SPI failures abort via ESP_ERROR_CHECK.
 */
static uint8_t read_status_register(
    spi_device_handle_t radio,
    uint8_t address)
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
    spi_device_handle_t radio,
    uint8_t address,
    uint8_t value)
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
 * @brief Set RF settings and route asynchronous ASK/OOK data to GDO0.
 * @param[in] radio SPI device handle for the radio.
 */
static void configure_cc1101(spi_device_handle_t radio)
{
    // Datasheet section 21: carrier = XOSC * FREQ / 2^16, with CHANNR = 0.
    uint32_t freq_word = ((uint64_t)RADIO_CENTER_HZ * 65536U + RADIO_XOSC_HZ / 2U) / RADIO_XOSC_HZ;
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
    printf("Trial RF: %u Hz (26 MHz XOSC), ~4.8 kBaud ASK/OOK, 406 kHz RX bandwidth\n", RADIO_CENTER_HZ);
}


/**
 * @brief Send a one-byte CC1101 command strobe (for example, 0x34 = SRX).
 * @note Command strobes change radio state; this helper does not inspect the
 *       chip-status byte returned over MISO.
 * @param[in] radio SPI device handle for the radio.
 * @param[in] command CC1101 strobe opcode.
 * @return ESP-IDF SPI result.
 */
static esp_err_t strobe(
    spi_device_handle_t radio,
    uint8_t command)
{
    spi_transaction_t transaction = {
        .flags = SPI_TRANS_USE_TXDATA,
        .length = 8,
    };
    transaction.tx_data[0] = command;
    return spi_device_polling_transmit(radio, &transaction);
}


/**
 * @brief Tell the task when RMT has finished measuring a waveform.
 * @note Runs in interrupt context. The queue copies only the event descriptor,
 *       not the symbols it points to; the symbol buffer must stay valid until
 *       the task finishes decoding it.
 * @param[in] channel RMT receive channel (unused).
 * @param[in] event Completed receive event describing the symbol buffer.
 * @param[in] user_data FreeRTOS queue supplied during callback registration.
 * @return True if the ISR should yield to a woken higher-priority task.
 */
static bool on_rmt_receive_done(
    rmt_channel_handle_t channel,
    const rmt_rx_done_event_data_t *event,
    void *user_data)
{
    (void)channel;
    BaseType_t high_task_wakeup = pdFALSE;
    xQueueSendFromISR((QueueHandle_t)user_data, event, &high_task_wakeup);
    return high_task_wakeup == pdTRUE;
}

/**
 * @brief Connect GPIO 8 to an RMT receive channel with 1 us timer ticks.
 * @param[in] receive_queue Queue used to notify the task of a finished receive.
 * @return Enabled RMT RX channel.
 */
static rmt_channel_handle_t configure_rmt(QueueHandle_t receive_queue)
{
    rmt_rx_channel_config_t config = {
        .gpio_num = GD0_PIN,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = RMT_RESOLUTION_HZ,
        .mem_block_symbols = 48, // ESP32-S3 hardware RMT memory, not the capture length
    };
    rmt_channel_handle_t channel;
    ESP_ERROR_CHECK(rmt_new_rx_channel(&config, &channel));

    rmt_rx_event_callbacks_t callbacks = {
        .on_recv_done = on_rmt_receive_done,
    };
    ESP_ERROR_CHECK(rmt_rx_register_event_callbacks(channel, &callbacks, receive_queue));
    ESP_ERROR_CHECK(rmt_enable(channel));
    return channel;
}

/**
 * @brief Convert RMT level/duration pairs to pulses and print valid weather packets.
 * @param[in] capture RMT event pointing into the receive symbol buffer.
 * @param[in] capture_number Collection number for diagnostic output.
 * @return True if this contained signal transitions, false for idle-only timeouts.
 */
static bool decode_capture(const rmt_rx_done_event_data_t *capture, unsigned int capture_number)
{
    if (capture->num_symbols == 0 ||
        (capture->num_symbols == 1 && capture->received_symbols[0].duration1 == 0)) {
        return false;
    }

    // Each RMT symbol holds up to two measured levels and their durations.
    static oregon_v3_pulse_t pulses[CAPTURE_PULSES];
    size_t pulse_count = 0;
    for (size_t i = 0; i < capture->num_symbols; ++i) {
        rmt_symbol_word_t symbol = capture->received_symbols[i];
        if (symbol.duration0) {
            pulses[pulse_count++] = (oregon_v3_pulse_t){symbol.duration0, symbol.level0};
        }
        if (symbol.duration1) {
            pulses[pulse_count++] = (oregon_v3_pulse_t){symbol.duration1, symbol.level1};
        }
    }

    oregon_v3_packet_t packets[MAX_DECODED_PACKETS];
    size_t count = oregon_v3_decode(pulses, pulse_count, packets, MAX_DECODED_PACKETS);
    for (size_t i = 0; i < count; ++i) {
        const oregon_v3_packet_t *packet = &packets[i];
        int temperature = packet->temperature_tenths;
        int magnitude = temperature < 0 ? -temperature : temperature;
        printf("OS v3 capture=%u burst=%zu type=0x%04X channel_code=%u rolling_id=0x%02X "
               "temperature=%s%d.%d C humidity=%u%% flags=0x%X\n",
               capture_number, i + 1, packet->type, packet->channel_code,
               packet->rolling_id, temperature < 0 ? "-" : "",
               magnitude / 10, magnitude % 10, packet->humidity_percent, packet->flags);
    }
    if (count == 0 && pulse_count >= 100) {
        printf("Capture %u: %zu pulses, no checksum-valid OS v3 weather packet\n",
               capture_number, pulse_count);
    }
    if (capture->num_symbols == CAPTURE_SYMBOLS) {
        printf("Capture %u: RMT buffer full; later pulses may be missing\n", capture_number);
    }
    return true;
}

/**
 * @brief Measure GDO0 with RMT and decode Oregon v3 weather transmissions.
 * @note RMT stops after 10 ms at one level; data arriving during decoding or
 *       printing can be missed until the next receive is started.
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

    rmt_channel_handle_t channel = configure_rmt(receive_queue);
    rmt_receive_config_t receive_config = {
        .signal_range_min_ns = 1000, // Ignore glitches shorter than 1 us
        .signal_range_max_ns = RMT_IDLE_TIMEOUT_NS,
    };
    ESP_ERROR_CHECK(rmt_receive(channel, symbols, sizeof(symbols), &receive_config));
    ESP_ERROR_CHECK(strobe(radio, 0x34)); // SRX: start receiving after RMT is armed
    vTaskDelay(pdMS_TO_TICKS(5)); // Allow synthesizer calibration and RX settling
    uint8_t state = read_status_register(radio, 0x35) & 0x1F;
    printf("Radio MARCSTATE=0x%02X (%s); waiting for GDO0 pulses\n", state, state == 0x0D ? "RX" : "not RX");

    rmt_rx_done_event_data_t capture;
    unsigned int capture_number = 0;
    TickType_t last_status_tick = xTaskGetTickCount();
    while (true) {
        if (xQueueReceive(receive_queue, &capture, pdMS_TO_TICKS(1000)) == pdTRUE) {
            if (decode_capture(&capture, capture_number + 1)) {
                capture_number++;
            }
            // capture.received_symbols points into symbols; finish reading before rearming.
            ESP_ERROR_CHECK(rmt_receive(channel, symbols, sizeof(symbols), &receive_config));
        }
        TickType_t now = xTaskGetTickCount();
        if (now - last_status_tick >= pdMS_TO_TICKS(5000)) {
            state = read_status_register(radio, 0x35) & 0x1F;
            printf("Radio MARCSTATE=0x%02X (%s); captures=%u\n",
                   state, state == 0x0D ? "RX" : "not RX", capture_number);
            last_status_tick = now;
        }
    }
}
