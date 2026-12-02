#ifndef _BOARD_CONFIG_H_
#define _BOARD_CONFIG_H_

#include <driver/gpio.h>

#define AUDIO_INPUT_SAMPLE_RATE  16000
#define AUDIO_OUTPUT_SAMPLE_RATE 24000

// Si usas micrófono I2S y amplificador MAX98357A independientes (Simplex)
#define AUDIO_I2S_METHOD_SIMPLEX

#ifdef AUDIO_I2S_METHOD_SIMPLEX

#define AUDIO_I2S_MIC_GPIO_WS   GPIO_NUM_25
#define AUDIO_I2S_MIC_GPIO_SCK  GPIO_NUM_26
#define AUDIO_I2S_MIC_GPIO_DIN  GPIO_NUM_33

#define AUDIO_I2S_SPK_GPIO_DOUT GPIO_NUM_12
#define AUDIO_I2S_SPK_GPIO_BCLK GPIO_NUM_14
#define AUDIO_I2S_SPK_GPIO_LRCK GPIO_NUM_27

#else

#define AUDIO_I2S_GPIO_WS   GPIO_NUM_25
#define AUDIO_I2S_GPIO_BCLK GPIO_NUM_26
#define AUDIO_I2S_GPIO_DIN  GPIO_NUM_33
#define AUDIO_I2S_GPIO_DOUT GPIO_NUM_12

#endif

#define BUILTIN_LED_GPIO        GPIO_NUM_2
#define BOOT_BUTTON_GPIO        GPIO_NUM_0
#define TOUCH_BUTTON_GPIO       GPIO_NUM_4
#define ASR_BUTTON_GPIO         GPIO_NUM_5
#define LAMP_GPIO               GPIO_NUM_15

// Pantalla OLED SSD1306 / SH1106 (I2C)
#define DISPLAY_SDA_PIN         GPIO_NUM_21
#define DISPLAY_SCL_PIN         GPIO_NUM_22
#define DISPLAY_WIDTH           128

#if defined(CONFIG_OLED_SSD1306_128X32)
#define DISPLAY_HEIGHT          32
#elif defined(CONFIG_OLED_SSD1306_128X64) || defined(CONFIG_OLED_SH1106_128X64)
#define DISPLAY_HEIGHT          64
#else
#define DISPLAY_HEIGHT          64
#endif

#define DISPLAY_MIRROR_X        true
#define DISPLAY_MIRROR_Y        true

// Servomotor y LED RGB Multicolor
#define SERVO_GPIO              GPIO_NUM_13
#define RGB_RED_GPIO            GPIO_NUM_18
#define RGB_GREEN_GPIO          GPIO_NUM_19
#define RGB_BLUE_GPIO           GPIO_NUM_23

#endif // _BOARD_CONFIG_H_
