idf_component_register(SRCS "main.cpp"
                       REQUIRES esp_driver_gpio esp_driver_i2c esp_driver_spi esp_driver_sdspi esp_adc
                                esp_partition spi_flash esp_timer fatfs esp_wifi esp_netif esp_event)
