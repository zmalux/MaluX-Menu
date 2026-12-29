// Plays the themes' sounds (theme_decor.hpp) through Windows' own wave output, on a thread of its own so the game never
// waits for the sound card. The device is opened for the first sound and let go after some quiet.
#pragma once
#include "theme_decor.hpp"

#if defined(_WIN32)
// Windows' sound header still says near and far, which shvi/platform.h takes away: empty words around it only
#define near
#define far
#include <mmsystem.h>
#undef near
#undef far
#pragma comment(lib, "winmm.lib")

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

class MenuSound {
public:
    // Never destroyed: a static object's thread would still be joinable when the process ends. Stop() ends it on unload.
    static MenuSound& Get() {
        static MenuSound* s = new MenuSound();
        return *s;
    }
    void Play(int theme, decor::Sfx sfx, int note, int level) {
        if (!decor::HasSounds(theme) || level <= 0) return;
        std::lock_guard<std::mutex> lock(m_);
        if (stop_) return;
        if (!th_.joinable()) th_ = std::thread([this] { Run(); });
        if (queue_.size() >= 2) queue_.pop_front();  // a held key: the newest matter
        queue_.push_back({theme, sfx, note, level});
        cv_.notify_one();
    }
    void Stop() {
        {
            std::lock_guard<std::mutex> lock(m_);
            stop_ = true;
            cv_.notify_one();
        }
        if (th_.joinable()) th_.join();
    }

private:
    struct Order { int theme; decor::Sfx sfx; int note, level; };
    struct Voice { HWAVEOUT out = nullptr; WAVEHDR hdr{}; std::vector<std::int16_t> pcm; };

    static void Silence(Voice& v) {
        if (!v.out) return;
        waveOutReset(v.out);
        if (v.hdr.dwFlags & WHDR_PREPARED) waveOutUnprepareHeader(v.out, &v.hdr, sizeof(v.hdr));
        v.hdr = {};
    }
    void Run() {
        Voice voices[6];  // so a sound may ring on under the next ones
        std::size_t next = 0;
        bool open = false;
        auto close = [&] {
            for (Voice& v : voices) {
                Silence(v);
                if (v.out) waveOutClose(v.out), v.out = nullptr;
            }
            open = false;
        };
        for (;;) {
            Order o;
            {
                std::unique_lock<std::mutex> lock(m_);
                auto ready = [this] { return stop_ || !queue_.empty(); };
                if (open) {
                    if (!cv_.wait_for(lock, std::chrono::seconds(15), ready)) {  // quiet: another device may be the default next time
                        lock.unlock();
                        close();
                        continue;
                    }
                } else {
                    cv_.wait(lock, ready);
                }
                if (stop_) break;
                o = queue_.front();
                queue_.pop_front();
            }
            Voice& v = voices[next++ % 6];
            if (!v.out) {
                WAVEFORMATEX f{};
                f.wFormatTag = WAVE_FORMAT_PCM;
                f.nChannels = 1;
                f.nSamplesPerSec = decor::kRate;
                f.wBitsPerSample = 16;
                f.nBlockAlign = 2;
                f.nAvgBytesPerSec = decor::kRate * 2;
                if (waveOutOpen(&v.out, WAVE_MAPPER, &f, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
                    v.out = nullptr;  // no sound card: silent
                    continue;
                }
                open = true;
            }
            Silence(v);
            v.pcm = decor::Synth(o.theme, o.sfx, o.note, decor::VolumeOf(o.level));
            v.hdr.lpData = reinterpret_cast<LPSTR>(v.pcm.data());
            v.hdr.dwBufferLength = static_cast<DWORD>(v.pcm.size() * sizeof(std::int16_t));
            if (waveOutPrepareHeader(v.out, &v.hdr, sizeof(v.hdr)) == MMSYSERR_NOERROR) waveOutWrite(v.out, &v.hdr, sizeof(v.hdr));
        }
        close();
    }
    std::mutex m_;
    std::condition_variable cv_;
    std::deque<Order> queue_;
    bool stop_ = false;
    std::thread th_;
};
#endif
