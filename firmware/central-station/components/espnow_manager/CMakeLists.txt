# ../../../common = firmware/common (sdílený protokol, includuje ho veřejná hlavička)
idf_component_register(
    SRCS "espnow_manager.cpp"   # ESP-NOW komunikace s uzly
         "cloud_uploader.cpp"   # Wi-Fi + HTTPS nahrání na server
         "cloud_payload.cpp"    # JSON pro server (bez ESP-IDF)
         "panel_clock.cpp"      # systémový čas ze serveru
    INCLUDE_DIRS "." "../../../common"
    REQUIRES esp_wifi esp_event esp_netif nvs_flash
    PRIV_REQUIRES esp_http_client mbedtls
)

# secrets.h (SSID, heslo, URL, token) je mimo git. Když chybí, vytvoří se
# z prázdné šablony, aby build prošel (nahrávání je pak vypnuté).
if(NOT CMAKE_BUILD_EARLY_EXPANSION AND NOT EXISTS "${COMPONENT_DIR}/secrets.h")
    configure_file("${COMPONENT_DIR}/secrets.example.h" "${COMPONENT_DIR}/secrets.h" COPYONLY)
    message(STATUS "espnow_manager: vytvořen secrets.h z secrets.example.h, doplň údaje")
endif()
