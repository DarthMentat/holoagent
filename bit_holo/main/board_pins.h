#pragma once

// Waveshare ESP32-C6-LCD-1.47 verified pinout
// Ref: https://docs.waveshare.com/ESP32-C6-LCD-1.47

// 1.47" ST7789 IPS LCD (172x320, SPI2)
#define PIN_LCD_MOSI        6
#define PIN_LCD_SCLK        7
#define PIN_LCD_CS          14
#define PIN_LCD_DC          15
#define PIN_LCD_RST         21
#define PIN_LCD_BL          22

#define LCD_H_RES           172
#define LCD_V_RES           320
#define LCD_X_GAP           34
#define LCD_Y_GAP           0
#define LCD_SPI_CLOCK_HZ    (40 * 1000 * 1000)

// Centered 172x172 square viewport for a 25mm beamsplitter cube
#define HOLO_SIZE           172
#define HOLO_Y_OFFSET       ((LCD_V_RES - HOLO_SIZE) / 2)

// Mirror horizontally in ST7789 hardware for 45-degree beamsplitter reflection
#define HOLO_MIRROR_X       1
#define HOLO_MIRROR_Y       0

// Onboard controls / peripherals
#define PIN_BOOT_BTN        9
#define PIN_RGB_LED         8

// Suggested free GPIOs for future full-duplex I2S (INMP441 mic + MAX98357A speaker)
// Shared clocks on ESP32-C6 single I2S peripheral (I2S_NUM_0):
//   BCLK = GPIO0, WS/LRCLK = GPIO1, DOUT (to MAX98357A) = GPIO2, DIN (from INMP441) = GPIO3
#define PIN_I2S_BCLK        0
#define PIN_I2S_WS          1
#define PIN_I2S_DOUT        2
#define PIN_I2S_DIN         3
