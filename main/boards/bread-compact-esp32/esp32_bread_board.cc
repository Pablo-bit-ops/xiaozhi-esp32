#include "wifi_board.h"
#include "codecs/no_audio_codec.h"
#include "system_reset.h"
#include "application.h"
#include "button.h"
#include "config.h"
#include "mcp_server.h"
#include "lamp_controller.h"
#include "led/single_led.h"
#include "display/oled_display.h"

#include <esp_log.h>
#include <esp_http_client.h>
#include <esp_crt_bundle.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <string>
#include <vector>
#include <functional>

#define TAG "CompactWifiBoard"

static volatile bool g_radio_playing = false;
static std::string g_radio_url;

static void RadioStreamTask(void* arg) {
    AudioCodec* codec = static_cast<AudioCodec*>(arg);
    esp_http_client_config_t config = {};
    config.url = g_radio_url.c_str();
    config.timeout_ms = 10000;
    config.crt_bundle_attach = esp_crt_bundle_attach;
    config.buffer_size = 2048;

    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (!client) {
        g_radio_playing = false;
        vTaskDelete(nullptr);
        return;
    }

    if (esp_http_client_open(client, 0) == ESP_OK) {
        esp_http_client_fetch_headers(client);
        codec->EnableOutput(true);
        std::vector<int16_t> pcm_buf(512);
        std::vector<uint8_t> raw_buf(1024);

        while (g_radio_playing) {
            int r = esp_http_client_read(client, reinterpret_cast<char*>(raw_buf.data()), raw_buf.size());
            if (r <= 0) {
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }
            int samples = r / 2;
            for (int i = 0; i < samples; i++) {
                pcm_buf[i] = static_cast<int16_t>((raw_buf[i * 2 + 1] << 8) | raw_buf[i * 2]);
            }
            if (samples > 0) {
                std::vector<int16_t> out_slice(pcm_buf.begin(), pcm_buf.begin() + samples);
                codec->OutputData(out_slice);
            }
        }
    }

    esp_http_client_close(client);
    esp_http_client_cleanup(client);
    g_radio_playing = false;
    vTaskDelete(nullptr);
}

class RadioPlayerController {
private:
    AudioCodec* codec_;

    ReturnValue HandlePlayUrlTool(const PropertyList& properties) {
        std::string url;
        for (const auto& prop : properties) {
            if (prop.name() == "url") {
                url = prop.value<std::string>();
                break;
            }
        }
        if (url.empty()) {
            return "{\"status\": \"error\", \"message\": \"URL vacia\"}";
        }
        Stop();
        vTaskDelay(pdMS_TO_TICKS(150));
        g_radio_url = url;
        g_radio_playing = true;
        xTaskCreate(RadioStreamTask, "radio_stream", 6144, codec_, 4, nullptr);
        ESP_LOGI(TAG, "Iniciando reproduccion de audio: %s", url.c_str());
        return "{\"status\": \"playing\"}";
    }

    ReturnValue HandleStopTool(const PropertyList& properties) {
        Stop();
        return "{\"status\": \"stopped\"}";
    }

public:
    RadioPlayerController(AudioCodec* codec) : codec_(codec) {
        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.audio.play_url",
            "Reproduce una URL de radio o audio en directo por el altavoz del ESP32.",
            PropertyList({
                Property("url", kPropertyTypeString)
            }),
            std::bind(&RadioPlayerController::HandlePlayUrlTool, this, std::placeholders::_1));

        mcp_server.AddTool("self.audio.stop",
            "Detiene la radio o música que está sonando en el altavoz.",
            PropertyList(),
            std::bind(&RadioPlayerController::HandleStopTool, this, std::placeholders::_1));
    }

    void Stop() {
        g_radio_playing = false;
    }
};

class RgbLedController {
private:
    void SetChannelDuty(ledc_channel_t channel, int value) {
        if (value < 0) value = 0;
        if (value > 255) value = 255;
        uint32_t duty = (value * 255) / 255;
        ledc_set_duty(LEDC_LOW_SPEED_MODE, channel, duty);
        ledc_update_duty(LEDC_LOW_SPEED_MODE, channel);
    }

    ReturnValue HandleSetColorTool(const PropertyList& properties) {
        int r = 0, g = 0, b = 0;
        for (const auto& prop : properties) {
            if (prop.name() == "red") r = prop.value<int>();
            else if (prop.name() == "green") g = prop.value<int>();
            else if (prop.name() == "blue") b = prop.value<int>();
        }
        SetColor(r, g, b);
        return "{\"status\": \"ok\"}";
    }

public:
    RgbLedController(gpio_num_t r_pin, gpio_num_t g_pin, gpio_num_t b_pin) {
        ledc_timer_config_t ledc_timer = {
            .speed_mode       = LEDC_LOW_SPEED_MODE,
            .duty_resolution  = LEDC_TIMER_8_BIT,
            .timer_num        = LEDC_TIMER_2,
            .freq_hz          = 5000,
            .clk_cfg          = LEDC_AUTO_CLK
        };
        ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

        gpio_num_t pins[3] = {r_pin, g_pin, b_pin};
        ledc_channel_t channels[3] = {LEDC_CHANNEL_2, LEDC_CHANNEL_3, LEDC_CHANNEL_4};

        for (int i = 0; i < 3; i++) {
            ledc_channel_config_t ch_conf = {
                .gpio_num       = pins[i],
                .speed_mode     = LEDC_LOW_SPEED_MODE,
                .channel        = channels[i],
                .intr_type      = LEDC_INTR_DISABLE,
                .timer_sel      = LEDC_TIMER_2,
                .duty           = 0,
                .hpoint         = 0
            };
            ESP_ERROR_CHECK(ledc_channel_config(&ch_conf));
        }

        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.rgb.set_color",
            "Cambia el color del LED RGB multicolor usando valores de 0 a 255 para rojo (red), verde (green) y azul (blue).",
            PropertyList({
                Property("red", kPropertyTypeInteger, 0, 255),
                Property("green", kPropertyTypeInteger, 0, 255),
                Property("blue", kPropertyTypeInteger, 0, 255)
            }),
            std::bind(&RgbLedController::HandleSetColorTool, this, std::placeholders::_1));
    }

    void SetColor(int r, int g, int b) {
        SetChannelDuty(LEDC_CHANNEL_2, r);
        SetChannelDuty(LEDC_CHANNEL_3, g);
        SetChannelDuty(LEDC_CHANNEL_4, b);
        ESP_LOGI(TAG, "LED RGB ajustado a R:%d G:%d B:%d", r, g, b);
    }
};

class ServoController {
private:
    int current_angle_ = 90;

    uint32_t AngleToDuty(int angle) {
        uint32_t min_duty = 410;
        uint32_t max_duty = 2048;
        return min_duty + ((max_duty - min_duty) * angle) / 180;
    }

    ReturnValue HandleSetAngleTool(const PropertyList& properties) {
        int angle = 90;
        for (const auto& prop : properties) {
            if (prop.name() == "angle") {
                angle = prop.value<int>();
                break;
            }
        }
        SetAngle(angle);
        return "{\"status\": \"ok\", \"angle\": " + std::to_string(current_angle_) + "}";
    }

public:
    ServoController(gpio_num_t gpio_num) {
        ledc_timer_config_t ledc_timer = {
            .speed_mode       = LEDC_LOW_SPEED_MODE,
            .duty_resolution  = LEDC_TIMER_14_BIT,
            .timer_num        = LEDC_TIMER_1,
            .freq_hz          = 50,
            .clk_cfg          = LEDC_AUTO_CLK
        };
        ESP_ERROR_CHECK(ledc_timer_config(&ledc_timer));

        ledc_channel_config_t ledc_channel = {
            .gpio_num       = gpio_num,
            .speed_mode     = LEDC_LOW_SPEED_MODE,
            .channel        = LEDC_CHANNEL_1,
            .intr_type      = LEDC_INTR_DISABLE,
            .timer_sel      = LEDC_TIMER_1,
            .duty           = AngleToDuty(90),
            .hpoint         = 0
        };
        ESP_ERROR_CHECK(ledc_channel_config(&ledc_channel));

        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.servo.set_angle",
            "Mueve el servomotor a un ángulo específico entre 0 y 180 grados.",
            PropertyList({
                Property("angle", kPropertyTypeInteger, 0, 180)
            }),
            std::bind(&ServoController::HandleSetAngleTool, this, std::placeholders::_1));
    }

    void SetAngle(int angle) {
        if (angle < 0) angle = 0;
        if (angle > 180) angle = 180;
        current_angle_ = angle;
        ledc_set_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1, AngleToDuty(current_angle_));
        ledc_update_duty(LEDC_LOW_SPEED_MODE, LEDC_CHANNEL_1);
        ESP_LOGI(TAG, "Servo movido a %d grados", current_angle_);
    }
};

class CompactWifiBoard : public WifiBoard {
private:
    Button boot_button_;
    Button touch_button_;
    Button asr_button_;

    i2c_master_bus_handle_t display_i2c_bus_;
    esp_lcd_panel_io_handle_t panel_io_ = nullptr;
    esp_lcd_panel_handle_t panel_ = nullptr;
    Display* display_ = nullptr;

    void InitializeDisplayI2c() {
        i2c_master_bus_config_t bus_config = {
            .i2c_port = (i2c_port_t)0,
            .sda_io_num = DISPLAY_SDA_PIN,
            .scl_io_num = DISPLAY_SCL_PIN,
            .clk_source = I2C_CLK_SRC_DEFAULT,
            .glitch_ignore_cnt = 7,
            .intr_priority = 0,
            .trans_queue_depth = 0,
            .flags = {
                .enable_internal_pullup = 1,
            },
        };
        ESP_ERROR_CHECK(i2c_new_master_bus(&bus_config, &display_i2c_bus_));
    }

    void InitializeSsd1306Display() {
        esp_lcd_panel_io_i2c_config_t io_config = {
            .dev_addr = 0x3C,
            .scl_speed_hz = 400 * 1000,
            .control_phase_bytes = 1,
            .dc_bit_offset = 6,
            .lcd_cmd_bits = 8,
            .lcd_param_bits = 8,
            .on_color_trans_done = nullptr,
            .user_ctx = nullptr,
            .flags = {
.dc_low_on_data = 0,
.disable_control_phase = 0,
},
};
ESP_ERROR_CHECK(esp_lcd_new_panel_io_i2c(display_i2c_bus_, &io_config, &panel_io_));
ESP_LOGI(TAG, "Install SSD1306 driver");
esp_lcd_panel_dev_config_t panel_config = {};
panel_config.reset_gpio_num = GPIO_NUM_NC;
panel_config.bits_per_pixel = 1;
esp_lcd_panel_ssd1306_config_t ssd1306_config = {
.height = static_cast<uint8_t>(DISPLAY_HEIGHT),
};
panel_config.vendor_config = &ssd1306_config;
ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
ESP_LOGI(TAG, "SSD1306 driver installed");
ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
if (esp_lcd_panel_init(panel_) != ESP_OK) {
ESP_LOGE(TAG, "Failed to initialize display");
display_ = new NoDisplay();
return;
}
ESP_LOGI(TAG, "Turning display on");
ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));
display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
}
void OnBootButtonClick() {
g_radio_playing = false;
auto& app = Application::GetInstance();
if (app.GetDeviceState() == kDeviceStateStarting) {
EnterWifiConfigMode();
return;
}
gpio_set_level(BUILTIN_LED_GPIO, 1);
app.ToggleChatState();
}
void OnAsrButtonClick() {
g_radio_playing = false;
std::string wake_word = "你好小智";
Application::GetInstance().WakeWordInvoke(wake_word);
}
void OnTouchPressDown() {
g_radio_playing = false;
gpio_set_level(BUILTIN_LED_GPIO, 1);
Application::GetInstance().StartListening();
}
void OnTouchPressUp() {
gpio_set_level(BUILTIN_LED_GPIO, 0);
Application::GetInstance().StopListening();
}
void InitializeButtons() {
gpio_config_t io_conf = {
.pin_bit_mask = 1ULL << BUILTIN_LED_GPIO,
.mode = GPIO_MODE_OUTPUT,
.pull_up_en = GPIO_PULLUP_DISABLE,
.pull_down_en = GPIO_PULLDOWN_DISABLE,
.intr_type = GPIO_INTR_DISABLE
};
gpio_config(&io_conf);
boot_button_.OnClick(std::bind(&CompactWifiBoard::OnBootButtonClick, this));
asr_button_.OnClick(std::bind(&CompactWifiBoard::OnAsrButtonClick, this));
touch_button_.OnPressDown(std::bind(&CompactWifiBoard::OnTouchPressDown, this));
touch_button_.OnPressUp(std::bind(&CompactWifiBoard::OnTouchPressUp, this));
}
void InitializeTools() {
static LampController lamp(LAMP_GPIO);
static ServoController servo(SERVO_GPIO);
static RgbLedController rgb(RGB_RED_GPIO, RGB_GREEN_GPIO, RGB_BLUE_GPIO);
static RadioPlayerController radio(GetAudioCodec());
}
public:
CompactWifiBoard() : WifiBoard(), boot_button_(BOOT_BUTTON_GPIO), touch_button_(TOUCH_BUTTON_GPIO), asr_button_(ASR_BUTTON_GPIO)
{
InitializeDisplayI2c();
InitializeSsd1306Display();
InitializeButtons();
InitializeTools();
}
virtual AudioCodec* GetAudioCodec() override
{
#ifdef AUDIO_I2S_METHOD_SIMPLEX
static NoAudioCodecSimplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
AUDIO_I2S_SPK_GPIO_BCLK, AUDIO_I2S_SPK_GPIO_LRCK, AUDIO_I2S_SPK_GPIO_DOUT, AUDIO_I2S_MIC_GPIO_SCK, AUDIO_I2S_MIC_GPIO_WS, AUDIO_I2S_MIC_GPIO_DIN);
#else
static NoAudioCodecDuplex audio_codec(AUDIO_INPUT_SAMPLE_RATE, AUDIO_OUTPUT_SAMPLE_RATE,
AUDIO_I2S_GPIO_BCLK, AUDIO_I2S_GPIO_WS, AUDIO_I2S_GPIO_DOUT, AUDIO_I2S_GPIO_DIN);
#endif
return &audio_codec;
}
virtual Display* GetDisplay() override {
return display_;
}
};
DECLARE_BOARD(CompactWifiBoard);
