idf_component_register(
    SRCS "web_server.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_event esp_http_server esp_netif esp_system esp_wifi freertos log lwip nvs_flash
)
