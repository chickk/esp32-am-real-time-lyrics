idf_component_register(
    SRCS
        "main.cpp"
        "Display.cpp"
        "Touch.cpp"

    INCLUDE_DIRS
        "."

    REQUIRES
        esp_driver_spi
        esp_driver_gpio
        esp_wifi
        esp_event
        esp_netif
        nvs_flash
        esp_driver_usb_serial_jtag
        lvgl
        cjson
)
