// Čidlový uzel: měření CO2/teploty/vlhkosti (LaskaKit SCD41),
// 15min trend, 24h historie (10min průměry) a ESP-NOW komunikace s panelem.

#include <cstdint>
#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "espnow_node.hpp"
#include "history.hpp"
#include "let_proto.hpp"
#include "scd41.hpp"

static const char *TAG = "sensor-node";

// LaskaKit ESP32-DEVKit + LaskaKit SCD41 (uSup I2C)
#define I2C_PORT         I2C_NUM_0
#define I2C_SDA_PIN      GPIO_NUM_21
#define I2C_SCL_PIN      GPIO_NUM_22
#define USUP_PWR_EN_GPIO GPIO_NUM_2  // Napájení 3.3 V pro konektory uSup
#define FALLBACK_NODE_ID 1           // Použije se, pokud MAC není v let_proto.hpp (1..3)

static uint32_t uptime_sec()
{
    return static_cast<uint32_t>(esp_timer_get_time() / 1000000ULL);
}

extern "C" void app_main(void)
{
    uint8_t sta_mac[6] = {0};
    esp_read_mac(sta_mac, ESP_MAC_WIFI_STA);
    ESP_LOGI(TAG, "canary sensor-node, protocol v%d | STA MAC: %02X:%02X:%02X:%02X:%02X:%02X",
             LET_VERSION,
             sta_mac[0], sta_mac[1], sta_mac[2], sta_mac[3], sta_mac[4], sta_mac[5]);

    // Zapnout 3.3 V větev pro konektory uSup a počkat na náběh SCD41
    gpio_reset_pin(USUP_PWR_EN_GPIO);
    gpio_set_direction(USUP_PWR_EN_GPIO, GPIO_MODE_OUTPUT);
    gpio_set_level(USUP_PWR_EN_GPIO, 1);
    vTaskDelay(pdMS_TO_TICKS(100));

    static SensorHistory history;
    history.init();
    ESP_LOGI(TAG, "boot_id=0x%08lX", static_cast<unsigned long>(history.boot_id()));

    static EspNowNode espnow;
    ESP_ERROR_CHECK(espnow.init(&history, FALLBACK_NODE_ID));

    Scd41 sensor;
    ESP_ERROR_CHECK(sensor.init(I2C_PORT, I2C_SDA_PIN, I2C_SCL_PIN));

    esp_err_t err = sensor.start_periodic_measurement();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "SCD41 not responding on I2C (0x%02X): %s", Scd41::I2C_ADDR, esp_err_to_name(err));
    } else {
        ESP_LOGI(TAG, "SCD41 periodic measurement started (first sample in ~5 s)...");
    }

    while (true) {
        const uint32_t now_s = uptime_sec();
        scd41_reading_t current = {};
        const Scd41::ReadStatus status = sensor.read_measurement(current);

        switch (status) {
            case Scd41::ReadStatus::OK: {
                history.record_sample(now_s, current);

                scd41_reading_t latest = {};
                int16_t delta_15m = 0;
                uint16_t err_flags = 0;
                uint32_t last_seq = 0;
                history.get_status(now_s, latest, delta_15m, err_flags, last_seq);

                ESP_LOGI(TAG, "CO2: %u ppm (15m: %+d) | Temp: %.2f C | RH: %.2f %% | slots=%lu | err=0x%04X",
                         latest.co2_ppm,
                         delta_15m,
                         latest.temp_c_x100 / 100.0f,
                         latest.rh_x100 / 100.0f,
                         static_cast<unsigned long>(last_seq),
                         err_flags);
                break;
            }

            case Scd41::ReadStatus::NOT_READY:
                history.tick(now_s);
                break;

            case Scd41::ReadStatus::I2C_ERROR:
                history.record_i2c_error(now_s);
                ESP_LOGW(TAG, "SCD41 I2C read error");
                break;

            case Scd41::ReadStatus::CRC_ERROR:
                history.record_crc_error(now_s);
                ESP_LOGW(TAG, "SCD41 CRC mismatch");
                break;
        }

        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}