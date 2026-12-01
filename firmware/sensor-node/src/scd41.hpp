#pragma once

#include <cstdint>
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_err.h"

struct scd41_reading_t {
    uint16_t co2_ppm;      // [ppm]
    int16_t  temp_c_x100;  // [°C * 100], e.g. 2345 = 23.45 °C
    uint16_t rh_x100;      // [%RH * 100], e.g. 4567 = 45.67 %
};

class Scd41 {
public:
    static constexpr uint8_t I2C_ADDR = 0x62;

    enum class ReadStatus {
        OK,
        NOT_READY,
        I2C_ERROR,
        CRC_ERROR,
    };
    void scan_bus();
    esp_err_t init(i2c_port_num_t port, gpio_num_t sda_pin, gpio_num_t scl_pin, uint32_t clk_hz = 100000);
    esp_err_t start_periodic_measurement();
    esp_err_t stop_periodic_measurement();
    ReadStatus read_measurement(scd41_reading_t &out);
    // Pokus o obnovu, když čidlo přestane měřit: volitelně reset sběrnice I2C,
    // pak stop a znovu start periodického měření.
    esp_err_t restart_measurement(bool reset_bus);

private:
    i2c_master_bus_handle_t bus_handle_ = nullptr;
    i2c_master_dev_handle_t dev_handle_ = nullptr;

    esp_err_t send_command(uint16_t cmd);
    esp_err_t read_words(uint16_t cmd, uint16_t *words, size_t word_count, uint32_t delay_ms, bool &crc_ok);
    static uint8_t crc8(const uint8_t *data, size_t len);
};