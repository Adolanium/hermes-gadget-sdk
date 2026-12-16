#pragma once

#define CONFIG_ESP_BOARD_NAME "ws_p4_touch_lcd_3_4c"
#if HG_TEST_OTA_OVERRIDE
#define CONFIG_HG_BOARD_NAME "waveshare-esp32-p4-wifi6-touch-lcd-3.4c"
#else
#define CONFIG_HG_BOARD_NAME ""
#endif
