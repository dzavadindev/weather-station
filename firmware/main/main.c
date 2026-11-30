#include <stdint.h>
#include <stdio.h>
#include "driver/spi_common.h"
#include "driver/spi_master.h"
#include "esp_check.h"
#include "esp_err.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#define MISO_PIN 13
#define MOSI_PIN 12
#define SCLK_PIN 11
#define CS_PIN   10
#define GD0_PIN  8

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

spi_device_handle_t configure_spi () {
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

void configure_cc1101(spi_device_handle_t radio) {
        ESP_ERROR_CHECK(write_config_register(radio, 0x08, 0x30)); // PKTCTRL0: asynchronous serial mode
        ESP_ERROR_CHECK(write_config_register(radio, 0x02, 0x0D)); // IOCFG0: serial data output on GDO0
        ESP_ERROR_CHECK(write_config_register(radio, 0x12, 0x30)); // MDMCFG2: ASK/OOK, no sync word
};

void app_main(void)
{
    spi_device_handle_t radio = configure_spi();
    vTaskDelay(pdMS_TO_TICKS(20)); // Allow the radio to power up
    configure_cc1101(radio);
}
