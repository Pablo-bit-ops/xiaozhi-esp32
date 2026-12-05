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
#include <esp_timer.h>
#include <esp_sntp.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <driver/i2c_master.h>
#include <driver/ledc.h>
#include <esp_lcd_panel_ops.h>
#include <esp_lcd_panel_vendor.h>
#include <string>
#include <vector>
#include <functional>
#include <cmath>
#include <ctime>
#include <cstdio>

#define TAG "CompactWifiBoard"

static void PlayNokiaBeeps(AudioCodec* codec) {
    if (!codec) return;
    codec->EnableOutput(true);
    const int sample_rate = AUDIO_OUTPUT_SAMPLE_RATE;

    const int notes[][2] = {
        {1319, 130}, {1175, 130}, {740, 260}, {831, 260},
        {1109, 130}, {988, 130},  {587, 260}, {659, 260},
        {988, 130},  {880, 130},  {554, 260}, {659, 260},
        {880, 520}
    };

    for (int rep = 0; rep < 2; rep++) {
        for (const auto& note : notes) {
            int freq = note[0];
            int dur_ms = note[1];
            int total_samples = (sample_rate * dur_ms) / 1000;
            std::vector<int16_t> buf(total_samples);
            for (int i = 0; i < total_samples; i++) {
                double t = static_cast<double>(i) / sample_rate;
                double env = (i < 150) ? (i / 150.0) : ((total_samples - i < 150) ? ((total_samples - i) / 150.0) : 1.0);
                buf[i] = static_cast<int16_t>(9000.0 * env * std::sin(2.0 * M_PI * freq * t));
            }
            codec->OutputData(buf);
            vTaskDelay(pdMS_TO_TICKS(25));
        }
        vTaskDelay(pdMS_TO_TICKS(350));
    }
}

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
        int r = properties["red"].value<int>();
        int g = properties["green"].value<int>();
        int b = properties["blue"].value<int>();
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
        int angle = properties["angle"].value<int>();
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
    }
};

class AlarmAndTimerController {
private:
    AudioCodec* codec_;
    RgbLedController* rgb_;
    ServoController* servo_;
    Display* display_;

    volatile int64_t trigger_epoch_ = 0;
    std::string label_ = "Alarma";

    static void MonitorTask(void* arg) {
        auto* self = static_cast<AlarmAndTimerController*>(arg);
        setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
        tzset();

        while (true) {
            if (self->trigger_epoch_ > 0) {
                time_t now = time(nullptr);
                if (now >= self->trigger_epoch_) {
                    self->trigger_epoch_ = 0;
                    if (self->display_) {
                        self->display_->ShowNotification(("¡" + self->label_ + "!").c_str(), 5000);
                    }
                    if (self->rgb_) self->rgb_->SetColor(255, 220, 0);
                    if (self->servo_) self->servo_->SetAngle(150);
                    PlayNokiaBeeps(self->codec_);
                    if (self->servo_) self->servo_->SetAngle(90);
                    if (self->rgb_) self->rgb_->SetColor(0, 180, 255);
                }
            }
            vTaskDelay(pdMS_TO_TICKS(500));
        }
    }

    ReturnValue HandleSetTimer(const PropertyList& properties) {
        int seconds = properties["seconds"].value<int>();
        if (seconds <= 0) seconds = 10;
        time_t now = time(nullptr);
        trigger_epoch_ = static_cast<int64_t>(now) + seconds;
        label_ = "Temporizador";
        if (display_) {
            display_->ShowNotification(("Temporizador: " + std::to_string(seconds) + "s").c_str(), 4000);
        }
        return "{\"status\": \"ok\", \"seconds\": " + std::to_string(seconds) + "}";
    }

    ReturnValue HandleSetAlarm(const PropertyList& properties) {
        int hour = properties["hour"].value<int>();
        int minute = properties["minute"].value<int>();

        setenv("TZ", "CET-1CEST,M3.5.0,M10.5.0/3", 1);
        tzset();
        time_t now = time(nullptr);
        struct tm tm_info;
        localtime_r(&now, &tm_info);

        tm_info.tm_hour = hour;
        tm_info.tm_min = minute;
        tm_info.tm_sec = 0;
        time_t target = mktime(&tm_info);
        if (target <= now) {
            target += 86400;
        }
        trigger_epoch_ = static_cast<int64_t>(target);
        label_ = "Alarma";

        char buf[32];
        snprintf(buf, sizeof(buf), "Alarma: %02d:%02d", hour, minute);
        if (display_) {
            display_->ShowNotification(buf, 4000);
        }
        return "{\"status\": \"ok\", \"hour\": " + std::to_string(hour) + ", \"minute\": " + std::to_string(minute) + "}";
    }

    ReturnValue HandleCancel(const PropertyList& properties) {
        trigger_epoch_ = 0;
        if (display_) {
            display_->ShowNotification("Alarma cancelada", 3000);
        }
        return "{\"status\": \"cancelled\"}";
    }

public:
    AlarmAndTimerController(AudioCodec* codec, RgbLedController* rgb, ServoController* servo, Display* display)
        : codec_(codec), rgb_(rgb), servo_(servo), display_(display) {
        esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
        esp_sntp_setservername(0, "pool.ntp.org");
        esp_sntp_init();

        xTaskCreate(MonitorTask, "alarm_timer", 4096, this, 4, nullptr);

        auto& mcp_server = McpServer::GetInstance();
        mcp_server.AddTool("self.timer.set",
            "Programa un temporizador de cuenta atrás en segundos (por ejemplo 60 para 1 minuto, 300 para 5 minutos) y suena con pitidos estilo Nokia al terminar.",
            PropertyList({
Property("seconds", kPropertyTypeInteger, 1, 86400)
}),
std::bind(&AlarmAndTimerController::HandleSetTimer, this, std::placeholders::_1));
mcp_server.AddTool("self.alarm.set",
"Programa una alarma a una hora exacta en formato 24 horas (hour de 0 a 23, minute de 0 a 59) en hora española y suena con pitidos estilo Nokia.",
PropertyList({
Property("hour", kPropertyTypeInteger, 0, 23),
Property("minute", kPropertyTypeInteger, 0, 59)
}),
std::bind(&AlarmAndTimerController::HandleSetAlarm, this, std::placeholders::_1));
mcp_server.AddTool("self.alarm.cancel",
"Cancela cualquier alarma o temporizador activo.",
PropertyList(),
std::bind(&AlarmAndTimerController::HandleCancel, this, std::placeholders::_1));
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
esp_lcd_panel_dev_config_t panel_config = {};
panel_config.reset_gpio_num = GPIO_NUM_NC;
panel_config.bits_per_pixel = 1;
esp_lcd_panel_ssd1306_config_t ssd1306_config = {
.height = static_cast<uint8_t>(DISPLAY_HEIGHT),
};
panel_config.vendor_config = &ssd1306_config;
ESP_ERROR_CHECK(esp_lcd_new_panel_ssd1306(panel_io_, &panel_config, &panel_));
ESP_ERROR_CHECK(esp_lcd_panel_reset(panel_));
if (esp_lcd_panel_init(panel_) != ESP_OK) {
display_ = new NoDisplay();
return;
}
ESP_ERROR_CHECK(esp_lcd_panel_disp_on_off(panel_, true));
display_ = new OledDisplay(panel_io_, panel_, DISPLAY_WIDTH, DISPLAY_HEIGHT, DISPLAY_MIRROR_X, DISPLAY_MIRROR_Y);
}
void OnBootButtonClick() {
auto& app = Application::GetInstance();
if (app.GetDeviceState() == kDeviceStateStarting) {
EnterWifiConfigMode();
return;
}
gpio_set_level(BUILTIN_LED_GPIO, 1);
app.ToggleChatState();
}
void OnAsrButtonClick() {
std::string wake_word = "你好小智";
Application::GetInstance().WakeWordInvoke(wake_word);
}
void OnTouchPressDown() {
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
static AlarmAndTimerController alarm_timer(GetAudioCodec(), &rgb, &servo, display_);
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
