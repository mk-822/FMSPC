#include <jni.h>
#include <android/log.h>

#include "fmspc.hpp"
#include "mdx_mem.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <complex>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#define LOG_TAG "FMSPCNative"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

constexpr int kSampleRate = 44100;
constexpr double kPi = 3.14159265358979323846;

struct LoadedSong {
    bool isSpc = true;
    std::string rawTitle;
    std::string subtitle;
    std::vector<fm::Bytes> parts;
    std::vector<int64_t> partStartMs;
    fm::Bytes pdx;
    int64_t totalDurationMs = 0;
};

struct VisualState {
    int64_t elapsedMs = 0;
    int64_t totalDurationMs = 0;
    int partIndex = 0;
    int partCount = 1;
    int tempo = 235;
    int tracks = 9;
    int isPcm8 = 0;
    int hasPdx = 0;
    int loopCount = 0;
    float peakL = 0.0f;
    float peakR = 0.0f;
    std::array<int, 16> keyOn{};
    std::array<int, 16> note{};
    std::array<int, 16> volume{};
    std::array<float, 16> meter{};
    std::array<float, 16> meterPeak{};
    std::array<float, 32> spectrum{};
    std::array<float, 32> specPeak{};
    std::array<float, 256> waveL{};
    std::array<float, 256> waveR{};
};

void fftRadix2(std::vector<std::complex<double>>& a) {
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        double ang = -2.0 * kPi / static_cast<double>(len);
        std::complex<double> wlen(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1.0, 0.0);
            for (size_t j = 0; j < len / 2; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wlen;
            }
        }
    }
}

int parseAsciiDec(const uint8_t* p, int n) {
    int result = 0;
    for (int i = 0; i < n; ++i) {
        if (!p[i] || p[i] == ' ') break;
        if (p[i] < '0' || p[i] > '9') return -1;
        result = 10 * result + (p[i] - '0');
    }
    return result;
}

int parseLittleEndian(const uint8_t* p, int n) {
    unsigned val = 0;
    while (n) val = (val << 8) | p[--n];
    return static_cast<int>(val);
}

std::string extractPdxNameFromMdx(const uint8_t* mdx, size_t len) {
    size_t ptr = 0;
    while (ptr + 2 < len) {
        if (mdx[ptr] == 0x0d && mdx[ptr + 1] == 0x0a && mdx[ptr + 2] == 0x1a) break;
        ++ptr;
    }
    if (ptr + 3 >= len) return {};
    ptr += 3;
    std::string name;
    while (ptr < len && mdx[ptr] != 0x00) {
        name.push_back(static_cast<char>(mdx[ptr++]));
    }
    if (name.empty()) return {};
    if (name.size() < 4 ||
        !(name[name.size() - 4] == '.' &&
          (name[name.size() - 3] == 'p' || name[name.size() - 3] == 'P') &&
          (name[name.size() - 2] == 'd' || name[name.size() - 2] == 'D') &&
          (name[name.size() - 1] == 'x' || name[name.size() - 1] == 'X'))) {
        name += ".pdx";
    }
    return name;
}

jbyteArray makeJByteArray(JNIEnv* env, const uint8_t* data, size_t len) {
    jbyteArray arr = env->NewByteArray(static_cast<jsize>(len));
    if (arr && len > 0) {
        env->SetByteArrayRegion(arr, 0, static_cast<jsize>(len),
                                reinterpret_cast<const jbyte*>(data));
    }
    return arr;
}

jbyteArray makeJByteArrayFromString(JNIEnv* env, const std::string& s) {
    return makeJByteArray(env, reinterpret_cast<const uint8_t*>(s.data()), s.size());
}

class AndroidPlayerCore {
public:
    ~AndroidPlayerCore() {
        close();
    }

    void close() {
        std::lock_guard<std::mutex> lk(mtx_);
        closeMdxLocked();
        loaded_ = LoadedSong{};
        currentPart_ = 0;
        partBaseElapsedMs_ = 0;
        resetVisualLocked();
    }

    bool loadSong(LoadedSong song) {
        std::lock_guard<std::mutex> lk(mtx_);
        closeMdxLocked();
        loaded_ = std::move(song);
        currentPart_ = 0;
        partBaseElapsedMs_ = 0;
        resetVisualLocked();
        if (loaded_.parts.empty()) return false;
        return openPartLocked(0);
    }

    // Returns: 1 = rendered `frames` and more data remains,
    //          0 = rendered `frames` and track finished,
    //         -1 = not loaded / error.
    int renderAudio(int16_t* outStereoPcm, int frames) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (!mdx_ || loaded_.parts.empty() || frames <= 0) {
            return -1;
        }

        int more = mdx_mem_calc_sample(mdx_, outStereoPcm, frames);

        // Apply master volume & mute
        const bool isMuted = muted_.load();
        const int vol = masterVol_.load();
        if (isMuted || vol == 0) {
            std::memset(outStereoPcm, 0, static_cast<size_t>(frames) * 2 * sizeof(int16_t));
        } else if (vol < 100) {
            const float scale = static_cast<float>(vol) / 100.0f;
            for (int i = 0; i < frames * 2; ++i) {
                int v = static_cast<int>(std::lround(outStereoPcm[i] * scale));
                outStereoPcm[i] = static_cast<int16_t>(std::clamp(v, -32768, 32767));
            }
        }

        updateVisualLocked(outStereoPcm, frames);

        if (!more) {
            if (currentPart_ + 1 < static_cast<int>(loaded_.parts.size())) {
                MdxPlayerState st{};
                mdx_mem_get_state(mdx_, &st);
                partBaseElapsedMs_ += st.elapsed_ms;
                ++currentPart_;
                if (openPartLocked(currentPart_)) {
                    return 1;
                }
            }
            return 0;
        }
        return 1;
    }

    bool seekToMs(int64_t targetMs) {
        std::lock_guard<std::mutex> lk(mtx_);
        if (loaded_.parts.empty()) return false;

        int64_t maxMs = loaded_.totalDurationMs > 0 ? loaded_.totalDurationMs : 180000;
        targetMs = std::clamp<int64_t>(targetMs, 0, std::max<int64_t>(0, maxMs - 50));

        int targetPart = 0;
        for (int i = 0; i < static_cast<int>(loaded_.partStartMs.size()); ++i) {
            if (loaded_.partStartMs[i] <= targetMs) {
                targetPart = i;
            } else {
                break;
            }
        }

        currentPart_ = targetPart;
        partBaseElapsedMs_ = loaded_.partStartMs[targetPart];
        if (!openPartLocked(targetPart)) return false;

        int64_t localMs = std::max<int64_t>(0, targetMs - partBaseElapsedMs_);
        if (localMs > 0) {
            mdx_mem_skip_ms(mdx_, static_cast<long>(localMs));
        }

        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.elapsedMs = targetMs;
        vis_.partIndex = currentPart_;
        return true;
    }

    void setVolume(int vol0to100) {
        masterVol_.store(std::clamp(vol0to100, 0, 100));
    }

    void setMuted(bool m) {
        muted_.store(m);
    }

    VisualState getVisualSnapshot() {
        std::lock_guard<std::mutex> vlk(visMtx_);
        return vis_;
    }

    int64_t getCurrentTotalDurationMs() {
        std::lock_guard<std::mutex> lk(mtx_);
        return loaded_.totalDurationMs;
    }

    std::string getCurrentTitleRaw() {
        std::lock_guard<std::mutex> lk(mtx_);
        return loaded_.rawTitle;
    }

private:
    void closeMdxLocked() {
        if (mdx_) {
            mdx_mem_close(mdx_);
            mdx_ = nullptr;
        }
    }

    void resetVisualLocked() {
        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_ = VisualState{};
        vis_.totalDurationMs = loaded_.totalDurationMs;
        vis_.partCount = std::max(1, static_cast<int>(loaded_.parts.size()));
        ringPos_ = 0;
        fftRing_.fill(0.0f);
    }

    bool openPartLocked(int partIdx) {
        closeMdxLocked();
        if (partIdx < 0 || partIdx >= static_cast<int>(loaded_.parts.size())) return false;

        const auto& mdxBytes = loaded_.parts[partIdx];
        const unsigned char* pdxPtr = loaded_.pdx.empty() ? nullptr : loaded_.pdx.data();
        int pdxLen = static_cast<int>(loaded_.pdx.size());
        int maxLoops = loaded_.isSpc ? 1 : 2;

        mdx_ = mdx_mem_open(mdxBytes.data(), static_cast<int>(mdxBytes.size()),
                            pdxPtr, pdxLen, kSampleRate, maxLoops);
        if (!mdx_) return false;

        if (!loaded_.isSpc) {
            char rawTitle[1024]{};
            mdx_mem_get_title(mdx_, rawTitle, sizeof(rawTitle));
            if (rawTitle[0] != '\0') {
                loaded_.rawTitle = rawTitle;
            }
            int sec = mdx_mem_get_length_sec(mdx_);
            if (sec > 0) {
                loaded_.totalDurationMs = static_cast<int64_t>(sec) * 1000;
            }
        }

        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.totalDurationMs = loaded_.totalDurationMs;
        vis_.partIndex = partIdx;
        vis_.partCount = static_cast<int>(loaded_.parts.size());
        return true;
    }

    void updateVisualLocked(const int16_t* pcm, int frames) {
        MdxPlayerState st{};
        if (mdx_) {
            mdx_mem_get_state(mdx_, &st);
        }

        float pkL = 0.0f, pkR = 0.0f;
        for (int i = 0; i < frames; ++i) {
            float l = pcm[i * 2] / 32768.0f;
            float r = pcm[i * 2 + 1] / 32768.0f;
            pkL = std::max(pkL, std::fabs(l));
            pkR = std::max(pkR, std::fabs(r));
            fftRing_[ringPos_] = 0.5f * (l + r);
            ringPos_ = (ringPos_ + 1) & 1023;
        }

        std::array<float, 256> waveL{};
        std::array<float, 256> waveR{};
        const int waveStep = std::max(1, frames / 256);
        for (int i = 0; i < 256; ++i) {
            int idx = std::min(frames - 1, i * waveStep);
            waveL[i] = pcm[idx * 2] / 32768.0f;
            waveR[i] = pcm[idx * 2 + 1] / 32768.0f;
        }

        // 1024-point Hann-windowed FFT -> 32 log-spaced bands
        std::vector<std::complex<double>> fftBuf(1024);
        for (int i = 0; i < 1024; ++i) {
            int idx = (ringPos_ + i) & 1023;
            double win = 0.5 * (1.0 - std::cos(2.0 * kPi * i / 1023.0));
            fftBuf[i] = std::complex<double>(fftRing_[idx] * win, 0.0);
        }
        fftRadix2(fftBuf);

        std::array<float, 32> bands{};
        const double minF = 55.0;
        const double maxF = 16000.0;
        for (int b = 0; b < 32; ++b) {
            double f0 = minF * std::pow(maxF / minF, static_cast<double>(b) / 32.0);
            double f1 = minF * std::pow(maxF / minF, static_cast<double>(b + 1) / 32.0);
            int k0 = std::clamp(static_cast<int>(f0 * 1024.0 / kSampleRate), 1, 511);
            int k1 = std::clamp(static_cast<int>(f1 * 1024.0 / kSampleRate), k0, 511);
            double sum = 0.0;
            for (int k = k0; k <= k1; ++k) {
                sum += std::abs(fftBuf[k]);
            }
            double mag = sum / std::max(1, k1 - k0 + 1) / 256.0;
            double db = 20.0 * std::log10(mag + 1e-6);
            float norm = static_cast<float>((db + 54.0) / 54.0);
            bands[b] = std::clamp(norm, 0.0f, 1.0f);
        }

        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.elapsedMs = partBaseElapsedMs_ + st.elapsed_ms;
        vis_.totalDurationMs = loaded_.totalDurationMs;
        vis_.partIndex = currentPart_;
        vis_.partCount = std::max(1, static_cast<int>(loaded_.parts.size()));
        vis_.tempo = st.tempo;
        vis_.tracks = st.tracks;
        vis_.isPcm8 = st.is_pcm8;
        vis_.hasPdx = st.has_pdx;
        vis_.loopCount = st.loop_count;
        vis_.peakL = pkL;
        vis_.peakR = pkR;
        vis_.waveL = waveL;
        vis_.waveR = waveR;

        for (int ch = 0; ch < 16; ++ch) {
            const auto& t = st.track[ch];
            vis_.keyOn[ch] = t.key_on;
            vis_.note[ch] = t.note;
            vis_.volume[ch] = t.volume;

            float target = (t.key_on && t.volume > 0)
                               ? std::clamp(t.volume / 127.0f, 0.0f, 1.0f)
                               : 0.0f;
            if (target > vis_.meter[ch]) {
                vis_.meter[ch] = target;
            } else {
                vis_.meter[ch] = std::max(0.0f, vis_.meter[ch] * 0.86f - 0.01f);
            }
            if (vis_.meter[ch] > vis_.meterPeak[ch]) {
                vis_.meterPeak[ch] = vis_.meter[ch];
            } else {
                vis_.meterPeak[ch] = std::max(vis_.meter[ch], vis_.meterPeak[ch] - 0.015f);
            }
        }

        for (int b = 0; b < 32; ++b) {
            if (bands[b] > vis_.spectrum[b]) {
                vis_.spectrum[b] = bands[b];
            } else {
                vis_.spectrum[b] = std::max(0.0f, vis_.spectrum[b] * 0.82f - 0.01f);
            }
            if (vis_.spectrum[b] > vis_.specPeak[b]) {
                vis_.specPeak[b] = vis_.spectrum[b];
            } else {
                vis_.specPeak[b] = std::max(vis_.spectrum[b], vis_.specPeak[b] - 0.012f);
            }
        }
    }

    std::mutex mtx_;
    std::mutex visMtx_;
    LoadedSong loaded_;
    MdxMemHandle* mdx_ = nullptr;
    int currentPart_ = 0;
    int64_t partBaseElapsedMs_ = 0;
    std::atomic<int> masterVol_{100};
    std::atomic<bool> muted_{false};
    VisualState vis_;
    std::array<float, 1024> fftRing_{};
    int ringPos_ = 0;
};

AndroidPlayerCore gPlayer;

jobject buildLoadResult(JNIEnv* env, bool ok, const std::string& errorMsg,
                        const std::string& rawTitle, const std::string& subtitle,
                        int64_t totalDurationMs,
                        const std::vector<fm::Bytes>* parts,
                        const std::vector<int64_t>* partStartMs,
                        const fm::Bytes* pdx) {
    jclass cls = env->FindClass("com/fmspc/player/NativeLoadResult");
    jmethodID ctor = env->GetMethodID(
        cls, "<init>",
        "(ZLjava/lang/String;[BLjava/lang/String;J[[B[J[B)V");

    jstring jErr = env->NewStringUTF(errorMsg.c_str());
    jbyteArray jTitleBytes = makeJByteArrayFromString(env, rawTitle);
    jstring jSub = env->NewStringUTF(subtitle.c_str());

    jobjectArray jParts = nullptr;
    jlongArray jStarts = nullptr;
    if (parts && !parts->empty()) {
        jclass byteArrCls = env->FindClass("[B");
        jParts = env->NewObjectArray(static_cast<jsize>(parts->size()), byteArrCls, nullptr);
        for (jsize i = 0; i < static_cast<jsize>(parts->size()); ++i) {
            jbyteArray p = makeJByteArray(env, (*parts)[i].data(), (*parts)[i].size());
            env->SetObjectArrayElement(jParts, i, p);
            env->DeleteLocalRef(p);
        }
        env->DeleteLocalRef(byteArrCls);
    }
    if (partStartMs && !partStartMs->empty()) {
        jStarts = env->NewLongArray(static_cast<jsize>(partStartMs->size()));
        std::vector<jlong> tmp(partStartMs->begin(), partStartMs->end());
        env->SetLongArrayRegion(jStarts, 0, static_cast<jsize>(tmp.size()), tmp.data());
    }

    jbyteArray jPdx = (pdx && !pdx->empty()) ? makeJByteArray(env, pdx->data(), pdx->size()) : nullptr;

    jobject obj = env->NewObject(cls, ctor,
                                 ok ? JNI_TRUE : JNI_FALSE,
                                 jErr, jTitleBytes, jSub,
                                 static_cast<jlong>(totalDurationMs),
                                 jParts, jStarts, jPdx);

    env->DeleteLocalRef(jErr);
    env->DeleteLocalRef(jTitleBytes);
    env->DeleteLocalRef(jSub);
    if (jParts) env->DeleteLocalRef(jParts);
    if (jStarts) env->DeleteLocalRef(jStarts);
    if (jPdx) env->DeleteLocalRef(jPdx);
    env->DeleteLocalRef(cls);
    return obj;
}

} // namespace

extern "C" {

JNIEXPORT jobject JNICALL
Java_com_fmspc_player_NativeBridge_nativeConvertAndLoadSpc(
    JNIEnv* env, jobject /*thiz*/, jbyteArray jSpcBytes, jint pcmModeInt, jint defaultDurationMs) {
    if (!jSpcBytes) {
        return buildLoadResult(env, false, "Empty SPC buffer", "", "", 0, nullptr, nullptr, nullptr);
    }

    jsize len = env->GetArrayLength(jSpcBytes);
    if (len < 0x10180) {
        return buildLoadResult(env, false, "Invalid SPC file (too small)", "", "", 0, nullptr, nullptr, nullptr);
    }

    fm::Bytes source(static_cast<size_t>(len));
    env->GetByteArrayRegion(jSpcBytes, 0, len, reinterpret_cast<jbyte*>(source.data()));

    try {
        fm::Options opt;
        switch (pcmModeInt) {
            case 1: opt.pcm = fm::PcmMode::Drums; break;
            case 2: opt.pcm = fm::PcmMode::Off; break;
            default: opt.pcm = fm::PcmMode::Auto; break;
        }
        opt.defaultDuration = defaultDurationMs > 0 ? defaultDurationMs : 180000;

        auto song = fm::trace(source, opt);
        fm::fit(song);
        fm::preparePcm(song, source, opt);
        auto parts = fm::encode(song);
        if (parts.empty()) {
            return buildLoadResult(env, false, "Encoded MDX has no data", "", "", 0, nullptr, nullptr, nullptr);
        }

        LoadedSong loaded;
        loaded.isSpc = true;
        loaded.rawTitle = (song.title == "FMSPC") ? "" : song.title;
        loaded.totalDurationMs = song.duration;
        for (auto& p : parts) {
            loaded.parts.push_back(std::move(p.mdx));
            loaded.partStartMs.push_back(static_cast<int64_t>(std::lround(p.first * fm::tickMs)));
        }
        loaded.pdx = std::move(song.pdx);

        std::ostringstream sub;
        sub << "SPC->MDX | " << song.waves.size() << " voices | "
            << song.noteCount << " notes | "
            << (loaded.pdx.empty() ? "FM-8ch" : "FM+PCM8");
        if (loaded.parts.size() > 1) {
            sub << " | " << loaded.parts.size() << " parts";
        }
        loaded.subtitle = sub.str();

        // Keep copies for return value (to save to Android cache) before moving into player
        auto retParts = loaded.parts;
        auto retStarts = loaded.partStartMs;
        auto retPdx = loaded.pdx;
        auto retTitle = loaded.rawTitle;
        auto retSub = loaded.subtitle;
        auto retDur = loaded.totalDurationMs;

        if (!gPlayer.loadSong(std::move(loaded))) {
            return buildLoadResult(env, false, "Failed to open converted MDX", "", "", 0, nullptr, nullptr, nullptr);
        }

        return buildLoadResult(env, true, "", retTitle, retSub, retDur, &retParts, &retStarts, &retPdx);
    } catch (const std::exception& ex) {
        LOGE("SPC conversion failed: %s", ex.what());
        return buildLoadResult(env, false, ex.what(), "", "", 0, nullptr, nullptr, nullptr);
    } catch (...) {
        LOGE("SPC conversion failed: unknown error");
        return buildLoadResult(env, false, "Unknown native error", "", "", 0, nullptr, nullptr, nullptr);
    }
}

JNIEXPORT jboolean JNICALL
Java_com_fmspc_player_NativeBridge_nativeLoadCachedParts(
    JNIEnv* env, jobject /*thiz*/,
    jobjectArray jParts, jlongArray jPartStartMs, jbyteArray jPdx,
    jbyteArray jRawTitle, jstring jSubtitle, jlong totalDurationMs, jboolean isSpc) {
    if (!jParts || !jPartStartMs) return JNI_FALSE;

    jsize numParts = env->GetArrayLength(jParts);
    jsize numStarts = env->GetArrayLength(jPartStartMs);
    if (numParts <= 0 || numParts != numStarts) return JNI_FALSE;

    LoadedSong loaded;
    loaded.isSpc = (isSpc == JNI_TRUE);
    loaded.totalDurationMs = totalDurationMs;

    std::vector<jlong> starts(static_cast<size_t>(numStarts));
    env->GetLongArrayRegion(jPartStartMs, 0, numStarts, starts.data());

    for (jsize i = 0; i < numParts; ++i) {
        auto partArr = static_cast<jbyteArray>(env->GetObjectArrayElement(jParts, i));
        if (!partArr) return JNI_FALSE;
        jsize plen = env->GetArrayLength(partArr);
        fm::Bytes bytes(static_cast<size_t>(plen));
        if (plen > 0) {
            env->GetByteArrayRegion(partArr, 0, plen, reinterpret_cast<jbyte*>(bytes.data()));
        }
        env->DeleteLocalRef(partArr);
        loaded.parts.push_back(std::move(bytes));
        loaded.partStartMs.push_back(static_cast<int64_t>(starts[i]));
    }

    if (jPdx) {
        jsize pdxLen = env->GetArrayLength(jPdx);
        if (pdxLen > 0) {
            loaded.pdx.resize(static_cast<size_t>(pdxLen));
            env->GetByteArrayRegion(jPdx, 0, pdxLen, reinterpret_cast<jbyte*>(loaded.pdx.data()));
        }
    }

    if (jRawTitle) {
        jsize tlen = env->GetArrayLength(jRawTitle);
        if (tlen > 0) {
            loaded.rawTitle.resize(static_cast<size_t>(tlen));
            env->GetByteArrayRegion(jRawTitle, 0, tlen, reinterpret_cast<jbyte*>(loaded.rawTitle.data()));
        }
    }

    if (jSubtitle) {
        const char* s = env->GetStringUTFChars(jSubtitle, nullptr);
        if (s) {
            loaded.subtitle = s;
            env->ReleaseStringUTFChars(jSubtitle, s);
        }
    }

    return gPlayer.loadSong(std::move(loaded)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jobject JNICALL
Java_com_fmspc_player_NativeBridge_nativeLoadMdx(
    JNIEnv* env, jobject /*thiz*/, jbyteArray jMdxBytes, jbyteArray jPdxBytes) {
    if (!jMdxBytes) {
        return buildLoadResult(env, false, "Empty MDX buffer", "", "", 0, nullptr, nullptr, nullptr);
    }

    jsize mdxLen = env->GetArrayLength(jMdxBytes);
    if (mdxLen < 16) {
        return buildLoadResult(env, false, "Invalid MDX file", "", "", 0, nullptr, nullptr, nullptr);
    }

    LoadedSong loaded;
    loaded.isSpc = false;
    fm::Bytes mdx(static_cast<size_t>(mdxLen));
    env->GetByteArrayRegion(jMdxBytes, 0, mdxLen, reinterpret_cast<jbyte*>(mdx.data()));
    loaded.parts.push_back(std::move(mdx));
    loaded.partStartMs.push_back(0);

    if (jPdxBytes) {
        jsize pdxLen = env->GetArrayLength(jPdxBytes);
        if (pdxLen > 0) {
            loaded.pdx.resize(static_cast<size_t>(pdxLen));
            env->GetByteArrayRegion(jPdxBytes, 0, pdxLen, reinterpret_cast<jbyte*>(loaded.pdx.data()));
        }
    }

    loaded.subtitle = loaded.pdx.empty() ? "MDX Direct | FM-8ch" : "MDX Direct | FM+PCM";
    std::string sub = loaded.subtitle;

    if (!gPlayer.loadSong(std::move(loaded))) {
        return buildLoadResult(env, false, "Failed to open MDX file", "", "", 0, nullptr, nullptr, nullptr);
    }

    return buildLoadResult(env, true, "",
                           gPlayer.getCurrentTitleRaw(),
                           sub,
                           gPlayer.getCurrentTotalDurationMs(),
                           nullptr, nullptr, nullptr);
}

JNIEXPORT jstring JNICALL
Java_com_fmspc_player_NativeBridge_nativeExtractPdxName(
    JNIEnv* env, jobject /*thiz*/, jbyteArray jMdxBytes) {
    if (!jMdxBytes) return nullptr;
    jsize len = env->GetArrayLength(jMdxBytes);
    if (len < 16) return nullptr;
    std::vector<uint8_t> buf(static_cast<size_t>(std::min<jsize>(len, 4096)));
    env->GetByteArrayRegion(jMdxBytes, 0, static_cast<jsize>(buf.size()),
                            reinterpret_cast<jbyte*>(buf.data()));
    std::string name = extractPdxNameFromMdx(buf.data(), buf.size());
    if (name.empty()) return nullptr;
    return env->NewStringUTF(name.c_str());
}

JNIEXPORT jbyteArray JNICALL
Java_com_fmspc_player_NativeBridge_nativeReadSpcTitleRaw(
    JNIEnv* env, jobject /*thiz*/, jbyteArray jSpcBytes) {
    if (!jSpcBytes) return nullptr;
    jsize totalSize = env->GetArrayLength(jSpcBytes);
    if (totalSize < 0x100) return nullptr;

    uint8_t hdr[256]{};
    env->GetByteArrayRegion(jSpcBytes, 0, 256, reinterpret_cast<jbyte*>(hdr));

    std::string rawTitle;
    if (hdr[0x23] == 0x1a) {
        for (int i = 46; i < 78 && hdr[i] >= 32; ++i) {
            rawTitle.push_back(static_cast<char>(hdr[i]));
        }
        while (!rawTitle.empty() && rawTitle.back() == ' ') rawTitle.pop_back();
    }

    if (totalSize >= 0x10208) {
        uint8_t xhdr[8]{};
        env->GetByteArrayRegion(jSpcBytes, 0x10200, 8, reinterpret_cast<jbyte*>(xhdr));
        if (std::memcmp(xhdr, "xid6", 4) == 0) {
            size_t chunkLen = static_cast<size_t>(parseLittleEndian(xhdr + 4, 4));
            size_t avail = static_cast<size_t>(totalSize) - 0x10208;
            size_t toRead = std::min({chunkLen, avail, static_cast<size_t>(65536)});
            if (toRead > 0) {
                std::vector<uint8_t> xb(toRead);
                env->GetByteArrayRegion(jSpcBytes, 0x10208, static_cast<jsize>(toRead),
                                        reinterpret_cast<jbyte*>(xb.data()));
                size_t pos = 0;
                while (pos + 4 <= toRead) {
                    int id = xb[pos], type = xb[pos + 1];
                    size_t sz = static_cast<size_t>(parseLittleEndian(xb.data() + pos + 2, 2));
                    pos += 4;
                    if (!type) continue;
                    if (pos + sz > toRead) break;
                    if (type == 1 && id == 0x01 && sz > 0) {
                        std::string xt(reinterpret_cast<const char*>(xb.data() + pos), sz);
                        while (!xt.empty() && (xt.back() == '\0' || xt.back() == ' ')) xt.pop_back();
                        if (!xt.empty()) rawTitle = xt;
                    }
                    pos += (sz + 3) & ~size_t(3);
                }
            }
        }
    }

    if (rawTitle.empty()) return nullptr;
    return makeJByteArrayFromString(env, rawTitle);
}

JNIEXPORT jint JNICALL
Java_com_fmspc_player_NativeBridge_nativeRenderAudio(
    JNIEnv* env, jobject /*thiz*/, jshortArray jOutPcm, jint frames) {
    if (!jOutPcm || frames <= 0) return -1;
    jsize cap = env->GetArrayLength(jOutPcm);
    if (cap < frames * 2) frames = cap / 2;
    if (frames <= 0) return -1;

    std::vector<int16_t> buf(static_cast<size_t>(frames) * 2);
    int status = gPlayer.renderAudio(buf.data(), frames);
    if (status >= 0) {
        env->SetShortArrayRegion(jOutPcm, 0, frames * 2, buf.data());
    }
    return status;
}

JNIEXPORT jboolean JNICALL
Java_com_fmspc_player_NativeBridge_nativeSeekMs(
    JNIEnv* /*env*/, jobject /*thiz*/, jlong targetMs) {
    return gPlayer.seekToMs(targetMs) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_fmspc_player_NativeBridge_nativeSetVolume(
    JNIEnv* /*env*/, jobject /*thiz*/, jint vol0to100) {
    gPlayer.setVolume(vol0to100);
}

JNIEXPORT void JNICALL
Java_com_fmspc_player_NativeBridge_nativeSetMuted(
    JNIEnv* /*env*/, jobject /*thiz*/, jboolean muted) {
    gPlayer.setMuted(muted == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_com_fmspc_player_NativeBridge_nativeClose(
    JNIEnv* /*env*/, jobject /*thiz*/) {
    gPlayer.close();
}

JNIEXPORT void JNICALL
Java_com_fmspc_player_NativeBridge_nativeFillSnapshot(
    JNIEnv* env, jobject /*thiz*/,
    jlongArray jLongs,     // [elapsedMs, totalDurationMs]
    jintArray jInts,       // [partIndex, partCount, tempo, tracks, isPcm8, hasPdx, loopCount]
    jintArray jKeyOn,      // 16
    jintArray jNote,       // 16
    jfloatArray jMeter,    // 16
    jfloatArray jMeterPk,  // 16
    jfloatArray jSpectrum, // 32
    jfloatArray jSpecPk,   // 32
    jfloatArray jWaveL,    // 256
    jfloatArray jWaveR     // 256
) {
    VisualState st = gPlayer.getVisualSnapshot();

    if (jLongs && env->GetArrayLength(jLongs) >= 2) {
        jlong vals[2] = {st.elapsedMs, st.totalDurationMs};
        env->SetLongArrayRegion(jLongs, 0, 2, vals);
    }
    if (jInts && env->GetArrayLength(jInts) >= 7) {
        jint vals[7] = {st.partIndex, st.partCount, st.tempo, st.tracks,
                        st.isPcm8, st.hasPdx, st.loopCount};
        env->SetIntArrayRegion(jInts, 0, 7, vals);
    }
    if (jKeyOn && env->GetArrayLength(jKeyOn) >= 16) {
        env->SetIntArrayRegion(jKeyOn, 0, 16, st.keyOn.data());
    }
    if (jNote && env->GetArrayLength(jNote) >= 16) {
        env->SetIntArrayRegion(jNote, 0, 16, st.note.data());
    }
    if (jMeter && env->GetArrayLength(jMeter) >= 16) {
        env->SetFloatArrayRegion(jMeter, 0, 16, st.meter.data());
    }
    if (jMeterPk && env->GetArrayLength(jMeterPk) >= 16) {
        env->SetFloatArrayRegion(jMeterPk, 0, 16, st.meterPeak.data());
    }
    if (jSpectrum && env->GetArrayLength(jSpectrum) >= 32) {
        env->SetFloatArrayRegion(jSpectrum, 0, 32, st.spectrum.data());
    }
    if (jSpecPk && env->GetArrayLength(jSpecPk) >= 32) {
        env->SetFloatArrayRegion(jSpecPk, 0, 32, st.specPeak.data());
    }
    if (jWaveL && env->GetArrayLength(jWaveL) >= 256) {
        env->SetFloatArrayRegion(jWaveL, 0, 256, st.waveL.data());
    }
    if (jWaveR && env->GetArrayLength(jWaveR) >= 256) {
        env->SetFloatArrayRegion(jWaveR, 0, 256, st.waveR.data());
    }
}

} // extern "C"
