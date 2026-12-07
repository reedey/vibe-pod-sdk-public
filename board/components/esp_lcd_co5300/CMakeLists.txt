# Build the unmodified Espressif 2.2.0 source with the board's QSPI transport.
idf_component_register(SRCS "upstream/esp_lcd_co5300.c" "upstream/esp_lcd_co5300_spi.c"
                       INCLUDE_DIRS "upstream/include"
                       PRIV_INCLUDE_DIRS "upstream/priv_include"
                       REQUIRES esp_lcd
                       PRIV_REQUIRES esp_driver_gpio esp_driver_spi)
target_compile_definitions(${COMPONENT_LIB} PRIVATE
    ESP_LCD_CO5300_VER_MAJOR=2 ESP_LCD_CO5300_VER_MINOR=2 ESP_LCD_CO5300_VER_PATCH=0)
