# ../../common = firmware/common (sdílený protokol)
idf_component_register(SRCS "main.cpp"
                       INCLUDE_DIRS "." "../../common"
                       REQUIRES epd_gdem075f5x dashboard_ui espnow_manager
                                esp_adc esp_timer esp_app_format)