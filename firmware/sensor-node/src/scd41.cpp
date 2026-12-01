#include "scd41.hpp"

#include <cmath>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

namespace {
constexpr uint16_t CMD_START_PERIODIC_MEASUREMENT = 0x21B1;
constexpr uint16_t CMD_READ_MEASUREMENT           = 0xEC05;
constexpr uint16_t CMD_STOP_PERIODIC_MEASUREMENT  = 0x3F86;
constexpr uint16_t CMD_GET_DATA_READY_STATUS      = 0xE4B8;
constexpr int      I2C_TIMEOUT_MS                 = 100;
}  // namespace

esp_err_t Scd41::init(i2c_port_num_t port, gpio_num_t sda_pin, gpio_num_t scl_pin, uint32_t clk_hz)
{
    i2c_master_bus_config_t bus_cfg = {};
    bus_cfg.i2c_port = port;
    bus_cfg.sda_io_num = sda_pin;
    bus_cfg.scl_io_num = scl_pin;
    bus_cfg.clk_source = I2C_CLK_SRC_DEFAULT;
    bus_cfg.glitch_ignore_cnt = 7;
    bus_cfg.flags.enable_internal_pullup = true;

    esp_err_t err = i2c_new_master_bus(&bus_cfg, &bus_handle_);
    if (err != ESP_OK) {
        return err;
    }

    i2c_device_config_t dev_cfg = {};
    dev_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    dev_cfg.device_address = I2C_ADDR;
    dev_cfg.scl_speed_hz = clk_hz;

    err = i2c_master_bus_add_device(bus_handle_, &dev_cfg, &dev_handle_);
    if (err != ESP_OK) {
        return err;
    }

    // Stop any measurement still running across a warm ESP32 reset (datasheet requires 500 ms wait).
    (void)stop_periodic_measurement();
    return ESP_OK;
}

esp_err_t Scd41::start_periodic_measurement()
{
    return send_command(CMD_START_PERIODIC_MEASUREMENT);
}

esp_err_t Scd41::stop_periodic_measurement()
{
    esp_err_t err = send_command(CMD_STOP_PERIODIC_MEASUREMENT);
    if (err == ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return err;
}

esp_err_t Scd41::restart_measurement(bool reset_bus)
{
    if (reset_bus) {
        // Uvolní sběrnici, kterou čidlo drží (SDA v nule po výpadku napájení).
        const esp_err_t err = i2c_master_bus_reset(bus_handle_);
        if (err != ESP_OK) {
            ESP_LOGW("scd41", "I2C bus reset failed: %s", esp_err_to_name(err));
        }
    }
    // Stop může selhat, když čidlo už stojí (idle) nebo neodpovídá. Datasheet
    // chce po stopu 500 ms, stop_periodic_measurement() čeká jen při úspěchu.
    if (stop_periodic_measurement() != ESP_OK) {
        vTaskDelay(pdMS_TO_TICKS(500));
    }
    return start_periodic_measurement();
}

Scd41::ReadStatus Scd41::read_measurement(scd41_reading_t &out)
{
    uint16_t ready_word = 0;
    bool crc_ok = false;

    if (read_words(CMD_GET_DATA_READY_STATUS, &ready_word, 1, 2, crc_ok) != ESP_OK) {
        return ReadStatus::I2C_ERROR;
    }
    if (!crc_ok) {
        return ReadStatus::CRC_ERROR;
    }
    if ((ready_word & 0x07FFu) == 0) {
        return ReadStatus::NOT_READY;
    }

    uint16_t raw[3] = {0, 0, 0};
    if (read_words(CMD_READ_MEASUREMENT, raw, 3, 2, crc_ok) != ESP_OK) {
        return ReadStatus::I2C_ERROR;
    }
    if (!crc_ok) {
        return ReadStatus::CRC_ERROR;
    }

    const float temp_c = -45.0f + 175.0f * (static_cast<float>(raw[1]) / 65535.0f);
    const float rh     = 100.0f * (static_cast<float>(raw[2]) / 65535.0f);

    out.co2_ppm     = raw[0];
    out.temp_c_x100 = static_cast<int16_t>(std::lround(temp_c * 100.0f));
    out.rh_x100     = static_cast<uint16_t>(std::lround(rh * 100.0f));

    return ReadStatus::OK;
}

esp_err_t Scd41::send_command(uint16_t cmd)
{
    const uint8_t tx[2] = {
        static_cast<uint8_t>((cmd >> 8) & 0xFFu),
        static_cast<uint8_t>(cmd & 0xFFu),
    };
    return i2c_master_transmit(dev_handle_, tx, sizeof(tx), I2C_TIMEOUT_MS);
}

esp_err_t Scd41::read_words(uint16_t cmd, uint16_t *words, size_t word_count, uint32_t delay_ms, bool &crc_ok)
{
    crc_ok = false;
    esp_err_t err = send_command(cmd);
    if (err != ESP_OK) {
        return err;
    }

    vTaskDelay(pdMS_TO_TICKS(delay_ms));

    uint8_t rx[9] = {0};  // Up to 3 words * 3 bytes (MSB, LSB, CRC)
    const size_t rx_len = word_count * 3;
    err = i2c_master_receive(dev_handle_, rx, rx_len, I2C_TIMEOUT_MS);
    if (err != ESP_OK) {
        return err;
    }

    for (size_t i = 0; i < word_count; ++i) {
        const uint8_t *chunk = &rx[i * 3];
        if (crc8(chunk, 2) != chunk[2]) {
            return ESP_OK;  // I2C transfer succeeded, but CRC check failed
        }
        words[i] = (static_cast<uint16_t>(chunk[0]) << 8) | static_cast<uint16_t>(chunk[1]);
    }

    crc_ok = true;
    return ESP_OK;
}

uint8_t Scd41::crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFF;
    for (size_t i = 0; i < len; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            if (crc & 0x80u) {
                crc = static_cast<uint8_t>((crc << 1) ^ 0x31u);
            } else {
                crc = static_cast<uint8_t>(crc << 1);
            }
        }
    }
    return crc;
}

void Scd41::scan_bus()
{
    ESP_LOGI("scd41", "Scanning I2C bus (0x03..0x77)...");
    bool found = false;
    for (uint8_t addr = 0x03; addr <= 0x77; ++addr) {
        if (i2c_master_probe(bus_handle_, addr, 20) == ESP_OK) {
            ESP_LOGI("scd41", "Found I2C device at 0x%02X", addr);
            found = true;
        }
    }
    if (!found) {
        ESP_LOGW("scd41", "No I2C devices found on bus.");
    }
}