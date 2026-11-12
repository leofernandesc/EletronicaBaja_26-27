idf_component_register(
    SRCS "main.c"
    INCLUDE_DIRS "."
    REQUIRES datalogger speed_sensor esp_timer esp_hw_support
)
