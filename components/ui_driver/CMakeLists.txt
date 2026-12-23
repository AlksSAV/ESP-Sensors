idf_component_register(
    SRCS "display_driver.cpp" "lvgl_port.cpp"
    INCLUDE_DIRS "."
    REQUIRES driver esp_timer freertos heap log lvgl
)