idf_component_register(SRCS "main.c" "status_led.c" "usb_printer.c" "print_job.c" "wifi.c" "airprint_esp.c" "debug.c" "symtab.c"
                              "settings.c" "maint.c" "history.c"
                       INCLUDE_DIRS "."
                       REQUIRES usb airprint printers esp_driver_rmt esp_driver_gpio esp_driver_tsens esp_timer esp_wifi
                                esp_netif nvs_flash mdns esp_http_server app_update espcoredump esp_partition
                                bootloader_support)
