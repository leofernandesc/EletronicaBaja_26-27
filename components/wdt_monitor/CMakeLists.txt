idf_component_register(
    SRCS "wdt_monitor.c"
    INCLUDE_DIRS "."
    PRIV_REQUIRES esp_system esp_timer freertos
)
