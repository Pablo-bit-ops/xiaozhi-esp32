#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>

class MusicPlayer {
public:
    static MusicPlayer& GetInstance();
    bool Start(const std::string& url);
    void Stop();
    bool IsPlaying() const { return playing_.load(); }

private:
    MusicPlayer() = default;
    ~MusicPlayer();
    MusicPlayer(const MusicPlayer&) = delete;
    MusicPlayer& operator=(const MusicPlayer&) = delete;
    void Worker(std::string url);

    std::atomic<bool> playing_{false};
    std::mutex mutex_;
    std::thread worker_;
};
