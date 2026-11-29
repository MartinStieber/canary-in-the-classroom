# ../../common = firmware/common (sdílený protokol)
idf_component_register(SRCS "main.cpp" "scd41.cpp" "history.cpp" "espnow_node.cpp"
                       INCLUDE_DIRS "." "../../common"
                       REQUIRES esp_driver_i2c esp_driver_gpio esp_timer esp_hw_support esp_wifi nvs_flash esp_netif esp_event)