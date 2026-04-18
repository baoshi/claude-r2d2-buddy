idf_component_register(
    SRCS
        "main.c"
        "nus_peripheral.c"
        "r2d2_central.c"
        "translator.c"
    INCLUDE_DIRS "."
    REQUIRES
        nvs_flash
        bt
        esp_timer
        json
)
