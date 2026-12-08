#include "music_player.h"

#include <algorithm>
#include <cstring>
#include <vector>

#include <esp_log.h>
#include <esp_pthread.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

extern "C" {
#include "mp3dec.h"
}

#include "application.h"
#include "audio/audio_service.h"
#include "board.h"

#define TAG "MusicPlayer"

MusicPlayer& MusicPlayer::GetInstance() {
    static MusicPlayer instance;
    return instance;
}

MusicPlayer::~MusicPlayer() {
    Stop();
}

bool MusicPlayer::Start(const std::string& url) {
    if (!(url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0)) {
        ESP_LOGE(TAG, "Rejected non-HTTP music URL");
        return false;
    }

    Stop();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        playing_.store(true);
        esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
        cfg.stack_size = 12288;
        cfg.prio = 3;
        cfg.thread_name = "music_mp3";
        esp_pthread_set_cfg(&cfg);
        worker_ = std::thread(&MusicPlayer::Worker, this, url);
    }
    return true;
}

void MusicPlayer::Stop() {
    playing_.store(false);
    std::lock_guard<std::mutex> lock(mutex_);
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

void MusicPlayer::Worker(std::string url) {
    auto* network = Board::GetInstance().GetNetwork();
    if (network == nullptr) {
        ESP_LOGE(TAG, "Network interface unavailable");
        playing_.store(false);
        return;
    }

    auto http = network->CreateHttp(0);
    if (!http) {
        ESP_LOGE(TAG, "Could not create HTTP client");
        playing_.store(false);
        return;
    }

    http->SetTimeout(5000);
    http->SetHeader("Accept", "audio/mpeg, audio/*, */*");
    http->SetHeader("Accept-Encoding", "identity");
    auto opened = http->Open("GET", url);
    if (!opened) {
        ESP_LOGE(TAG, "HTTP open failed: %s", opened.error().ToString().c_str());
        http->Close();
        playing_.store(false);
        return;
    }

    auto status = http->GetStatusCode();
    if (!status || (*status != 200 && *status != 206)) {
        ESP_LOGE(TAG, "Music HTTP status invalid");
        http->Close();
        playing_.store(false);
        return;
    }

    HMP3Decoder decoder = MP3InitDecoder();
    if (decoder == nullptr) {
        ESP_LOGE(TAG, "Could not initialize Helix MP3 decoder");
        http->Close();
        playing_.store(false);
        return;
    }

    // Keep large audio buffers on the heap: classic ESP32 has limited task stack.
    std::vector<unsigned char> input(8192);
    std::vector<int16_t> pcm(2304);
    int bytes_left = 0;
    unsigned char* read_ptr = input.data();
    bool eof = false;
    size_t decoded_frames = 0;

    while (playing_.load()) {
        // Compact unconsumed MP3 bytes before requesting another HTTP chunk.
        if (!eof && bytes_left < 4096) {
            if (read_ptr != input.data() && bytes_left > 0) {
                memmove(input.data(), read_ptr, static_cast<size_t>(bytes_left));
            }
            read_ptr = input.data();
            const size_t room = input.size() - static_cast<size_t>(bytes_left);
            auto received = http->Read(reinterpret_cast<char*>(input.data() + bytes_left), room);
            if (!received) {
                ESP_LOGE(TAG, "Music HTTP read failed: %s", received.error().ToString().c_str());
                break;
            }
            if (*received == 0) {
                eof = true;
            } else {
                bytes_left += static_cast<int>(*received);
            }
        }

        if (bytes_left < 4) {
            if (eof) break;
            vTaskDelay(pdMS_TO_TICKS(5));
            continue;
        }

        const int sync_offset = MP3FindSyncWord(read_ptr, bytes_left);
        if (sync_offset < 0) {
            if (eof) break;
            // Preserve the last three bytes: a frame sync can straddle HTTP chunks.
            if (bytes_left > 3) {
                read_ptr += bytes_left - 3;
                bytes_left = 3;
            }
            continue;
        }
        if (sync_offset > 0) {
            read_ptr += sync_offset;
            bytes_left -= sync_offset;
        }

        unsigned char* before_ptr = read_ptr;
        const int before_left = bytes_left;
        const int decode_result = MP3Decode(decoder, &read_ptr, &bytes_left, pcm.data(), 0);
        if (decode_result != 0) {
            // On an incomplete frame, fetch more bytes. Otherwise advance one byte
            // to search for the next valid MPEG frame without getting stuck.
            if (read_ptr == before_ptr && bytes_left == before_left) {
                if (!eof && bytes_left < static_cast<int>(input.size()) - 512) {
                    continue;
                }
                ++read_ptr;
                --bytes_left;
            }
            continue;
        }

        MP3FrameInfo info{};
        MP3GetLastFrameInfo(decoder, &info);
        if (info.samprate <= 0 || info.nChans <= 0 || info.outputSamps <= 0 || info.outputSamps > 2304) {
            ESP_LOGW(TAG, "Skipping invalid MP3 frame metadata");
            continue;
        }

        std::vector<int16_t> mono;
        if (info.nChans == 2) {
            const int count = info.outputSamps / 2;
            mono.resize(count);
            for (int i = 0; i < count; ++i) {
                mono[i] = static_cast<int16_t>((static_cast<int32_t>(pcm[i * 2]) + pcm[i * 2 + 1]) / 2);
            }
        } else {
            mono.assign(pcm.begin(), pcm.begin() + info.outputSamps);
        }

        // The current firmware already owns the speaker pipeline and resamples
        // mono PCM to the Bread Compact codec's configured output rate.
        if (!Application::GetInstance().GetAudioService().PlayPcmData(std::move(mono), info.samprate)) {
            ESP_LOGW(TAG, "AudioService rejected MP3 PCM frame");
            if (!playing_.load()) break;
        }
        ++decoded_frames;
        if ((decoded_frames % 100) == 0) {
            ESP_LOGI(TAG, "Decoded %u MP3 frames", static_cast<unsigned>(decoded_frames));
        }
    }

    MP3FreeDecoder(decoder);
    http->Close();
    playing_.store(false);
    ESP_LOGI(TAG, "Music stream ended (%u decoded frames)", static_cast<unsigned>(decoded_frames));
}
