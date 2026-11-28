# ../../../common = firmware/common (sdílený protokol, includuje ho veřejná hlavička)
idf_component_register(
    SRCS "espnow_manager.cpp"
    INCLUDE_DIRS "." "../../../common"
    REQUIRES esp_wifi esp_event esp_netif nvs_flash
)
