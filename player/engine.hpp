#pragma once

#include "fmspc.hpp"
#include "mdx_mem.h"
#include "opna.hpp"

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <future>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace player {

constexpr UINT WM_APP_TRACK_FINISHED = WM_APP + 101;
constexpr UINT WM_APP_STATE_CHANGED  = WM_APP + 102;

enum class PlayStatus {
    Stopped,
    Converting,
    Playing,
    Paused,
    Error
};

enum class LoopMode {
    Off,        // Stop after the last track in the folder
    Directory,  // Wrap around to the first track in the folder
    Single      // Repeat the current track
};

struct VisualSnapshot {
    PlayStatus status = PlayStatus::Stopped;
    std::wstring title;
    std::wstring subtitle;     // e.g. "SPC -> MDX [PCM8] 12 voices | Part 1/1"
    std::wstring errorText;
    std::wstring filePath;

    int sampleRate = 44100;
    int tempo = 235;
    long totalClock = 0;
    long elapsedMs = 0;
    long totalDurationMs = 0;
    int loopCount = 0;
    int tracks = 9;
    int isPcm8 = 0;
    int hasPdx = 0;
    int partIndex = 0;
    int partCount = 1;
    int masterVolume = 100;    // 0..100
    bool muted = false;
    bool opna = false;
    bool nativeMdx = false;

    std::array<MdxTrackState, 16> track{};
    std::array<float, 16> meter{};      // 0..1 smoothed velocity meter
    std::array<float, 16> meterPeak{};  // 0..1 peak hold

    std::array<float, 32> spectrum{};   // 0..1 FFT bands
    std::array<float, 32> specPeak{};   // 0..1 FFT peak hold
    std::array<float, 256> waveL{};     // -1..1 oscilloscope L
    std::array<float, 256> waveR{};     // -1..1 oscilloscope R

    float peakL = 0.0f;
    float peakR = 0.0f;
    uint64_t frameSeq = 0;
};

struct PlaylistEntry {
    std::filesystem::path path;
    std::wstring displayName;
    std::wstring title;
    int durationSec = -1;
    bool metaLoaded = false;
    bool isSpc = true;
    std::shared_ptr<const fm::Bytes> member;
};

class PlayerEngine {
public:
    PlayerEngine();
    ~PlayerEngine();

    void setNotifyWindow(HWND hwnd);

    // Load a folder's playable files and start playing the selected file
    void playFileInFolder(const std::filesystem::path& filePath);
    void playIndex(int index);
    void playNext(bool wrap = true);
    void playPrev();
    void togglePause();
    void stop();
    void seekToMs(long targetMs);
    void seekRelativeMs(long deltaMs);

    void setVolume(int vol0to100);
    int  getVolume() const { return masterVol_.load(); }
    void adjustVolume(int delta) { setVolume(masterVol_.load() + delta); }

    void toggleMute();
    bool toggleOpna();
    bool isMuted() const { return muted_.load(); }

    void setAutoAdvance(bool enabled) { autoAdvance_.store(enabled); }
    bool getAutoAdvance() const { return autoAdvance_.load(); }

    void setLoopMode(LoopMode mode) { loopMode_.store(mode); }
    LoopMode getLoopMode() const { return loopMode_.load(); }
    void cycleLoopMode();
    std::wstring getLoopModeLabel() const;

    void setPcmMode(fm::PcmMode mode) { pcmMode_.store(mode); }
    void cyclePcmMode();
    fm::PcmMode getPcmMode() const { return pcmMode_.load(); }
    std::wstring getPcmModeLabel() const;

    std::shared_ptr<const Opna> currentOpna(std::filesystem::path& path, std::wstring* member=nullptr) const;
    VisualSnapshot getSnapshot() const;

    std::vector<PlaylistEntry> getPlaylist() const;
    int getCurrentIndex() const { return currentIndex_.load(); }
    std::filesystem::path getCurrentFolder() const;

private:
    struct Analysis {
        fm::Song song;
        fm::IsolatedSamples raw;
        bool rhythm=true;
    };
    struct LoadedSong {
        std::filesystem::path path;
        std::wstring memberName;
        std::wstring title;
        std::wstring subtitle;
        std::vector<fm::Bytes> parts;
        std::vector<long> partStartMs;
        fm::Bytes pdx;
        std::shared_ptr<Analysis> analysis;
        std::shared_ptr<Opna> opna;
        bool ready() const { return analysis || !parts.empty(); }
        void generate(bool wantOpna);
        long totalDurationMs = 0;
        bool isSpc = true;
    };

    void startAsyncLoad(PlaylistEntry item);
    void startMetaScan(uint64_t gen);
    void metaScanWorker(uint64_t gen, std::vector<std::filesystem::path> paths);
    void convertWorker(uint64_t reqId, PlaylistEntry item, fm::PcmMode mode);
    void audioLoop();
    void closeCurrentMdx();
    void openPartLocked(int partIdx);
    void updateSpectrumAndWaveLocked(const short* pcm, int frames);

    HWND notifyHwnd_ = nullptr;

    mutable std::mutex playlistMtx_;
    std::filesystem::path currentFolder_;
    std::vector<PlaylistEntry> playlist_;
    std::atomic<int> currentIndex_{-1};

    std::atomic<int> masterVol_{90};
    std::atomic<bool> muted_{false};
    std::atomic<bool> autoAdvance_{true};
    std::atomic<LoopMode> loopMode_{LoopMode::Off};
    std::atomic<fm::PcmMode> pcmMode_{fm::PcmMode::Auto};

    std::atomic<uint64_t> requestId_{0};
    std::atomic<uint64_t> metaGen_{0};
    std::atomic<bool> quit_{false};

    // Audio thread & playback state
    mutable std::mutex stateMtx_;
    std::condition_variable cv_;
    PlayStatus status_ = PlayStatus::Stopped;
    LoadedSong loaded_;
    int currentPart_ = 0;
    long partBaseElapsedMs_ = 0;
    bool preferOpna_ = false;
    bool useOpna_ = false;
    MdxMemHandle* mdx_ = nullptr;
    bool playbackResetRequested_ = false;
    bool playbackStopRequested_ = false;
    bool seekRequested_ = false;
    long seekTargetMs_ = 0;

    // Visual state protected by visMtx_
    mutable std::mutex visMtx_;
    VisualSnapshot vis_;
    std::array<float, 1024> fftRing_{};
    int fftWritePos_ = 0;

    std::vector<std::future<void>> workers_;
    std::thread audioThread_;
};

std::wstring decodeTitleToWide(const std::string& raw);
bool isPlayableExtension(const std::filesystem::path& p);

} // namespace player
