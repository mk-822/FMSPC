#pragma once
#include <array>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace fm {
namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;
constexpr int stepMs = 2;
constexpr int harmonics = 20;
using Spectrum = std::array<double, harmonics>;
constexpr double tickMs = 0.256 * 21;  // Timer B = 235, 4 MHz
constexpr double mdxZero = 14.92;      // MIDI pitch of MDX 0x80 at 4 MHz
constexpr double pi = 3.14159265358979323846;
inline double midi(double hz) { return 69 + 12 * std::log2(hz / 440); }
inline double gain(double tl) { return std::exp2(-tl / 8); }
inline double tl(double gain) { return -8 * std::log2(gain); }

struct Operator {
    int mul = 1, level = 0, attack = 31, decay = 0, sustain = 0;
    int release = 12, sl = 0, dt1 = 0, dt2 = 0, keyScale = 0;
};
struct Patch {
    // Physical YM2151 register order, M1 M2 C1 C2.
    std::array<Operator,4> op;
    int algorithm = 4, feedback = 0;
    double trim = 0; // TL correction for stacked carriers
    int keyShift = 0; // semitones compensating for scaled operator ratios
    bool carrier(int i) const {
        // Register order M1 M2 C1 C2, also used by the MDX volume command.
        return i==3 || (i==2 && algorithm>=4) || (i==1 && algorithm>=5) || algorithm==7;
    }
    const Operator& mainCarrier() const { return op[algorithm<4 ? 3 : 2]; }
};
struct HitCandidate {
    double root = 0, strength = 0;
    Spectrum spectrum{};
};
struct Partial {
    double ratio=0, amplitude=0; // relative to root Hz and total RMS
};
struct Wave {
    int src = 0, start = 0, loop = 0, noise = -1;
    bool looped = false;
    double root = 0, periodicity = 0, brightness = 0, onset = 0;
    int thirdDetune = 0; // signed upper harmonic of a sampled third
    int strikeHarmonic = 0;
    std::vector<double> strikeSamples;
    // Isolated S-DSP output before panning, at 32 kHz.
    std::vector<short> strikeAudio;
    int strikePitch=0;
    double guitarRoot = 0;
    double match = 0;
    Spectrum spectrum{};
    HitCandidate hit;
    std::array<Spectrum,3> stages{};
    std::array<Partial,3> offGrid{};
    double stageRoot=0;
    double referenceScore=0, fitScore=0, harmonicWeight=0;
    std::array<double,8> algorithmScores{};
    int auditions=0;
    std::string kind;
    Patch patch, noiseSeed;
    double pitchTrust=0, noiseRoot=0;
    double wash() const {
        if (!harmonicWeight) return kind=="metal" ? 1. : 0.;
        return (1-pitchTrust)*std::clamp((brightness-.55)/.45,0.,1.);
    }
    double playbackHz(double hz) const {
        return hz+wash()*(std::clamp(hz,90.,260.)-hz);
    }
    int count = 0;
    uint64_t hash = 0;
    std::string route = "FM";
    int firstSlot = -1, slots = 0;
    std::string fmType() const {
        if (auditions && (kind=="kick" || kind=="snare")) return "spectrum";
        return kind;
    }
};
struct Point {
    uint16_t pitch;
    uint8_t pan;
    float power;
};
struct Note {
    int start = 0, wave = 0; // time in stepMs
    int slot = -1;
    std::vector<Point> points;
    // Optional S-DSP control envelope for sustained FM tones. PCM and the
    // instrument classifiers always use the original per-frame signal power.
    std::vector<float> envelope;
    double fmPower(size_t j) const {
        return envelope.empty() ? points[j].power : envelope[j];
    }
    int end() const { return start + int(points.size()); }
};
struct Song {
    std::string title;
    int duration = 0, fade = 0; // milliseconds, duration includes fade
    bool fallbackLength = false;
    std::array<std::vector<Note>,8> tracks;
    std::vector<Wave> waves;
    int noteCount = 0;
    Bytes pdx;
    std::string pdxName;
    std::vector<double> slotRms;
};
enum class PcmMode { Auto, Drums, Off, Manual };
enum class FitMode { Auto, Search, Legacy };
struct Options {
    FitMode fitMode=FitMode::Auto;
    int duration = 0, fade = -1, defaultDuration = 0;
    bool bankOnly = false, details = false, force = false, pcmHits = true;
    PcmMode pcm = PcmMode::Auto;
    std::array<bool,256> pcmSrc{};
    std::array<bool,256> pcmAdd{};
};
struct Part {
    Bytes mdx;
    int first, last, quality;
};
Song trace(const Bytes&, const Options&);
HitCandidate findHit(const std::vector<double>& samples, int first);
double guitarFundamental(const std::vector<double>& samples, int first, const Wave& w);
bool usedAsHit(const Song&, int id);
bool usedAsVoice(const Song&, int id);
bool usedAsCymbal(const Song&, int id);
Wave analyze(const uint8_t* ram, int src, int start, int loop, int noise);
void fit(Song&, FitMode mode=FitMode::Auto);
Patch guitarPatch();
Patch slapPatch(int harmonic);
Patch percussionPatch(const Wave&, bool kick, double duration);
void searchOpm(Wave&, double hz, bool halfRate, FitMode mode);
// Windows OPNA playback optionally needs the isolated 32 kHz signals
// before downsampling and encoding the X68000 PDX.
using IsolatedSamples = std::vector<std::vector<short>>;
void capturePcm(Song&, const Bytes&, const Options&, IsolatedSamples&);
void encodePdx(Song&, const IsolatedSamples&);
void preparePcm(Song&, const Bytes&, const Options&, IsolatedSamples* raw=nullptr);
Bytes encodeDirect(const Song&);
std::vector<Part> encode(const Song&);
std::string opm(const Song&);
std::string report(const Song&);
} // namespace fm
