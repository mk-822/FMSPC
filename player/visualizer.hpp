#pragma once

#include "engine.hpp"

#include <string>
#include <vector>

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

namespace player {

enum class VisMode {
    Bar,
    Wave,
    Line,
    Dual
};

enum class HitAction {
    None,
    Play,
    Pause,
    Stop,
    Prev,
    Next,
    ToggleAuto,
    ToggleLoop,
    CyclePcm,
    VisBar,
    VisWave,
    VisLine,
    VisDual,
    VolumeSet,
    VolumeDown,
    VolumeUp,
    ToggleMute,
    SeekFraction,
    PlaylistSelect,
    PlaylistPlay
};

struct HitResult {
    HitAction action = HitAction::None;
    int value = 0; // volume 0..100 or playlist index
};

class MdxVisualizer {
public:
    MdxVisualizer();
    ~MdxVisualizer();

    void render(HDC hdc, const RECT& rc,
                const VisualSnapshot& snap,
                const std::vector<PlaylistEntry>& playlist,
                int currentPlaylistIdx,
                bool autoAdvance,
                LoopMode loopMode,
                const std::wstring& loopModeLabel,
                const std::wstring& pcmModeLabel);

    void setVisMode(VisMode mode) { visMode_ = mode; }
    VisMode getVisMode() const { return visMode_; }

    HitResult hitTestClick(int x, int y, bool isDoubleClick);
    HitResult hitTestDrag(int x, int y);
    HitResult hitTestSeekDrag(int x, int y);
    int hitTestPlaylistIndex(int x, int y) const;
    bool isPointOverVolume(int x, int y) const;
    void onMouseWheel(int delta, int playlistCount);
    void ensurePlaylistVisible(int index, int playlistCount);

private:
    struct ButtonBox {
        RECT rc{};
        HitAction action = HitAction::None;
    };

    void ensureFonts();
    void drawSevenSegChar(HDC hdc, int x, int y, int w, int h, char ch, COLORREF colOn, COLORREF colOff);
    void drawSevenSegText(HDC hdc, int x, int y, int cw, int ch, int gap, const std::string& text, COLORREF colOn, COLORREF colOff);
    void drawKeyboard(HDC hdc, const RECT& rc, int activeNote, bool keyOn, int trackIdx);
    void drawSegmentedBar(HDC hdc, const RECT& rc, float level, float peak, bool vertical);

    HFONT fontSmall_ = nullptr;
    HFONT fontMed_ = nullptr;
    HFONT fontTitle_ = nullptr;
    HFONT fontLogo_ = nullptr;
    HFONT fontList_ = nullptr;

    VisMode visMode_ = VisMode::Bar;
    int playlistScroll_ = 0;
    int playlistVisibleRows_ = 8;
    int selectedPlaylistIdx_ = -1;
    bool orangeTarget_ = false;
    double orange_ = 0, orangeStart_ = 0;
    ULONGLONG transition_ = 0;
    int marqueeTick_ = 0;

    // Interactive hit-test regions computed during render
    RECT volAreaRc_{};
    RECT volBarRc_{};
    RECT progBarRc_{};
    RECT playlistRc_{};
    int playlistRowH_ = 18;
    std::vector<ButtonBox> buttons_;
};

} // namespace player
