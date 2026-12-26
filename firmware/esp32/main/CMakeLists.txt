if(NOT CMAKE_SCRIPT_MODE_FILE)
    file(READ "${CMAKE_CURRENT_LIST_DIR}/wifi_setup.html" HG_WIFI_SETUP_HTML)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_LIST_DIR}/wifi_setup.html")
    configure_file(wifi_setup_page.hpp.in wifi_setup_page.hpp @ONLY)
endif()

set(HG_P4_SOURCES)
set(HG_P4_REQUIRES)
set(HG_RGB_REQUIRES)
if(IDF_TARGET STREQUAL "esp32p4")
    list(APPEND HG_P4_SOURCES
        "port_dsi.cpp"
        "port_audio_p4.cpp"
        "port_power_p4.cpp"
        "port_tab5.cpp"
        "../../drivers/stc8_battery.cpp")
    list(APPEND HG_P4_REQUIRES esp_lcd_ek79007 esp_lcd_st7123 esp_lcd_st7121 esp_lcd_st7703 esp_lcd_touch_st7123)
    if(CONFIG_HG_BOARD_WS_P4_TOUCH_LCD_7B)
        list(APPEND HG_P4_SOURCES "port_camera.cpp")
        list(APPEND HG_P4_REQUIRES esp_video)
    endif()
endif()
# The CoreS3's GC0308 camera rides the S3 DVP backend of esp32-camera; the
# driver's own Kconfig default enables the GC0308 board support. The action is
# registered only for this board, so no other S3 image grows.
set(HG_CORES3_CAMERA_SOURCES)
set(HG_CORES3_CAMERA_REQUIRES)
if(IDF_TARGET STREQUAL "esp32s3")
    if(CONFIG_HG_BOARD_CORES3)
        list(APPEND HG_CORES3_CAMERA_SOURCES "port_camera_cores3.cpp")
        list(APPEND HG_CORES3_CAMERA_REQUIRES esp32-camera)
    endif()
    if(CONFIG_HG_BOARD_OPENGND_S1)
        list(APPEND HG_CORES3_CAMERA_SOURCES "port_opengnd_s1.cpp")
    endif()
endif()
# ST7701 panels need additional command-bus drivers. The S31's ST7262 uses
# ESP-IDF's bare RGB panel driver without those components.
if(IDF_TARGET STREQUAL "esp32s3" OR IDF_TARGET STREQUAL "esp32p4")
    list(APPEND HG_RGB_REQUIRES esp_lcd_st7701 esp_lcd_panel_io_additions)
endif()
idf_component_register(
    SRCS
        "main.cpp"
        "board.cpp"
        "port_amoled.cpp"
        "port_audio.cpp"
        ${HG_P4_SOURCES}
        ${HG_CORES3_CAMERA_SOURCES}
        "port_ble.cpp"
        "port_ble_relay.cpp"
        "port_link_probe.cpp"
        "port_buttons.cpp"
        "port_cardputer.cpp"
        "port_codec.cpp"
        "port_cores3.cpp"
        "port_sticks3.cpp"
        "port_stopwatch.cpp"
        "port_tca9554.cpp"
        "port_console.cpp"
        "port_dac.cpp"
        "port_diag.cpp"
        "port_display.cpp"
        "port_events.cpp"
        "port_motion.cpp"
        "port_ota.cpp"
        "port_parallel.cpp"
        "port_rgb.cpp"
        "port_sdlog.cpp"
        "port_power.cpp"
        "port_power_cw2017.cpp"
        "port_power_bq27220.cpp"
        "port_latch_power.cpp"
        "port_opus.cpp"
        "../../drivers/axp2101.cpp"
        "../../drivers/bq27220.cpp"
        "../../drivers/cores3.cpp"
        "../../drivers/sticks3.cpp"
        "../../drivers/stopwatch.cpp"
        "../../drivers/bmi270.cpp"
        "../../drivers/pcf85063.cpp"
        "../../drivers/rx8130.cpp"
        "../../drivers/qmi8658.cpp"
        "port_storage.cpp"
        "port_tailnet.cpp"
        "port_system.cpp"
        "port_time.cpp"
        "port_touch.cpp"
        "port_wifi.cpp"
        "port_wifi_setup.cpp"
        "port_ws.cpp"
        "ws_no_redirect.c"
    INCLUDE_DIRS "." "../../drivers" "${CMAKE_CURRENT_BINARY_DIR}"
    REQUIRES core
    # "driver" pulls in GPIO, I2S, LEDC and SPI on every ESP-IDF 5.x release.
    # ESP-IDF 6.x dropped I2S, LEDC and the DAC from that catch-all, so name them
    # too; all three components exist in 5.x as well, where this is a no-op.
    PRIV_REQUIRES
        app_update
        bt
        driver
        esp_driver_i2s
        esp_driver_ledc
        esp_driver_dac
        esp_app_format
        esp_adc
        esp_event
        esp_partition
        espcoredump
        esp_lcd
        ${HG_RGB_REQUIRES}
        ${HG_P4_REQUIRES}
        ${HG_CORES3_CAMERA_REQUIRES}
        esp_netif
        esp_http_server
        esp_psram
        esp_timer
        esp_wifi
        sdmmc
        fatfs
        console
        nvs_flash
        mbedtls
        esp_websocket_client
        tcp_transport
        # Empty unless CONFIG_HG_TAILNET (components/tailtiny).
        tailtiny
)

# ws_no_redirect.c: the WebSocket client must not follow redirects.
target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=esp_transport_connect" "-u __wrap_esp_transport_connect")

# The firmware's own debug lines stay in the build, so the console's `log <tag> debug`
# can turn them on without a rebuild. A line below its tag's level is skipped at run
# time. Only this component: ESP-IDF's and the managed components' debug lines stay out.
target_compile_definitions(${COMPONENT_LIB} PRIVATE LOG_LOCAL_LEVEL=ESP_LOG_DEBUG)
if(HG_RGB_REQUIRES OR CONFIG_HG_BOARD_WS_ESP32S31_TOUCH_LCD_43C)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE HG_RGB_PANEL=1)
endif()
