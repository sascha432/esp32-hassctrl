# Serial console for development (CONFIG_HC_DEV_CONSOLE).
idf_component_register(SRCS "src/devconsole.cpp"
                       INCLUDE_DIRS "include"
                       PRIV_REQUIRES airplay audio board console core dashboard esp_driver_uart esp_driver_usb_serial_jtag esp_netif esp_system hass light_sensor logbuf lwip motion network orientation platform player relay sdcard sendspin touch_input ui uidebug vibration webserver)
