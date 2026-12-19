#include "engine.hpp"
#include "rsn.hpp"

#include <mmsystem.h>

#include <algorithm>
#include <cmath>
#include <complex>
#include <cstring>
#include <fstream>
#include <sstream>

namespace player {

namespace fs = std::filesystem;

namespace {

constexpr int kSampleRate = 44100;
constexpr int kBufferFrames = 1024;
constexpr int kNumBuffers = 4;
constexpr double kPi = 3.14159265358979323846;

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
    }
    return s;
}

fm::Bytes readAllBytes(const fs::path& p, size_t maxBytes) {
    std::ifstream f(p, std::ios::binary | std::ios::ate);
    if (!f) throw std::runtime_error("Cannot open file");
    auto sz = f.tellg();
    if (sz <= 0 || static_cast<size_t>(sz) > maxBytes)
        throw std::runtime_error("Invalid file size");
    fm::Bytes buf(static_cast<size_t>(sz));
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(buf.data()), sz))
        throw std::runtime_error("Failed to read file");
    return buf;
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

struct QuickMeta {
    std::wstring title;
    int durationSec = -1;
};

QuickMeta readQuickMeta(const fs::path& path,const fm::Bytes* data=nullptr) {
    QuickMeta out;
    std::wstring ext = toLowerW(path.extension().wstring());
    std::ifstream file;
    std::istringstream member;
    if (data) member.str(std::string(data->begin(),data->end()));
    else file.open(path,std::ios::binary|std::ios::ate);
    std::istream& f=data ? static_cast<std::istream&>(member):static_cast<std::istream&>(file);
    if (!f) return out;
    auto totalSize=data ? data->size():static_cast<size_t>(f.tellg());

    if (ext == L".spc") {
        if (totalSize < 0x100) return out;
        // Read 256-byte SPC header for ID666
        uint8_t hdr[256]{};
        f.seekg(0);
        if (!f.read(reinterpret_cast<char*>(hdr), 256)) return out;

        std::string rawTitle;
        int lengthMs = 0;
        int fadeMs = -1;

        if (hdr[0x23] == 0x1a) {
            for (int i = 46; i < 78 && hdr[i] >= 32; ++i) rawTitle.push_back(static_cast<char>(hdr[i]));
            while (!rawTitle.empty() && rawTitle.back() == ' ') rawTitle.pop_back();

            int sec = parseAsciiDec(hdr + 169, 3);
            fadeMs = parseAsciiDec(hdr + 172, 5);
            if (sec < 0 || (hdr[170] == 0 && hdr[169] != 0 && hdr[176] >= 32) ||
                (sec == 0 && hdr[170] != 0) || fadeMs < 0) {
                sec = parseLittleEndian(hdr + 169, 3);
                fadeMs = parseLittleEndian(hdr + 172, 4);
            }
            if (sec > 0 && sec <= 3600) lengthMs = sec * 1000;
        }

        // Check extended xid6 tag at 0x10200
        if (totalSize >= 0x10208) {
            uint8_t xhdr[8]{};
            f.seekg(0x10200);
            if (f.read(reinterpret_cast<char*>(xhdr), 8) && std::memcmp(xhdr, "xid6", 4) == 0) {
                size_t chunkLen = static_cast<size_t>(parseLittleEndian(xhdr + 4, 4));
                size_t avail = totalSize - 0x10208;
                size_t toRead = std::min({chunkLen, avail, static_cast<size_t>(65536)});
                std::vector<uint8_t> xb(toRead);
                if (toRead > 0 && f.read(reinterpret_cast<char*>(xb.data()), static_cast<std::streamsize>(toRead))) {
                    size_t pos = 0;
                    int64_t intro = 0, loop = 0, tail = 0, times = 2;
                    while (pos + 4 <= toRead) {
                        int id = xb[pos], type = xb[pos + 1];
                        size_t sz = static_cast<size_t>(parseLittleEndian(xb.data() + pos + 2, 2));
                        pos += 4;
                        if (!type) {
                            if (id == 0x35 && sz) times = static_cast<int64_t>(sz);
                            continue;
                        }
                        if (pos + sz > toRead) break;
                        if (type == 1 && id == 0x01 && sz > 0) {
                            // Extended song title
                            std::string xt(reinterpret_cast<const char*>(xb.data() + pos), sz);
                            while (!xt.empty() && (xt.back() == '\0' || xt.back() == ' ')) xt.pop_back();
                            if (!xt.empty()) rawTitle = xt;
                        } else if (type == 4 && sz == 4) {
                            int v = parseLittleEndian(xb.data() + pos, 4);
                            if (id == 0x30) intro = v;
                            if (id == 0x31) loop = v;
                            if (id == 0x32) tail = v;
                            if (id == 0x33) fadeMs = v / 64;
                        }
                        pos += (sz + 3) & ~size_t(3);
                    }
                    int64_t total = (intro + loop * times + tail) / 64;
                    if (total > 0 && total <= 3600000) lengthMs = static_cast<int>(total);
                }
            }
        }

        if (!lengthMs) {
            lengthMs = 180000; // Matches player's 3-minute default
            fadeMs = 5000;
        }
        if (fadeMs < 0 || fadeMs > 60000) fadeMs = 0;
        out.durationSec = (lengthMs + fadeMs + 500) / 1000;
        out.title = decodeTitleToWide(rawTitle);
    } else if (ext == L".mdx") {
        // Read MDX header title (ends with 0x0d 0x0a 0x1a)
        size_t toRead = std::min(totalSize, static_cast<size_t>(1024));
        std::vector<uint8_t> buf(toRead);
        f.seekg(0);
        if (toRead > 3 && f.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(toRead))) {
            size_t ptr = 0;
            while (ptr + 2 < toRead) {
                if (buf[ptr] == 0x0d && buf[ptr + 1] == 0x0a && buf[ptr + 2] == 0x1a) break;
                ++ptr;
            }
            if (ptr + 2 < toRead) {
                std::string raw(reinterpret_cast<const char*>(buf.data()), ptr);
                out.title = decodeTitleToWide(raw);
            }
        }
        // Compute duration cleanly via mdx_mem_open (no PDX needed for length calc)
        if (totalSize <= 1024 * 1024) {
            try {
                auto all = readAllBytes(path, 1024 * 1024);
                MdxMemHandle* h = mdx_mem_open(all.data(), static_cast<int>(all.size()), nullptr, 0, kSampleRate, 2);
                if (h) {
                    int sec = mdx_mem_get_length_sec(h);
                    if (sec > 0) out.durationSec = sec;
                    mdx_mem_close(h);
                }
            } catch (...) {}
        }
    }
    return out;
}

// Parse PDX name referenced in raw MDX header
std::string extractPdxNameFromMdx(const fm::Bytes& mdx) {
    size_t len = mdx.size();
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

fm::Bytes tryLoadSiblingPdx(const fs::path& mdxPath, const std::string& pdxName) {
    if (pdxName.empty()) return {};
    fs::path dir = mdxPath.parent_path();
    std::wstring targetLower = toLowerW(decodeTitleToWide(pdxName));
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (toLowerW(entry.path().filename().wstring()) == targetLower) {
            try {
                return readAllBytes(entry.path(), 32 * 1024 * 1024);
            } catch (...) {
                return {};
            }
        }
    }
    return {};
}

// In-place radix-2 Cooley-Tukey FFT (N must be power of 2)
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

} // namespace

std::wstring decodeTitleToWide(const std::string& raw) {
    if (raw.empty()) return {};
    // Try strict UTF-8 first
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (n > 0) {
        std::wstring out(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                            raw.data(), static_cast<int>(raw.size()), out.data(), n);
        return out;
    }
    // Fallback to Shift-JIS (CP932) for classic X68000 MDX titles
    n = MultiByteToWideChar(932, 0, raw.data(), static_cast<int>(raw.size()), nullptr, 0);
    if (n > 0) {
        std::wstring out(static_cast<size_t>(n), L'\0');
        MultiByteToWideChar(932, 0, raw.data(), static_cast<int>(raw.size()), out.data(), n);
        return out;
    }
    std::wstring ascii;
    ascii.reserve(raw.size());
    for (unsigned char c : raw) ascii.push_back(c >= 32 && c < 127 ? wchar_t(c) : L'?');
    return ascii;
}

bool isPlayableExtension(const fs::path& p) {
    std::wstring ext = toLowerW(p.extension().wstring());
    return ext == L".spc" || ext == L".mdx" || ext == L".rsn";
}

PlayerEngine::PlayerEngine() {
    vis_.sampleRate = kSampleRate;
    vis_.masterVolume = masterVol_.load();
    audioThread_ = std::thread(&PlayerEngine::audioLoop, this);
}

PlayerEngine::~PlayerEngine() {
    quit_.store(true);
    requestId_.fetch_add(1);
    metaGen_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        playbackStopRequested_ = true;
    }
    cv_.notify_all();
    workers_.clear(); // Finish metadata and archive reads before releasing the engine.
    if (audioThread_.joinable()) audioThread_.join();
    closeCurrentMdx();
}

void PlayerEngine::setNotifyWindow(HWND hwnd) {
    notifyHwnd_ = hwnd;
}

void PlayerEngine::playFileInFolder(const fs::path& filePath) {
    if (toLowerW(filePath.extension().wstring())==L".rsn") {
        PlaylistEntry album;
        album.path=filePath;
        album.displayName=filePath.filename().wstring();
        startAsyncLoad(std::move(album));
        return;
    }
    requestId_.fetch_add(1); // Supersede an in-flight RSN before replacing its playlist.
    fs::path dir = filePath.parent_path();
    std::vector<PlaylistEntry> list;
    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(dir, ec)) {
        if (!entry.is_regular_file(ec)) continue;
        if (!isPlayableExtension(entry.path()) || toLowerW(entry.path().extension().wstring())==L".rsn") continue;
        PlaylistEntry item;
        item.path = entry.path();
        item.displayName = entry.path().filename().wstring();
        item.isSpc = (toLowerW(entry.path().extension().wstring()) == L".spc");
        list.push_back(std::move(item));
    }
    std::sort(list.begin(), list.end(), [](const PlaylistEntry& a, const PlaylistEntry& b) {
        return toLowerW(a.displayName) < toLowerW(b.displayName);
    });

    int idx = -1;
    std::wstring targetLower = toLowerW(filePath.filename().wstring());
    for (int i = 0; i < static_cast<int>(list.size()); ++i) {
        if (toLowerW(list[i].displayName) == targetLower) {
            idx = i;
            break;
        }
    }
    if (idx < 0 && fs::is_regular_file(filePath, ec)) {
        PlaylistEntry item;
        item.path = filePath;
        item.displayName = filePath.filename().wstring();
        item.isSpc = (toLowerW(filePath.extension().wstring()) == L".spc");
        list.push_back(std::move(item));
        idx = static_cast<int>(list.size()) - 1;
    }

    bool folderChanged = false;
    {
        std::lock_guard<std::mutex> lk(playlistMtx_);
        folderChanged = (currentFolder_ != dir) || (playlist_.size() != list.size());
        if (folderChanged) {
            currentFolder_ = dir;
            playlist_ = std::move(list);
        }
    }
    if (folderChanged) {
        uint64_t gen = metaGen_.fetch_add(1) + 1;
        startMetaScan(gen);
    }
    if (idx >= 0) {
        playIndex(idx);
    }
}

void PlayerEngine::startMetaScan(uint64_t gen) {
    std::vector<fs::path> paths;
    {
        std::lock_guard<std::mutex> lk(playlistMtx_);
        paths.reserve(playlist_.size());
        for (const auto& e : playlist_) paths.push_back(e.path);
    }
    if (paths.empty()) return;
    workers_.push_back(std::async(std::launch::async,&PlayerEngine::metaScanWorker,this,gen,std::move(paths)));
}

void PlayerEngine::metaScanWorker(uint64_t gen, std::vector<fs::path> paths) {
    for (size_t i = 0; i < paths.size(); ++i) {
        if (quit_.load() || metaGen_.load() != gen) return;
        QuickMeta qm = readQuickMeta(paths[i]);
        if (quit_.load() || metaGen_.load() != gen) return;
        {
            std::lock_guard<std::mutex> lk(playlistMtx_);
            if (metaGen_.load() == gen && i < playlist_.size()) {
                if (playlist_[i].title.empty() && !qm.title.empty()) {
                    playlist_[i].title = std::move(qm.title);
                }
                if (playlist_[i].durationSec < 0 && qm.durationSec >= 0) {
                    playlist_[i].durationSec = qm.durationSec;
                }
                playlist_[i].metaLoaded = true;
            }
        }
        // Throttle: ~0.1s per file so CPU/disk overhead is virtually zero
        for (int s = 0; s < 5; ++s) {
            if (quit_.load() || metaGen_.load() != gen) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }
}

void PlayerEngine::playIndex(int index) {
    PlaylistEntry item;
    {
        std::lock_guard<std::mutex> lk(playlistMtx_);
        if (index < 0 || index >= static_cast<int>(playlist_.size())) return;
        currentIndex_.store(index);
        item=playlist_[index];
    }
    startAsyncLoad(std::move(item));
}

void PlayerEngine::playNext(bool wrap) {
    int nextIdx = -1;
    {
        std::lock_guard<std::mutex> lk(playlistMtx_);
        int n = static_cast<int>(playlist_.size());
        if (n <= 0) return;
        int cur = currentIndex_.load();
        if (cur + 1 < n) {
            nextIdx = cur + 1;
        } else if (wrap) {
            nextIdx = 0;
        } else {
            return;
        }
    }
    playIndex(nextIdx);
}

void PlayerEngine::playPrev() {
    int prevIdx = -1;
    {
        std::lock_guard<std::mutex> lk(playlistMtx_);
        int n = static_cast<int>(playlist_.size());
        if (n <= 0) return;
        int cur = currentIndex_.load();
        prevIdx = (cur > 0) ? (cur - 1) : (n - 1);
    }
    playIndex(prevIdx);
}

void PlayerEngine::togglePause() {
    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (status_ == PlayStatus::Playing) {
            status_ = PlayStatus::Paused;
        } else if (status_ == PlayStatus::Paused) {
            status_ = PlayStatus::Playing;
        } else if (status_ == PlayStatus::Stopped && loaded_.ready()) {
            currentPart_ = 0;
            partBaseElapsedMs_ = 0;
            playbackResetRequested_ = true;
            status_ = PlayStatus::Playing;
        }
    }
    {
        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.status = status_;
    }
    cv_.notify_all();
    if (notifyHwnd_) PostMessageW(notifyHwnd_, WM_APP_STATE_CHANGED, 0, 0);
}

void PlayerEngine::stop() {
    requestId_.fetch_add(1);
    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        status_ = PlayStatus::Stopped;
        playbackStopRequested_ = true;
        seekRequested_ = false;
    }
    {
        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.status = PlayStatus::Stopped;
        vis_.elapsedMs = 0;
        vis_.meter.fill(0.0f);
        vis_.meterPeak.fill(0.0f);
        vis_.spectrum.fill(0.0f);
        vis_.specPeak.fill(0.0f);
        vis_.waveL.fill(0.0f);
        vis_.waveR.fill(0.0f);
        for (auto& t : vis_.track) {
            t.key_on = 0;
            t.note = -1;
        }
    }
    cv_.notify_all();
    if (notifyHwnd_) PostMessageW(notifyHwnd_, WM_APP_STATE_CHANGED, 0, 0);
}

void PlayerEngine::seekToMs(long targetMs) {
    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (!loaded_.ready()) return;
        if (status_ != PlayStatus::Playing && status_ != PlayStatus::Paused) return;
        long maxMs = loaded_.totalDurationMs > 0 ? loaded_.totalDurationMs : 180000L;
        seekTargetMs_ = std::clamp(targetMs, 0L, std::max(0L, maxMs - 50L));
        seekRequested_ = true;
    }
    cv_.notify_all();
}

void PlayerEngine::seekRelativeMs(long deltaMs) {
    long curMs = 0;
    {
        std::lock_guard<std::mutex> vlk(visMtx_);
        curMs = vis_.elapsedMs;
    }
    seekToMs(curMs + deltaMs);
}

void PlayerEngine::setVolume(int vol0to100) {
    vol0to100 = std::clamp(vol0to100, 0, 100);
    masterVol_.store(vol0to100);
    if (vol0to100 > 0 && muted_.load()) {
        muted_.store(false);
    }
    std::lock_guard<std::mutex> vlk(visMtx_);
    vis_.masterVolume = vol0to100;
    vis_.muted = muted_.load();
}

void PlayerEngine::toggleMute() {
    bool next = !muted_.load();
    muted_.store(next);
    std::lock_guard<std::mutex> vlk(visMtx_);
    vis_.muted = next;
}

void PlayerEngine::cycleLoopMode() {
    auto cur = loopMode_.load();
    LoopMode next = LoopMode::Off;
    if (cur == LoopMode::Off) next = LoopMode::Directory;
    else if (cur == LoopMode::Directory) next = LoopMode::Single;
    else next = LoopMode::Off;
    loopMode_.store(next);
}

std::wstring PlayerEngine::getLoopModeLabel() const {
    switch (loopMode_.load()) {
        case LoopMode::Off:       return L"LOOP:OFF";
        case LoopMode::Directory: return L"LOOP:DIR";
        case LoopMode::Single:    return L"LOOP:1";
        default:                  return L"LOOP:OFF";
    }
}

bool PlayerEngine::toggleOpna() {
    std::lock_guard<std::mutex> lk(stateMtx_);
    std::lock_guard<std::mutex> vlk(visMtx_);
    preferOpna_ = !preferOpna_;
    vis_.opna = preferOpna_;
    // Hand off at the same playhead through the normal audio-thread
    // seek path. Native MDX playback stays on its original driver.
    if (loaded_.analysis && (status_ == PlayStatus::Playing || status_ == PlayStatus::Paused)) {
        if (!seekRequested_) seekTargetMs_ = vis_.elapsedMs;
        seekRequested_ = true;
        cv_.notify_all();
    }
    return preferOpna_;
}

void PlayerEngine::cyclePcmMode() {
    auto cur = pcmMode_.load();
    fm::PcmMode next = fm::PcmMode::Auto;
    if (cur == fm::PcmMode::Auto) next = fm::PcmMode::Drums;
    else if (cur == fm::PcmMode::Drums) next = fm::PcmMode::Off;
    else next = fm::PcmMode::Auto;
    pcmMode_.store(next);
}

std::wstring PlayerEngine::getPcmModeLabel() const {
    switch (pcmMode_.load()) {
        case fm::PcmMode::Auto:  return L"PCM:AUTO";
        case fm::PcmMode::Drums: return L"PCM:DRUM";
        case fm::PcmMode::Off:   return L"FM-ONLY";
        default:                 return L"PCM:MAN";
    }
}

VisualSnapshot PlayerEngine::getSnapshot() const {
    std::lock_guard<std::mutex> lk(visMtx_);
    return vis_;
}

std::vector<PlaylistEntry> PlayerEngine::getPlaylist() const {
    std::lock_guard<std::mutex> lk(playlistMtx_);
    return playlist_;
}

fs::path PlayerEngine::getCurrentFolder() const {
    std::lock_guard<std::mutex> lk(playlistMtx_);
    return !playlist_.empty() && playlist_.front().member ? currentFolder_.parent_path():currentFolder_;
}

void PlayerEngine::startAsyncLoad(PlaylistEntry item) {
    const auto& path=item.path;
    uint64_t req = requestId_.fetch_add(1) + 1;
    fm::PcmMode mode = pcmMode_.load();

    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        status_ = PlayStatus::Converting;
        playbackStopRequested_ = true;
    }
    {
        std::lock_guard<std::mutex> vlk(visMtx_);
        vis_.status = PlayStatus::Converting;
        vis_.nativeMdx = toLowerW(path.extension().wstring()) == L".mdx";
        vis_.title = fs::path(item.displayName).stem().wstring();
        vis_.subtitle = L"Preparing playback...";
        vis_.errorText.clear();
        vis_.filePath = path.wstring();
        vis_.elapsedMs = 0;
        vis_.totalDurationMs = 0;
        vis_.loopCount = 0;
        vis_.meter.fill(0.0f);
        vis_.spectrum.fill(0.0f);
        for (auto& t : vis_.track) {
            t.key_on = 0;
            t.note = -1;
        }
    }
    cv_.notify_all();
    if (notifyHwnd_) PostMessageW(notifyHwnd_, WM_APP_STATE_CHANGED, 0, 0);

    workers_.erase(std::remove_if(workers_.begin(),workers_.end(),[](auto& job) {
        return job.wait_for(std::chrono::seconds(0))==std::future_status::ready;
    }),workers_.end());
    workers_.push_back(std::async(std::launch::async,&PlayerEngine::convertWorker,this,req,std::move(item),mode));
}

std::shared_ptr<const Opna> PlayerEngine::currentOpna(fs::path& path,std::wstring* member) const {
    std::lock_guard<std::mutex> lk(stateMtx_);
    if (!preferOpna_ || !loaded_.opna || status_==PlayStatus::Converting ||
        status_==PlayStatus::Error) return {};
    path=loaded_.path;
    if (member) *member=loaded_.memberName;
    return loaded_.opna;
}

// Called by the conversion worker initially, then only for a missing
// mode on the audio thread. The shared SPC analysis stays immutable.
void PlayerEngine::LoadedSong::generate(bool wantOpna) {
    auto song=analysis->song;
    if (wantOpna) {
        opna=std::make_shared<Opna>(std::move(song),analysis->raw,analysis->rhythm);
    } else {
        fm::encodePdx(song,analysis->raw);
        parts.push_back(fm::encodeDirect(song));
        pdx=std::move(song.pdx);
    }
}

void PlayerEngine::convertWorker(uint64_t reqId, PlaylistEntry item, fm::PcmMode mode) {
    const auto path=item.path;
    LoadedSong result;
    result.path = path;
    std::wstring ext = toLowerW(path.extension().wstring());

    try {
        if (ext==L".rsn" && !item.member) {
            std::vector<PlaylistEntry> list;
            for (auto& member:fm::readRsn(path)) {
                if (requestId_.load()!=reqId || quit_.load()) return;
                PlaylistEntry track;
                track.path=path;
                track.displayName=member.name;
                track.member=std::move(member.data);
                auto meta=readQuickMeta(track.displayName,track.member.get());
                track.title=std::move(meta.title);
                track.durationSec=meta.durationSec;
                track.metaLoaded=true;
                list.push_back(std::move(track));
            }
            {
                std::lock_guard<std::mutex> lk(playlistMtx_);
                if (requestId_.load()!=reqId || quit_.load()) return;
                metaGen_.fetch_add(1);
                currentFolder_=path;
                playlist_=std::move(list);
                currentIndex_=0;
                item=playlist_.front();
            }
            if (notifyHwnd_) PostMessageW(notifyHwnd_,WM_APP_STATE_CHANGED,0,0);
        }
        if (ext == L".spc" || item.member) {
            result.isSpc = true;
            if (item.member) result.memberName=item.displayName;
            fm::Bytes file;
            if (!item.member) file=readAllBytes(path, 16 * 1024 * 1024);
            const auto& source=item.member ? *item.member:file;
            if (source.size() < 0x10180) {
                throw std::runtime_error("Invalid SPC file (too small)");
            }
            if (requestId_.load() != reqId || quit_.load()) return;

            fm::Options opt;
            opt.pcm = mode;
            opt.defaultDuration = 180000; // Default 3 minutes when SPC has no length tag

            auto song = fm::trace(source, opt);
            if (requestId_.load() != reqId || quit_.load()) return;

            if (song.title.empty() || song.title == "FMSPC") {
                result.title = fs::path(item.displayName).stem().wstring();
            } else {
                result.title = decodeTitleToWide(song.title);
            }

            fm::fit(song);
            if (requestId_.load() != reqId || quit_.load()) return;

            result.analysis=std::make_shared<Analysis>();
            auto& analysis=*result.analysis;
            fm::capturePcm(song,source,opt,analysis.raw);
            if (requestId_.load() != reqId || quit_.load()) return;
            analysis.rhythm=mode!=fm::PcmMode::Off;
            result.partStartMs.push_back(0);
            result.totalDurationMs = song.duration;

            std::wostringstream sub;
            sub << L"SPC->MDX | " << song.waves.size() << L" voices | "
                << song.noteCount << L" notes | "
                << (analysis.raw.empty() ? L"FM-8ch" : L"FM+PCM8");
            result.subtitle = sub.str();
            analysis.song=std::move(song);
            bool opna;
            {
                std::lock_guard<std::mutex> lk(stateMtx_);
                opna=preferOpna_;
            }
            result.generate(opna);
        } else {
            result.isSpc = false;
            auto mdxBytes = readAllBytes(path, 16 * 1024 * 1024);
            if (requestId_.load() != reqId || quit_.load()) return;

            std::string pdxName = extractPdxNameFromMdx(mdxBytes);
            result.pdx = tryLoadSiblingPdx(path, pdxName);
            result.parts.push_back(std::move(mdxBytes));
            result.partStartMs.push_back(0);
            result.title = path.stem().wstring();
            result.subtitle = result.pdx.empty() ? L"MDX Direct | FM-8ch" : L"MDX Direct | FM+PCM";
        }
    } catch (const std::exception& ex) {
        if (requestId_.load() != reqId || quit_.load()) return;
        std::wstring err = decodeTitleToWide(ex.what());
        {
            std::lock_guard<std::mutex> lk(stateMtx_);
            status_ = PlayStatus::Error;
        }
        {
            std::lock_guard<std::mutex> vlk(visMtx_);
            vis_.status = PlayStatus::Error;
            vis_.errorText = err;
            vis_.subtitle = L"Error: " + err;
        }
        if (notifyHwnd_) PostMessageW(notifyHwnd_, WM_APP_STATE_CHANGED, 0, 0);
        return;
    }

    if (requestId_.load() != reqId || quit_.load()) return;

    {
        std::lock_guard<std::mutex> lk(stateMtx_);
        if (requestId_.load() != reqId || quit_.load()) return;
        loaded_ = std::move(result);
        currentPart_ = 0;
        partBaseElapsedMs_ = 0;
        playbackResetRequested_ = true;
        playbackStopRequested_ = false;
        status_ = PlayStatus::Playing;
    }
    cv_.notify_all();
    if (notifyHwnd_) PostMessageW(notifyHwnd_, WM_APP_STATE_CHANGED, 0, 0);
}

void PlayerEngine::closeCurrentMdx() {
    useOpna_ = false;
    if (mdx_) {
        mdx_mem_close(mdx_);
        mdx_ = nullptr;
    }
}

void PlayerEngine::openPartLocked(int partIdx) {
    closeCurrentMdx();
    useOpna_ = preferOpna_ && loaded_.opna;
    std::wstring mdxTitle;
    if (useOpna_) {
        loaded_.opna->seek(0);
    } else {
        if (partIdx < 0 || partIdx >= static_cast<int>(loaded_.parts.size())) return;
        const auto& bytes=loaded_.parts[partIdx];
        mdx_=mdx_mem_open(bytes.data(),int(bytes.size()),
                          loaded_.pdx.empty() ? nullptr:loaded_.pdx.data(),
                          int(loaded_.pdx.size()),kSampleRate,loaded_.isSpc ? 1:2);
        if (!mdx_) return;
        char rawTitle[1024]{};
        mdx_mem_get_title(mdx_,rawTitle,sizeof(rawTitle));
        mdxTitle=decodeTitleToWide(rawTitle);
    }
    {
        long durMs = loaded_.totalDurationMs;
        if (!loaded_.isSpc) {
            int sec = mdx_mem_get_length_sec(mdx_);
            if (sec > 0) {
                durMs = sec * 1000L;
                loaded_.totalDurationMs = durMs;
            }
        }

        std::wstring resolvedTitle = (!loaded_.isSpc && !mdxTitle.empty()) ? mdxTitle : loaded_.title;
        {
            std::lock_guard<std::mutex> vlk(visMtx_);
            vis_.title = resolvedTitle;
            vis_.subtitle = useOpna_ ? L"YM2608 | FM 6 + SSG 3 + ADPCM 1 + Rhythm 6" : loaded_.subtitle;
            vis_.meter.fill(0);
            vis_.meterPeak.fill(0);
            vis_.filePath = loaded_.path.wstring();
            vis_.totalDurationMs = durMs;
            vis_.partIndex = partIdx;
            vis_.partCount = useOpna_ ? 1 : static_cast<int>(loaded_.parts.size());
            vis_.status = status_;
        }
        {
            std::lock_guard<std::mutex> plk(playlistMtx_);
            int idx = currentIndex_.load();
            if (idx >= 0 && idx < static_cast<int>(playlist_.size()) &&
                playlist_[idx].path == loaded_.path) {
                if (!resolvedTitle.empty()) playlist_[idx].title = resolvedTitle;
                if (durMs > 0) playlist_[idx].durationSec = static_cast<int>((durMs + 500) / 1000);
                playlist_[idx].metaLoaded = true;
            }
        }
    }
}

void PlayerEngine::updateSpectrumAndWaveLocked(const short* pcm, int frames) {
    // Push mono mix into 1024-sample ring buffer and capture oscilloscope
    float pkL = 0.0f, pkR = 0.0f;
    for (int i = 0; i < frames; ++i) {
        float l = pcm[i * 2] / 32768.0f;
        float r = pcm[i * 2 + 1] / 32768.0f;
        pkL = std::max(pkL, std::fabs(l));
        pkR = std::max(pkR, std::fabs(r));
        fftRing_[fftWritePos_] = 0.5f * (l + r);
        fftWritePos_ = (fftWritePos_ + 1) & 1023;
    }

    // 512-point FFT on most recent 512 samples with Hann window
    constexpr int kFftN = 512;
    std::vector<std::complex<double>> fftBuf(kFftN);
    int startIdx = (fftWritePos_ - kFftN + 1024) & 1023;
    for (int i = 0; i < kFftN; ++i) {
        double win = 0.5 * (1.0 - std::cos(2.0 * kPi * i / (kFftN - 1)));
        fftBuf[i] = std::complex<double>(fftRing_[(startIdx + i) & 1023] * win, 0.0);
    }
    fftRadix2(fftBuf);

    // Map 256 bins into 32 log-spaced bands (approx 60 Hz .. 16 kHz)
    std::array<float, 32> newSpec{};
    constexpr double minFreq = 65.0;
    constexpr double maxFreq = 16500.0;
    for (int b = 0; b < 32; ++b) {
        double f0 = minFreq * std::pow(maxFreq / minFreq, static_cast<double>(b) / 32.0);
        double f1 = minFreq * std::pow(maxFreq / minFreq, static_cast<double>(b + 1) / 32.0);
        int bin0 = std::clamp(static_cast<int>(f0 * kFftN / kSampleRate), 1, kFftN / 2 - 1);
        int bin1 = std::clamp(static_cast<int>(f1 * kFftN / kSampleRate), bin0, kFftN / 2 - 1);
        double mag = 0.0;
        for (int k = bin0; k <= bin1; ++k) {
            mag = std::max(mag, std::abs(fftBuf[k]));
        }
        // Normalize & convert to dB-like visual scale
        double norm = mag / (kFftN * 0.22);
        double db = (norm > 1e-6) ? (20.0 * std::log10(norm)) : -72.0;
        float val = static_cast<float>((db + 54.0) / 54.0);
        newSpec[b] = std::clamp(val, 0.0f, 1.0f);
    }

    MdxPlayerState st{};
    if (useOpna_) st = loaded_.opna->state();
    else if (mdx_) mdx_mem_get_state(mdx_, &st);

    std::lock_guard<std::mutex> vlk(visMtx_);
    vis_.tempo = st.tempo;
    vis_.totalClock = st.total_count;
    vis_.elapsedMs = partBaseElapsedMs_ + st.elapsed_ms;
    vis_.loopCount = st.loop_count;
    vis_.tracks = st.tracks;
    vis_.isPcm8 = st.is_pcm8;
    vis_.hasPdx = st.has_pdx;
    vis_.peakL = vis_.peakL * 0.7f + pkL * 0.3f;
    vis_.peakR = vis_.peakR * 0.7f + pkR * 0.3f;
    vis_.frameSeq++;

    for (int i = 0; i < 16; ++i) {
        vis_.track[i] = st.track[i];
        float target = 0.0f;
        if (st.track[i].key_on) {
            target = std::clamp(st.track[i].volume / 127.0f, 0.05f, 1.0f);
        }
        if (target > vis_.meter[i]) {
            vis_.meter[i] = target;
        } else {
            vis_.meter[i] = std::max(target, vis_.meter[i] * 0.84f);
        }
        if (vis_.meter[i] >= vis_.meterPeak[i]) {
            vis_.meterPeak[i] = vis_.meter[i];
        } else {
            vis_.meterPeak[i] = std::max(0.0f, vis_.meterPeak[i] - 0.018f);
        }
    }

    for (int b = 0; b < 32; ++b) {
        if (newSpec[b] > vis_.spectrum[b]) {
            vis_.spectrum[b] = vis_.spectrum[b] * 0.3f + newSpec[b] * 0.7f;
        } else {
            vis_.spectrum[b] = std::max(newSpec[b], vis_.spectrum[b] * 0.80f);
        }
        if (vis_.spectrum[b] >= vis_.specPeak[b]) {
            vis_.specPeak[b] = vis_.spectrum[b];
        } else {
            vis_.specPeak[b] = std::max(0.0f, vis_.specPeak[b] - 0.015f);
        }
    }

    int step = std::max(1, frames / 256);
    for (int i = 0; i < 256; ++i) {
        int idx = std::min(frames - 1, i * step);
        vis_.waveL[i] = pcm[idx * 2] / 32768.0f;
        vis_.waveR[i] = pcm[idx * 2 + 1] / 32768.0f;
    }
}

void PlayerEngine::audioLoop() {
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = kSampleRate;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = wfx.nChannels * (wfx.wBitsPerSample / 8);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

    HANDLE waveEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HWAVEOUT hwo = nullptr;
    if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, reinterpret_cast<DWORD_PTR>(waveEvent),
                    0, CALLBACK_EVENT) != MMSYSERR_NOERROR) {
        CloseHandle(waveEvent);
        return;
    }

    std::array<WAVEHDR, kNumBuffers> hdrs{};
    std::array<std::vector<short>, kNumBuffers> bufs;
    for (int i = 0; i < kNumBuffers; ++i) {
        bufs[i].resize(kBufferFrames * 2, 0);
        hdrs[i].lpData = reinterpret_cast<LPSTR>(bufs[i].data());
        hdrs[i].dwBufferLength = static_cast<DWORD>(bufs[i].size() * sizeof(short));
        waveOutPrepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
        hdrs[i].dwFlags |= WHDR_DONE;
    }

    int nextBuf = 0;
    bool fadeIn = false;
    while (!quit_.load()) {
        bool shouldPlay = false;
        bool needResetWave = false;

        {
            std::unique_lock<std::mutex> lk(stateMtx_);
            if (playbackStopRequested_) {
                playbackStopRequested_ = false;
                seekRequested_ = false;
                closeCurrentMdx();
                needResetWave = true;
            }
            if ((playbackResetRequested_ || seekRequested_) && loaded_.analysis &&
                (preferOpna_ ? !loaded_.opna : loaded_.parts.empty())) {
                // Don't block UI operations while auditioning patches. A new
                // song or another mode click can arrive while unlocked.
                LoadedSong generated;
                generated.analysis=loaded_.analysis;
                bool opna=preferOpna_;
                lk.unlock();
                try {
                    generated.generate(opna);
                } catch (const std::exception& ex) {
                    lk.lock();
                    if (loaded_.analysis!=generated.analysis || preferOpna_!=opna ||
                        playbackStopRequested_) continue;
                    playbackResetRequested_=seekRequested_=false;
                    status_=PlayStatus::Error;
                    std::lock_guard<std::mutex> vlk(visMtx_);
                    vis_.status=status_;
                    vis_.errorText=decodeTitleToWide(ex.what());
                    continue;
                }
                lk.lock();
                if (loaded_.analysis!=generated.analysis) continue;
                if (opna) loaded_.opna=std::move(generated.opna);
                else {
                    loaded_.parts=std::move(generated.parts);
                    loaded_.pdx=std::move(generated.pdx);
                }
                if (preferOpna_!=opna || playbackStopRequested_) continue;
            }
            if (playbackResetRequested_) {
                playbackResetRequested_ = false;
                seekRequested_ = false;
                openPartLocked(currentPart_);
                needResetWave = true;
            }
            if (seekRequested_) {
                seekRequested_ = false;
                fadeIn = true;
                long targetMs = seekTargetMs_;
                int targetPart = 0;
                for (int i = 0; i < static_cast<int>(loaded_.partStartMs.size()); ++i) {
                    if (loaded_.partStartMs[i] <= targetMs) targetPart = i;
                }
                currentPart_ = targetPart;
                partBaseElapsedMs_ = (targetPart < static_cast<int>(loaded_.partStartMs.size()))
                                         ? loaded_.partStartMs[targetPart]
                                         : 0;
                openPartLocked(currentPart_);
                if (useOpna_ || mdx_) {
                    long localMs = std::max(0L, targetMs - partBaseElapsedMs_);
                    MdxPlayerState st{};
                    if (useOpna_) {
                        loaded_.opna->seek(localMs);
                        st = loaded_.opna->state();
                    } else {
                        mdx_mem_skip_ms(mdx_, localMs);
                        mdx_mem_get_state(mdx_, &st);
                    }
                    std::lock_guard<std::mutex> vlk(visMtx_);
                    std::copy_n(st.track, 16, vis_.track.begin());
                    vis_.elapsedMs = partBaseElapsedMs_ + st.elapsed_ms;
                    vis_.tempo = st.tempo;
                    vis_.totalClock = st.total_count;
                    vis_.loopCount = st.loop_count;
                    vis_.partIndex = currentPart_;
                    for (int i = 0; i < 16; ++i) vis_.track[i] = st.track[i];
                }
                needResetWave = true;
            }
            if (status_ != PlayStatus::Playing || (!useOpna_ && !mdx_)) {
                if (needResetWave) {
                    lk.unlock();
                    waveOutReset(hwo);
                    for (int i = 0; i < kNumBuffers; ++i) hdrs[i].dwFlags |= WHDR_DONE;
                    lk.lock();
                }
                cv_.wait_for(lk, std::chrono::milliseconds(50), [&] {
                    return quit_.load() || playbackResetRequested_ ||
                           playbackStopRequested_ || seekRequested_ ||
                           (status_ == PlayStatus::Playing && (useOpna_ || mdx_));
                });
                continue;
            }
            shouldPlay = true;
        }

        if (needResetWave) {
            waveOutReset(hwo);
            for (int i = 0; i < kNumBuffers; ++i) hdrs[i].dwFlags |= WHDR_DONE;
        }

        if (!shouldPlay) continue;

        // Wait until nextBuf is free
        while (!quit_.load() && !(hdrs[nextBuf].dwFlags & WHDR_DONE)) {
            WaitForSingleObject(waveEvent, 20);
            if (playbackStopRequested_ || playbackResetRequested_ || seekRequested_ || status_ != PlayStatus::Playing) {
                break;
            }
        }
        if (quit_.load()) break;

        bool songEnded = false;
        {
            std::lock_guard<std::mutex> lk(stateMtx_);
            if (playbackStopRequested_ || playbackResetRequested_ || seekRequested_ ||
                status_ != PlayStatus::Playing || (!useOpna_ && !mdx_)) {
                continue;
            }
            auto& pcm = bufs[nextBuf];
            int more = useOpna_ ? loaded_.opna->render(pcm.data(), kBufferFrames)
                                : mdx_mem_calc_sample(mdx_, pcm.data(), kBufferFrames);

            if (fadeIn) {
                for (int j=0;j<384;++j) {
                    pcm[j*2]=short(pcm[j*2]*j/384);
                    pcm[j*2+1]=short(pcm[j*2+1]*j/384);
                }
                fadeIn=false;
            }
            // Apply master volume & mute
            int vol = muted_.load() ? 0 : masterVol_.load();
            if (vol == 0) {
                std::fill(pcm.begin(), pcm.end(), 0);
            } else if (vol < 100) {
                int scale = (vol * 32768) / 100;
                for (auto& s : pcm) {
                    s = static_cast<short>((static_cast<int>(s) * scale) >> 15);
                }
            }

            updateSpectrumAndWaveLocked(pcm.data(), kBufferFrames);

            if (!more) {
                // Advance to next part if multi-part SPC
                if (currentPart_ + 1 < static_cast<int>(loaded_.parts.size())) {
                    MdxPlayerState st{};
                    mdx_mem_get_state(mdx_, &st);
                    partBaseElapsedMs_ += st.elapsed_ms;
                    currentPart_++;
                    openPartLocked(currentPart_);
                } else if (loopMode_.load() == LoopMode::Single) {
                    currentPart_ = 0;
                    partBaseElapsedMs_ = 0;
                    openPartLocked(0);
                } else {
                    closeCurrentMdx();
                    status_ = PlayStatus::Stopped;
                    songEnded = true;
                }
            }
        }

        hdrs[nextBuf].dwFlags &= ~WHDR_DONE;
        waveOutWrite(hwo, &hdrs[nextBuf], sizeof(WAVEHDR));
        nextBuf = (nextBuf + 1) % kNumBuffers;

        if (songEnded) {
            {
                std::lock_guard<std::mutex> vlk(visMtx_);
                vis_.status = PlayStatus::Stopped;
            }
            if (notifyHwnd_) {
                PostMessageW(notifyHwnd_, WM_APP_TRACK_FINISHED, 0, 0);
            }
        }
    }

    waveOutReset(hwo);
    for (int i = 0; i < kNumBuffers; ++i) {
        waveOutUnprepareHeader(hwo, &hdrs[i], sizeof(WAVEHDR));
    }
    waveOutClose(hwo);
    CloseHandle(waveEvent);
}

} // namespace player
