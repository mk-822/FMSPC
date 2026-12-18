#include "visualizer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <sstream>

namespace player {

namespace {

constexpr COLORREF kBgBlack      = RGB(0, 0, 0);
constexpr COLORREF kPanelDark    = RGB(6, 6, 18);
constexpr COLORREF kBorderBlue   = RGB(82, 82, 168);
constexpr COLORREF kBorderBright = RGB(130, 130, 224);
constexpr COLORREF kTextWhite    = RGB(235, 238, 255);
constexpr COLORREF kTextLavender = RGB(165, 168, 240);
constexpr COLORREF kTextDim      = RGB(95, 98, 150);
constexpr COLORREF kTextCyan     = RGB(110, 230, 255);
constexpr COLORREF kKeyWhite     = RGB(205, 208, 232);
constexpr COLORREF kKeyWhiteEdge = RGB(85, 88, 120);
constexpr COLORREF kKeyBlack     = RGB(18, 18, 36);
constexpr COLORREF kKeyActive    = RGB(52, 255, 72);
constexpr COLORREF kKeyActiveBlk = RGB(120, 255, 140);
constexpr COLORREF kSegOn        = RGB(200, 220, 255);
constexpr COLORREF kSegOff       = RGB(20, 24, 48);
constexpr COLORREF kHighlightBg  = RGB(104, 104, 178);
constexpr COLORREF kBtnBg        = RGB(18, 20, 52);
constexpr COLORREF kBtnActiveBg  = RGB(92, 92, 176);

// All GDI drawing happens on the UI thread. Preserve warning reds and
// use copper shadows, tangerine meters and cream highlights for OPNA.
thread_local double warmth = 0;
COLORREF tint(COLORREF c) {
    if (!warmth) return c;
    int r=GetRValue(c),g=GetGValue(c),b=GetBValue(c);
    COLORREF warm = c;
    if (c==kBgBlack) warm=RGB(14,6,2);
    else if (c==kTextCyan) warm=RGB(255,173,64);
    else if (c==kKeyActive || c==kKeyActiveBlk) warm=RGB(255,210,45);
    else if (c==kBorderBlue) warm=RGB(185,77,18);
    else if (c==kBtnActiveBg) warm=RGB(197,83,17);
    else if (b>=r && b>=g)
        warm=RGB(b, (g*2+r)/3, std::max(0,r*2-b));
    auto blend=[](int a,int z){return int(a+(z-a)*warmth+.5);};
    return RGB(blend(r,GetRValue(warm)),blend(g,GetGValue(warm)),blend(b,GetBValue(warm)));
}

void fillRectSolid(HDC hdc, const RECT& r, COLORREF col) {
    HBRUSH br = CreateSolidBrush(tint(col));
    FillRect(hdc, &r, br);
    DeleteObject(br);
}

void frameRectSolid(HDC hdc, const RECT& r, COLORREF col) {
    HBRUSH br = CreateSolidBrush(tint(col));
    FrameRect(hdc, &r, br);
    DeleteObject(br);
}

void drawLine(HDC hdc, int x1, int y1, int x2, int y2, COLORREF col, int width = 1) {
    HPEN pen = CreatePen(PS_SOLID, width, tint(col));
    HPEN old = (HPEN)SelectObject(hdc, pen);
    MoveToEx(hdc, x1, y1, nullptr);
    LineTo(hdc, x2, y2);
    SelectObject(hdc, old);
    DeleteObject(pen);
}

bool isBlackKeyInOctave(int semi) {
    return semi == 1 || semi == 3 || semi == 6 || semi == 8 || semi == 10;
}

int whiteIndexInOctave(int semi) {
    static constexpr int map[12] = {0, 0, 1, 1, 2, 3, 3, 4, 4, 5, 5, 6};
    return map[semi];
}

const wchar_t* panText(int pan) {
    switch (pan & 3) {
        case 1: return L"L";
        case 2: return L"R";
        case 3: return L"C";
        default: return L"-";
    }
}

} // namespace

MdxVisualizer::MdxVisualizer() = default;

MdxVisualizer::~MdxVisualizer() {
    if (fontSmall_) DeleteObject(fontSmall_);
    if (fontMed_) DeleteObject(fontMed_);
    if (fontTitle_) DeleteObject(fontTitle_);
    if (fontLogo_) DeleteObject(fontLogo_);
    if (fontList_) DeleteObject(fontList_);
}

void MdxVisualizer::ensureFonts() {
    if (fontSmall_) return;
    fontSmall_ = CreateFontW(-11, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             NONANTIALIASED_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    fontMed_   = CreateFontW(-12, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"Consolas");
    fontTitle_ = CreateFontW(-18, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE,
                             SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"MS Gothic");
    fontLogo_  = CreateFontW(-19, 0, 0, 0, FW_HEAVY, TRUE, FALSE, FALSE,
                             ANSI_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_ROMAN, L"Georgia");
    fontList_  = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                             SHIFTJIS_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, FIXED_PITCH | FF_MODERN, L"MS Gothic");
}

void MdxVisualizer::drawSevenSegChar(HDC hdc, int x, int y, int w, int h, char ch, COLORREF colOn, COLORREF colOff) {
    if (ch == ':') {
        int r = std::max(1, w / 5);
        RECT d1{x + w / 2 - r, y + h / 3 - r, x + w / 2 + r, y + h / 3 + r};
        RECT d2{x + w / 2 - r, y + (h * 2) / 3 - r, x + w / 2 + r, y + (h * 2) / 3 + r};
        fillRectSolid(hdc, d1, colOn);
        fillRectSolid(hdc, d2, colOn);
        return;
    }
    // Bitmask: 0=top, 1=top-right, 2=bot-right, 3=bottom, 4=bot-left, 5=top-left, 6=mid
    static constexpr uint8_t digits[10] = {
        0x3F, 0x06, 0x5B, 0x4F, 0x66,
        0x6D, 0x7D, 0x07, 0x7F, 0x6F
    };
    uint8_t mask = 0;
    if (ch >= '0' && ch <= '9') mask = digits[ch - '0'];
    else if (ch == '-') mask = 0x40;

    int t = std::max(1, h / 8);
    int midY = y + h / 2;
    RECT segs[7] = {
        {x + t,     y,          x + w - t, y + t},          // top
        {x + w - t, y + t,      x + w,     midY - t / 2},   // top-right
        {x + w - t, midY + t/2, x + w,     y + h - t},      // bot-right
        {x + t,     y + h - t,  x + w - t, y + h},          // bottom
        {x,         midY + t/2, x + t,     y + h - t},      // bot-left
        {x,         y + t,      x + t,     midY - t / 2},   // top-left
        {x + t,     midY - t/2, x + w - t, midY + t / 2 + 1}// mid
    };
    for (int i = 0; i < 7; ++i) {
        fillRectSolid(hdc, segs[i], (mask & (1 << i)) ? colOn : colOff);
    }
}

void MdxVisualizer::drawSevenSegText(HDC hdc, int x, int y, int cw, int ch, int gap,
                                     const std::string& text, COLORREF colOn, COLORREF colOff) {
    int cx = x;
    for (char c : text) {
        int w = (c == ':') ? std::max(3, cw / 2) : cw;
        drawSevenSegChar(hdc, cx, y, w, ch, c, colOn, colOff);
        cx += w + gap;
    }
}

void MdxVisualizer::drawKeyboard(HDC hdc, const RECT& rc, int activeNote, bool keyOn, int /*trackIdx*/) {
    constexpr int kOctaves = 8;
    constexpr int kWhiteKeys = kOctaves * 7; // 56 white keys
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 10 || h <= 6) return;

    fillRectSolid(hdc, rc, kKeyWhiteEdge);

    int activeOct = -1, activeSemi = -1;
    if (keyOn && activeNote >= 0 && activeNote < 96) {
        activeOct = activeNote / 12;
        activeSemi = activeNote % 12;
    }

    // Draw 56 white keys
    for (int i = 0; i < kWhiteKeys; ++i) {
        int x0 = rc.left + (i * w) / kWhiteKeys;
        int x1 = rc.left + ((i + 1) * w) / kWhiteKeys;
        if (x1 - x0 < 2) x1 = x0 + 2;
        int oct = i / 7;
        int wIdx = i % 7;
        bool isAct = (activeOct == oct && !isBlackKeyInOctave(activeSemi) &&
                      whiteIndexInOctave(activeSemi) == wIdx);
        RECT kr{x0, rc.top, std::max(x0 + 1, x1 - 1), rc.bottom};
        fillRectSolid(hdc, kr, isAct ? kKeyActive : kKeyWhite);
    }

    // Draw black keys on top
    int bh = (h * 60) / 100;
    for (int oct = 0; oct < kOctaves; ++oct) {
        static constexpr int blackSemis[5] = {1, 3, 6, 8, 10};
        static constexpr int afterWhite[5] = {0, 1, 3, 4, 5};
        for (int b = 0; b < 5; ++b) {
            int wi = oct * 7 + afterWhite[b];
            int cx = rc.left + ((wi + 1) * w) / kWhiteKeys;
            int bw = std::max(2, (w / kWhiteKeys) * 65 / 100);
            bool isAct = (activeOct == oct && activeSemi == blackSemis[b]);
            RECT br{cx - bw / 2, rc.top, cx - bw / 2 + bw, rc.top + bh};
            fillRectSolid(hdc, br, isAct ? kKeyActiveBlk : kKeyBlack);
        }
    }
}

void MdxVisualizer::drawSegmentedBar(HDC hdc, const RECT& rc, float level, float peak, bool vertical) {
    level = std::clamp(level, 0.0f, 1.0f);
    peak  = std::clamp(peak, 0.0f, 1.0f);

    if (vertical) {
        int h = rc.bottom - rc.top;
        int segH = 2;
        int gap = 1;
        int step = segH + gap;
        int totalSegs = std::max(1, h / step);
        int litSegs = static_cast<int>(std::round(level * totalSegs));
        int peakSeg = static_cast<int>(std::round(peak * totalSegs));

        for (int s = 0; s < totalSegs; ++s) {
            int y1 = rc.bottom - s * step;
            int y0 = std::max<int>(rc.top, y1 - segH);
            RECT sr{rc.left, y0, rc.right, y1};
            if (s < litSegs) {
                float frac = static_cast<float>(s) / static_cast<float>(totalSegs);
                int r = static_cast<int>(70 + frac * 110);
                int g = static_cast<int>(90 + frac * 140);
                int b = static_cast<int>(210 + frac * 45);
                fillRectSolid(hdc, sr, RGB(r, g, b));
            } else if (s == peakSeg && peakSeg > 0) {
                fillRectSolid(hdc, sr, RGB(190, 235, 255));
            } else {
                fillRectSolid(hdc, sr, RGB(14, 16, 36));
            }
        }
    } else {
        int w = rc.right - rc.left;
        int segW = 2;
        int gap = 1;
        int step = segW + gap;
        int totalSegs = std::max(1, w / step);
        int litSegs = static_cast<int>(std::round(level * totalSegs));
        for (int s = 0; s < totalSegs; ++s) {
            int x0 = rc.left + s * step;
            int x1 = std::min<int>(rc.right, x0 + segW);
            RECT sr{x0, rc.top, x1, rc.bottom};
            fillRectSolid(hdc, sr, (s < litSegs) ? RGB(115, 130, 240) : RGB(22, 24, 52));
        }
    }
}

void MdxVisualizer::render(HDC hdc, const RECT& rc,
                           const VisualSnapshot& snap,
                           const std::vector<PlaylistEntry>& playlist,
                           int currentPlaylistIdx,
                           bool autoAdvance,
                           LoopMode loopMode,
                           const std::wstring& loopModeLabel,
                           const std::wstring& pcmModeLabel) {
    ensureFonts();
    buttons_.clear();

    const int W = rc.right - rc.left;
    const int H = rc.bottom - rc.top;
    if (W < 300 || H < 240) return;

    ULONGLONG now=GetTickCount64();
    if (snap.opna!=orangeTarget_) {
        orangeTarget_=snap.opna;
        orangeStart_=orange_;
        transition_=now;
    }
    double t=std::min(1.,(now-transition_)/420.);
    double eased=t*t*(3-2*t);
    warmth=orange_=orangeStart_+((orangeTarget_ ? 1.:0.)-orangeStart_)*eased;
    bool opna=snap.opna && !snap.nativeMdx;
    // Double buffer
    HDC memDC = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, W, H);
    HBITMAP oldBmp = (HBITMAP)SelectObject(memDC, bmp);

    RECT full{0, 0, W, H};
    fillRectSolid(memDC, full, kBgBlack);
    SetBkMode(memDC, TRANSPARENT);

    // =========================================================================
    // 1. HEADER BAR (MDXWin style)
    // =========================================================================
    const int headerH = 26;
    RECT headerRc{0, 0, W, headerH};
    fillRectSolid(memDC, headerRc, RGB(10, 12, 32));
    drawLine(memDC, 0, headerH - 1, W, headerH - 1, kBorderBlue);

    SelectObject(memDC, fontLogo_);
    SetTextColor(memDC, tint(RGB(110, 115, 195)));
    TextOutW(memDC, 12, 3, L"FMSPC", 5);
    SetTextColor(memDC, tint(kTextWhite));
    TextOutW(memDC, 10, 2, L"FMSPC", 5);

    SelectObject(memDC, fontMed_);
    SetTextColor(memDC, tint(kTextLavender));
    const wchar_t* subtitle=opna ? L"YM2608  FM6 SSG3 ADPCM RHY6   Ctrl+S: S98"
        : L"MDXWin-style Player for X68000 / YM2151 + PCM8";
    TextOutW(memDC, 104, 6, subtitle, int(wcslen(subtitle)));

    std::wstring rightHdr = L"44100Hz  ";
    if (snap.status == PlayStatus::Playing) rightHdr += L"[PLAYING]";
    else if (snap.status == PlayStatus::Converting) rightHdr += L"[CONVERTING...]";
    else if (snap.status == PlayStatus::Paused) rightHdr += L"[PAUSED]";
    else if (snap.status == PlayStatus::Error) rightHdr += L"[ERROR]";
    else rightHdr += L"[STOP]";
    SetTextColor(memDC, tint(snap.status == PlayStatus::Playing ? kKeyActive : kTextCyan));
    RECT rhRc{W - 220, 6, W - 8, headerH - 2};
    DrawTextW(memDC, rightHdr.c_str(), -1, &rhRc, DT_RIGHT | DT_SINGLELINE);

    // =========================================================================
    // LAYOUT GEOMETRY
    // =========================================================================
    const int topY = headerH + 4;
    const int btnBarH = 30;
    const int nowPlayH = 44;
    const int mainH = std::max(270, std::min(370, (H - headerH - btnBarH - nowPlayH - 20) * 62 / 100));
    const int leftW = std::max(270, (W * 47) / 100);
    const int rightX = leftW + 8;
    const int rightW = W - rightX - 6;

    // =========================================================================
    // 2. LEFT TOP: OPM 8 TRACKS KEYBOARDS & PARAMS
    // =========================================================================
    const int trackAreaH = mainH - 22; // leave 22px at bottom for PCM8 activity strip
    const int keys=opna ? 9:8;
    const int trackRowH = trackAreaH / keys;

    for (int t = 0; t < keys; ++t) {
        int ty = topY + t * trackRowH;
        const auto& tr = snap.track[t];

        // Track info line (2 compact sub-rows or 1 dense row)
        int infoH = std::min(22, trackRowH / 2);
        SelectObject(memDC, fontSmall_);

        wchar_t line1[128];
        bool noise=opna && t>=6 && tr.key_on && tr.note<0;
        int keyShow = (tr.note >= 0) ? tr.note : (tr.last_note >= 0 ? tr.last_note : 0);
        wchar_t keyText[8];
        swprintf(keyText,8,L"%02d",keyShow);
        swprintf(line1, 128, L"%ls Tr%02d  K:%ls  D:%+3d  P:%ls  @:%03d  @v:%03d  %ls:%04X",
                 opna ? (t<6 ? L"FM " : L"SSG") : L"OPM", opna && t>=6 ? t-5:t+1, noise ? L"NS":keyText, tr.detune, panText(tr.pan),
                 tr.voice & 0xFF, tr.volume & 0x7F, opna ? L"Age":L"Ofs", tr.mml_ptr & 0xFFFF);

        SetTextColor(memDC, tint(tr.key_on ? kTextWhite : kTextLavender));
        TextOutW(memDC, 6, ty + 1, line1, (int)wcslen(line1));

        // Mini LED dot for active note
        RECT led{leftW - 14, ty + 3, leftW - 6, ty + 11};
        fillRectSolid(memDC, led, tr.key_on ? kKeyActive : RGB(24, 32, 48));

        // Keyboard
        RECT kbRc{6, ty + infoH, leftW - 4, ty + trackRowH - 2};
        drawKeyboard(memDC, kbRc, tr.note, tr.key_on != 0, t);
    }

    // PCM8 Activity Strip (Tr09..Tr16) below FM keyboards
    int pcmY = topY + trackAreaH + 2;
    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(kTextCyan));
    if (opna) {
        TextOutW(memDC,6,pcmY+3,L"ADPCM",5);
        int x=leftW/2;
        static const wchar_t* labels[]={L"BD",L"SD",L"CY",L"HH",L"TM",L"RM"};
        for (int i=0;i<6;++i) {
            int w=(leftW-x-4)/6;
            RECT r{x+w*i,pcmY+1,x+w*(i+1)-2,pcmY+18};
            bool on=snap.track[10+i].key_on && snap.meter[10+i]>.03f;
            fillRectSolid(memDC,r,on ? RGB(244,139,38):RGB(48,24,12));
            SetTextColor(memDC,on ? kBgBlack:tint(kTextDim));
            DrawTextW(memDC,labels[i],-1,&r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
        }
        RECT br{54,pcmY+3,x-5,pcmY+15};
        drawSegmentedBar(memDC,br,snap.meter[9],snap.meterPeak[9],false);
    } else {
        TextOutW(memDC, 6, pcmY + 3, L"PCM8:", 5);
        int padStartX = 44;
        int padW = std::max(24, (leftW - padStartX - 6) / 8);
        for (int p = 0; p < 8; ++p) {
            const auto& tr = snap.track[8 + p];
            RECT pr{padStartX + p * padW, pcmY + 1, padStartX + (p + 1) * padW - 3, pcmY + 18};
            bool on = (tr.key_on != 0) || (snap.meter[8 + p] > 0.08f);
            fillRectSolid(memDC, pr, on ? RGB(60, 150, 255) : RGB(16, 18, 42));
            frameRectSolid(memDC, pr, on ? kTextCyan : kBorderBlue);
            wchar_t lbl[16];
            swprintf(lbl, 16, L"P%d", p + 1);
            SetTextColor(memDC, tint(on ? kBgBlack : kTextDim));
            DrawTextW(memDC, lbl, -1, &pr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    // =========================================================================
    // 3. RIGHT TOP: MASTER VOLUME SLIDER + MUTE, DIGITAL PLAY TIME, LOOP COUNT, TIMER-B
    // =========================================================================
    const int meterTopH = 68;
    // Left half of right-top: Master Volume control & Output L/R
    int volW = std::max(148, std::min(190, rightW * 38 / 100));
    volAreaRc_ = {rightX, topY, rightX + volW, topY + 32};

    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(snap.muted ? RGB(255, 110, 110) : kTextWhite));
    wchar_t volTxt[64];
    if (snap.muted) {
        swprintf(volTxt, 64, L"MASTER VOL  MUTE");
    } else {
        swprintf(volTxt, 64, L"MASTER VOL  %3d%%", snap.masterVolume);
    }
    TextOutW(memDC, rightX, topY + 1, volTxt, (int)wcslen(volTxt));

    // MUTE toggle button on top-right of volume area
    RECT muteRc{rightX + volW - 38, topY - 1, rightX + volW, topY + 13};
    fillRectSolid(memDC, muteRc, snap.muted ? RGB(175, 42, 52) : kBtnBg);
    frameRectSolid(memDC, muteRc, snap.muted ? RGB(255, 130, 130) : kBorderBlue);
    SetTextColor(memDC, tint(snap.muted ? kTextWhite : kTextLavender));
    DrawTextW(memDC, L"MUTE", -1, &muteRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    buttons_.push_back({muteRc, HitAction::ToggleMute});

    // [-]  [===|---]  [+]
    RECT volDecRc{rightX, topY + 15, rightX + 16, topY + 31};
    RECT volIncRc{rightX + volW - 16, topY + 15, rightX + volW, topY + 31};
    fillRectSolid(memDC, volDecRc, kBtnBg);
    frameRectSolid(memDC, volDecRc, kBorderBright);
    SetTextColor(memDC, tint(kTextWhite));
    DrawTextW(memDC, L"-", -1, &volDecRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    buttons_.push_back({volDecRc, HitAction::VolumeDown});

    fillRectSolid(memDC, volIncRc, kBtnBg);
    frameRectSolid(memDC, volIncRc, kBorderBright);
    DrawTextW(memDC, L"+", -1, &volIncRc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    buttons_.push_back({volIncRc, HitAction::VolumeUp});

    volBarRc_ = {volDecRc.right + 3, topY + 15, volIncRc.left - 3, topY + 31};
    float dispVol = snap.muted ? 0.0f : (snap.masterVolume / 100.0f);
    drawSegmentedBar(memDC, volBarRc_, dispVol, 0.0f, false);
    frameRectSolid(memDC, volBarRc_, kBorderBright);

    // Draw interactive slider thumb on volume bar
    {
        int trackW = std::max(1, static_cast<int>(volBarRc_.right - volBarRc_.left - 8));
        int thumbX = volBarRc_.left + 1 + static_cast<int>(std::round(dispVol * trackW));
        RECT thumbRc{thumbX, volBarRc_.top + 1, thumbX + 6, volBarRc_.bottom - 1};
        fillRectSolid(memDC, thumbRc, snap.muted ? RGB(190, 90, 90) : kTextWhite);
        frameRectSolid(memDC, thumbRc, RGB(30, 40, 90));
    }

    // Master L/R output peak meters
    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC, rightX, topY + 34, L"Output L/R", 10);
    RECT lrL{rightX, topY + 47, rightX + volW, topY + 54};
    RECT lrR{rightX, topY + 57, rightX + volW, topY + 64};
    drawSegmentedBar(memDC, lrL, std::min(1.0f, snap.peakL * 1.4f), 0.0f, false);
    drawSegmentedBar(memDC, lrR, std::min(1.0f, snap.peakR * 1.4f), 0.0f, false);

    // Right half of right-top: 7-seg Play Time, Loop Count, TimerB/Clock
    int digX = rightX + volW + 12;
    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC, digX, topY, L"Play Time (MIN:SEC)", 19);

    long sec = snap.elapsedMs / 1000;
    long cs  = (snap.elapsedMs % 1000) / 10;
    char timeBuf[32];
    snprintf(timeBuf, sizeof(timeBuf), "%02ld:%02ld:%02ld", sec / 60, sec % 60, cs);
    drawSevenSegText(memDC, digX, topY + 14, 10, 18, 3, timeBuf, kSegOn, kSegOff);

    // Loop count
    int loopX = rightX + rightW - 76;
    if (loopX > digX + 110) {
        TextOutW(memDC, loopX, topY, L"LOOP", 4);
        char loopBuf[16];
        snprintf(loopBuf, sizeof(loopBuf), "%02d", snap.loopCount % 100);
        drawSevenSegText(memDC, loopX, topY + 14, 10, 18, 3, loopBuf, kTextCyan, kSegOff);
    }

    // TimerB & TotalClock row
    TextOutW(memDC, digX, topY + 36, L"TotalClock", 10);
    char clkBuf[32];
    snprintf(clkBuf, sizeof(clkBuf), "%07ld", snap.totalClock % 10000000L);
    drawSevenSegText(memDC, digX, topY + 49, 8, 14, 2, clkBuf, kSegOn, kSegOff);

    int tbX = digX + 96;
    if (tbX + 60 < rightX + rightW) {
        TextOutW(memDC, tbX, topY + 36, L"TimerB", 6);
        char tbBuf[16];
        snprintf(tbBuf, sizeof(tbBuf), "%03d", snap.tempo & 0xFF);
        drawSevenSegText(memDC, tbX, topY + 49, 8, 14, 2, tbBuf, kTextLavender, kSegOff);
    }

    // =========================================================================
    // 4. RIGHT MIDDLE: VIS MODE BUTTONS + SPECTRUM ANALYZER + VELOCITY GRAPHICS
    // =========================================================================
    const int visTopY = topY + meterTopH + 4;
    const int visAreaH = mainH - meterTopH - 4;
    const int modeColW = 54;
    const int specX = rightX + modeColW + 6;
    const int specW = std::max(120, rightW - modeColW - 6);

    // VisMode selector box (Wave / Bar / Line / Dual) like MDXWin
    RECT modeBox{rightX, visTopY, rightX + modeColW, visTopY + 94};
    fillRectSolid(memDC, modeBox, kPanelDark);
    frameRectSolid(memDC, modeBox, kBorderBlue);

    struct ModeBtn { const wchar_t* label; VisMode m; HitAction act; };
    ModeBtn mbtns[4] = {
        {L"Bar",  VisMode::Bar,  HitAction::VisBar},
        {L"Wave", VisMode::Wave, HitAction::VisWave},
        {L"Line", VisMode::Line, HitAction::VisLine},
        {L"Dual", VisMode::Dual, HitAction::VisDual}
    };
    SelectObject(memDC, fontSmall_);
    for (int i = 0; i < 4; ++i) {
        RECT br{rightX + 3, visTopY + 4 + i * 22, rightX + modeColW - 3, visTopY + 23 + i * 22};
        bool sel = (visMode_ == mbtns[i].m);
        fillRectSolid(memDC, br, sel ? kBtnActiveBg : kBtnBg);
        frameRectSolid(memDC, br, sel ? kTextWhite : kBorderBlue);
        SetTextColor(memDC, tint(sel ? kTextWhite : kTextLavender));
        DrawTextW(memDC, mbtns[i].label, -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        buttons_.push_back({br, mbtns[i].act});
    }

    // Spectrum / Oscilloscope box (upper half of visArea)
    int specH = std::max(64, (visAreaH - 58) * 48 / 100);
    int velH  = std::max(54, (visAreaH - 58) - specH - 16);

    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC,specX,visTopY,opna ? L"Driver YM2608 OPNA":L"Driver YM2151+PCM8",18);
    RECT saLblRc{specX + specW - 130, visTopY, specX + specW, visTopY + 13};
    DrawTextW(memDC, L"SPECTRUM ANALYZER", -1, &saLblRc, DT_RIGHT | DT_SINGLELINE);

    RECT specRc{specX, visTopY + 14, specX + specW, visTopY + 14 + specH};
    fillRectSolid(memDC, specRc, kPanelDark);
    frameRectSolid(memDC, specRc, kBorderBlue);

    // Draw grid inside spectrum
    for (int g = 1; g < 4; ++g) {
        int gy = specRc.top + (specH * g) / 4;
        drawLine(memDC, specRc.left + 1, gy, specRc.right - 1, gy, RGB(20, 22, 48));
    }

    if (visMode_ == VisMode::Bar || visMode_ == VisMode::Dual) {
        int innerW = (specRc.right - specRc.left) - 6;
        int colW = std::max(3, innerW / 32);
        for (int b = 0; b < 32; ++b) {
            int bx0 = specRc.left + 3 + (b * innerW) / 32;
            int bx1 = std::max(bx0 + 2, bx0 + colW - 2);
            RECT br{bx0, specRc.top + 2, bx1, specRc.bottom - 2};
            drawSegmentedBar(memDC, br, snap.spectrum[b], snap.specPeak[b], true);
        }
    }
    if (visMode_ == VisMode::Line) {
        int innerW = (specRc.right - specRc.left) - 6;
        HPEN pen = CreatePen(PS_SOLID, 2, tint(kTextCyan));
        HPEN old = (HPEN)SelectObject(memDC, pen);
        for (int b = 0; b < 32; ++b) {
            int px = specRc.left + 3 + (b * innerW) / 31;
            int py = specRc.bottom - 3 - static_cast<int>(snap.spectrum[b] * (specH - 6));
            if (b == 0) MoveToEx(memDC, px, py, nullptr);
            else LineTo(memDC, px, py);
        }
        SelectObject(memDC, old);
        DeleteObject(pen);
    }
    if (visMode_ == VisMode::Wave || visMode_ == VisMode::Dual) {
        int innerW = (specRc.right - specRc.left) - 4;
        int midY = (specRc.top + specRc.bottom) / 2;
        int amp = (specH / 2) - 4;
        COLORREF colL = (visMode_ == VisMode::Dual) ? RGB(100, 255, 140) : kTextCyan;
        HPEN penL = CreatePen(PS_SOLID, 1, tint(colL));
        HPEN old = (HPEN)SelectObject(memDC, penL);
        for (int i = 0; i < 256; ++i) {
            int px = specRc.left + 2 + (i * innerW) / 255;
            int py = midY - static_cast<int>(snap.waveL[i] * amp);
            py = std::clamp<int>(py, specRc.top + 2, specRc.bottom - 2);
            if (i == 0) MoveToEx(memDC, px, py, nullptr);
            else LineTo(memDC, px, py);
        }
        SelectObject(memDC, old);
        DeleteObject(penL);

        if (visMode_ == VisMode::Wave) {
            HPEN penR = CreatePen(PS_SOLID, 1, tint(RGB(220, 140, 255)));
            old = (HPEN)SelectObject(memDC, penR);
            for (int i = 0; i < 256; ++i) {
                int px = specRc.left + 2 + (i * innerW) / 255;
                int py = midY - static_cast<int>(snap.waveR[i] * amp);
                py = std::clamp<int>(py, specRc.top + 2, specRc.bottom - 2);
                if (i == 0) MoveToEx(memDC, px, py, nullptr);
                else LineTo(memDC, px, py);
            }
            SelectObject(memDC, old);
            DeleteObject(penR);
        }
    }

    // VELOCITY GRAPHICS (16 tracks)
    const int voices=16;
    int velLabelY = specRc.bottom + 4;
    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC, specX, velLabelY, opna ? L"FM 1":L"Tr01", 4);
    if (opna) {
        TextOutW(memDC, specX + 6*specW/16, velLabelY, L"SSG", 3);
        TextOutW(memDC, specX + 9*specW/16, velLabelY, L"AD", 2);
        TextOutW(memDC, specX + 10*specW/16, velLabelY, L"RHYTHM", 6);
    } else TextOutW(memDC, specX + specW / 2, velLabelY, L"Tr09", 4);
    RECT vgLblRc{specX + specW - 130, velLabelY, specX + specW, velLabelY + 13};
    if (!opna) DrawTextW(memDC, L"VELOCITY GRAPHICS", -1, &vgLblRc, DT_RIGHT | DT_SINGLELINE);

    RECT velRc{specX, velLabelY + 13, specX + specW, velLabelY + 13 + velH};
    fillRectSolid(memDC, velRc, kPanelDark);
    frameRectSolid(memDC, velRc, kBorderBlue);

    int velInnerW = (velRc.right - velRc.left) - 6;
    int trColW = std::max(6, velInnerW / voices);
    for (int t = 0; t < voices; ++t) {
        int bx0 = velRc.left + 3 + (t * velInnerW) / voices;
        int bx1 = std::max(bx0 + 3, bx0 + trColW - 3);
        RECT br{bx0, velRc.top + 2, bx1, velRc.bottom - 2};
        drawSegmentedBar(memDC, br, snap.meter[t], snap.meterPeak[t], true);
    }

    // Parameter Table below Velocity Graphics (PANPOT / ON-OFF / PROGRAM / KEYCODE)
    int tblY = velRc.bottom + 3;
    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC, rightX, tblY,      L"PANPOT",  6);
    TextOutW(memDC, rightX, tblY + 11, L"ON/OFF",  6);
    TextOutW(memDC, rightX, tblY + 22, L"PROGRAM", 7);
    TextOutW(memDC, rightX, tblY + 33, L"KEYCODE", 7);

    for (int t = 0; t < voices; ++t) {
        int cx = velRc.left + 3 + (t * velInnerW) / voices;
        const auto& tr = snap.track[t];
        wchar_t buf[16];

        // PAN
        SetTextColor(memDC, tint(tr.key_on ? kTextCyan : kTextDim));
        const wchar_t* pt = panText(tr.pan);
        TextOutW(memDC, cx, tblY, pt, (int)wcslen(pt));

        // ON/OFF
        SetTextColor(memDC, tint(tr.key_on ? kKeyActive : kTextDim));
        TextOutW(memDC, cx, tblY + 11, tr.key_on ? L"ON" : L"--", 2);

        // PROGRAM
        SetTextColor(memDC, tint(kTextWhite));
        swprintf(buf, 16, L"%02d", tr.voice % 100);
        TextOutW(memDC, cx, tblY + 22, buf, (int)wcslen(buf));

        // KEYCODE
        SetTextColor(memDC, tint(tr.key_on ? kKeyActive : kTextLavender));
        int k = (tr.note >= 0) ? tr.note : 0;
        if (opna && t>=6 && t<9 && tr.key_on && tr.note<0) wcscpy(buf,L"NS");
        else swprintf(buf, 16, L"%02d", k % 100);
        TextOutW(memDC, cx, tblY + 33, buf, (int)wcslen(buf));
    }

    // =========================================================================
    // 5. NOW PLAYING MUSIC DATA + PROGRESS BAR
    // =========================================================================
    int npY = topY + mainH + 4;
    drawLine(memDC, 0, npY, W, npY, kBorderBlue);

    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(kTextLavender));
    TextOutW(memDC, 8, npY + 3,  L"NOW PLAYING", 11);
    TextOutW(memDC, 8, npY + 15, L"MUSIC DATA>", 11);

    // Song title (clipped + marquee if wide)
    std::wstring displayTitle = snap.title.empty() ? L"(Double-click an SPC or MDX file in the tree)" : snap.title;
    if (!snap.subtitle.empty()) {
        displayTitle += L"   [" + snap.subtitle + L"]";
    }

    RECT titleRc{92, npY + 4, W - 10, npY + 28};
    SelectObject(memDC, fontTitle_);
    SetTextColor(memDC, tint(snap.status == PlayStatus::Error ? RGB(255, 100, 100) : kTextWhite));
    SIZE tsz{};
    GetTextExtentPoint32W(memDC, displayTitle.c_str(), (int)displayTitle.size(), &tsz);
    int availW = titleRc.right - titleRc.left;
    if (tsz.cx > availW && availW > 40) {
        marqueeTick_ = (marqueeTick_ + 1) % (tsz.cx + 80);
        int saved = SaveDC(memDC);
        IntersectClipRect(memDC, titleRc.left, titleRc.top, titleRc.right, titleRc.bottom);
        TextOutW(memDC, titleRc.left - marqueeTick_, titleRc.top, displayTitle.c_str(), (int)displayTitle.size());
        TextOutW(memDC, titleRc.left + (tsz.cx + 80) - marqueeTick_, titleRc.top, displayTitle.c_str(), (int)displayTitle.size());
        RestoreDC(memDC, saved);
    } else {
        marqueeTick_ = 0;
        DrawTextW(memDC, displayTitle.c_str(), -1, &titleRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // Progress / Seek bar (MDXWin purple gradient bar with seek thumb & duration)
    int timeLblW = 92;
    progBarRc_ = {4, npY + 30, W - 8 - timeLblW, npY + 42};
    fillRectSolid(memDC, progBarRc_, RGB(24, 22, 58));
    frameRectSolid(memDC, progBarRc_, kBorderBright);
    float frac = 0.0f;
    if (snap.totalDurationMs > 0) {
        frac = std::clamp(static_cast<float>(snap.elapsedMs) / static_cast<float>(snap.totalDurationMs), 0.0f, 1.0f);
    } else if (snap.status == PlayStatus::Converting) {
        frac = static_cast<float>((GetTickCount() / 20) % 100) / 100.0f;
    }
    int barInnerW = std::max(1, static_cast<int>(progBarRc_.right - progBarRc_.left - 2));
    int fillW = static_cast<int>(barInnerW * frac);
    if (fillW > 0) {
        RECT progFill{progBarRc_.left + 1, progBarRc_.top + 1, progBarRc_.left + 1 + fillW, progBarRc_.bottom - 1};
        fillRectSolid(memDC, progFill, RGB(120, 110, 210));
        RECT progHi{progFill.left, progFill.top, progFill.right, progFill.top + 3};
        fillRectSolid(memDC, progHi, RGB(165, 160, 245));
    }
    // Seek thumb indicator when playable
    if (snap.totalDurationMs > 0 && (snap.status == PlayStatus::Playing || snap.status == PlayStatus::Paused)) {
        int thumbX = progBarRc_.left + 1 + std::clamp(fillW - 2, 0, std::max(0, barInnerW - 5));
        RECT thumbRc{thumbX, progBarRc_.top + 1, thumbX + 5, progBarRc_.bottom - 1};
        fillRectSolid(memDC, thumbRc, kTextWhite);
    }

    // Elapsed / Total duration text next to seek bar
    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(kTextCyan));
    long eSec = std::max(0L, snap.elapsedMs / 1000L);
    long tSec = std::max(0L, snap.totalDurationMs / 1000L);
    wchar_t durTxt[32];
    swprintf(durTxt, 32, L"%02ld:%02ld / %02ld:%02ld", eSec / 60, eSec % 60, tSec / 60, tSec % 60);
    RECT durRc{progBarRc_.right + 4, npY + 30, W - 4, npY + 42};
    DrawTextW(memDC, durTxt, -1, &durRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // =========================================================================
    // 6. FOLDER PLAYLIST (MDXWin directory list style)
    // =========================================================================
    int listTopY = npY + nowPlayH + 2;
    int listBotY = H - btnBarH - 4;
    playlistRc_ = {4, listTopY, W - 4, std::max(listTopY + 24, listBotY)};
    fillRectSolid(memDC, playlistRc_, kBgBlack);
    frameRectSolid(memDC, playlistRc_, kBorderBlue);

    // Header row inside playlist
    RECT plHdr{playlistRc_.left + 1, playlistRc_.top + 1, playlistRc_.right - 1, playlistRc_.top + 18};
    fillRectSolid(memDC, plHdr, RGB(16, 18, 46));
    SelectObject(memDC, fontSmall_);
    SetTextColor(memDC, tint(kTextCyan));
    wchar_t plHdrTxt[128];
    swprintf(plHdrTxt, 128, L" < Playlist >  %d tracks  (Double-click to play / Auto-next %ls)",
             (int)playlist.size(), autoAdvance ? L"ON" : L"OFF");
    TextOutW(memDC, plHdr.left + 4, plHdr.top + 2, plHdrTxt, (int)wcslen(plHdrTxt));

    int rowsTop = plHdr.bottom + 1;
    int rowsAvailH = std::max<int>(0, playlistRc_.bottom - 2 - rowsTop);
    playlistRowH_ = 18;
    playlistVisibleRows_ = std::max(1, rowsAvailH / playlistRowH_);

    int maxScroll = std::max(0, static_cast<int>(playlist.size()) - playlistVisibleRows_);
    playlistScroll_ = std::clamp(playlistScroll_, 0, maxScroll);

    int rowW = std::max(100, static_cast<int>(playlistRc_.right - playlistRc_.left - 4));
    int timeColW = 54;
    int nameColW = std::clamp(rowW * 30 / 100, 140, 230);
    int titleColX = playlistRc_.left + 8 + nameColW + 8;
    int titleColRight = playlistRc_.right - 8 - timeColW - 6;

    SelectObject(memDC, fontList_);
    for (int r = 0; r < playlistVisibleRows_; ++r) {
        int idx = playlistScroll_ + r;
        if (idx >= static_cast<int>(playlist.size())) break;
        int ry = rowsTop + r * playlistRowH_;
        RECT rowRc{playlistRc_.left + 2, ry, playlistRc_.right - 2, std::min<int>(playlistRc_.bottom - 1, ry + playlistRowH_)};

        bool isPlaying = (idx == currentPlaylistIdx);
        bool isSel = (idx == selectedPlaylistIdx_);
        if (isPlaying) {
            fillRectSolid(memDC, rowRc, kHighlightBg);
        } else if (isSel) {
            fillRectSolid(memDC, rowRc, RGB(34, 36, 82));
        }

        // Subtle separator like MDXWin
        drawLine(memDC, rowRc.left, rowRc.bottom - 1, rowRc.right, rowRc.bottom - 1, RGB(32, 34, 72));

        const auto& entry = playlist[idx];
        wchar_t prefix[32];
        swprintf(prefix, 32, L"%ls %02d. ", isPlaying ? L"\u25B6" : L" ", idx + 1);
        std::wstring fileCol = prefix + entry.displayName;

        // Column 1: Filename
        SetTextColor(memDC, tint(isPlaying ? kTextWhite : (entry.isSpc ? kTextLavender : kTextCyan)));
        RECT nameRc{rowRc.left + 6, rowRc.top + 1, std::min<int>(rowRc.right - 6, rowRc.left + 6 + nameColW), rowRc.bottom - 1};
        DrawTextW(memDC, fileCol.c_str(), -1, &nameRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // Column 2: Song Title (if space available)
        if (titleColRight > titleColX + 40) {
            std::wstring titleTxt = entry.title;
            SetTextColor(memDC, tint(isPlaying ? kTextWhite : RGB(215, 222, 255)));
            RECT titleColRc{titleColX, rowRc.top + 1, titleColRight, rowRc.bottom - 1};
            DrawTextW(memDC, titleTxt.c_str(), -1, &titleColRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        }

        // Column 3: Duration (MM:SS)
        wchar_t durCol[16];
        if (entry.durationSec >= 0) {
            swprintf(durCol, 16, L"%02d:%02d", entry.durationSec / 60, entry.durationSec % 60);
        } else {
            swprintf(durCol, 16, L"--:--");
        }
        SetTextColor(memDC, tint(isPlaying ? kTextWhite : (entry.durationSec >= 0 ? kTextCyan : kTextDim)));
        RECT timeRc{rowRc.right - timeColW - 6, rowRc.top + 1, rowRc.right - 6, rowRc.bottom - 1};
        DrawTextW(memDC, durCol, -1, &timeRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }

    // =========================================================================
    // 7. BOTTOM RETRO CONTROL BUTTON BAR (MDXWin style)
    // =========================================================================
    int btnY = H - btnBarH;
    RECT barBg{0, btnY, W, H};
    fillRectSolid(memDC, barBg, RGB(8, 10, 26));
    drawLine(memDC, 0, btnY, W, btnY, kBorderBlue);

    struct CtrlBtn {
        std::wstring label;
        HitAction act;
        bool active;
    };
    std::vector<CtrlBtn> cbtns = {
        {L"PLAY",  HitAction::Play,  snap.status == PlayStatus::Playing},
        {L"PAUSE", HitAction::Pause, snap.status == PlayStatus::Paused},
        {L"STOP",  HitAction::Stop,  snap.status == PlayStatus::Stopped},
        {L"PREV",  HitAction::Prev,  false},
        {L"NEXT",  HitAction::Next,  false},
        {autoAdvance ? L"AUTO:ON" : L"AUTO:OFF", HitAction::ToggleAuto, autoAdvance},
        {loopModeLabel, HitAction::ToggleLoop, loopMode != LoopMode::Off},
        {pcmModeLabel, HitAction::CyclePcm, false}
    };

    int nBtns = static_cast<int>(cbtns.size());
    int gap = 5;
    int totalMargin = 8 * 2 + gap * (nBtns - 1);
    int bw = std::max(44, (W - totalMargin) / nBtns);
    SelectObject(memDC, fontMed_);
    for (int i = 0; i < nBtns; ++i) {
        int bx = 8 + i * (bw + gap);
        RECT br{bx, btnY + 4, std::min(W - 6, bx + bw), H - 4};
        fillRectSolid(memDC, br, cbtns[i].active ? kBtnActiveBg : kBtnBg);
        frameRectSolid(memDC, br, cbtns[i].active ? kTextWhite : kBorderBright);
        SetTextColor(memDC, tint(cbtns[i].active ? kTextWhite : kTextLavender));
        DrawTextW(memDC, cbtns[i].label.c_str(), -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        buttons_.push_back({br, cbtns[i].act});
    }

    if (t<1.) {
        int x=int((W+30)*(snap.opna ? eased:1-eased))-15;
        drawLine(memDC,x-6,0,x-6,H,RGB(234,103,23));
        drawLine(memDC,x,0,x,H,RGB(255,220,149),2);
    }
    // Blit to screen
    BitBlt(hdc, rc.left, rc.top, W, H, memDC, 0, 0, SRCCOPY);

    SelectObject(memDC, oldBmp);
    DeleteObject(bmp);
    DeleteDC(memDC);
}

HitResult MdxVisualizer::hitTestClick(int x, int y, bool isDoubleClick) {
    POINT pt{x, y};

    // Volume bar
    if (PtInRect(&volBarRc_, pt)) {
        int w = std::max(1, static_cast<int>(volBarRc_.right - volBarRc_.left));
        int v = std::clamp<int>(((x - volBarRc_.left) * 100) / w, 0, 100);
        return {HitAction::VolumeSet, v};
    }

    // Seek / Progress bar
    RECT progHit = progBarRc_;
    progHit.top -= 3;
    progHit.bottom += 3;
    if (PtInRect(&progHit, pt)) {
        int w = std::max(1, static_cast<int>(progBarRc_.right - progBarRc_.left));
        int permille = std::clamp<int>(((x - progBarRc_.left) * 1000) / w, 0, 1000);
        return {HitAction::SeekFraction, permille};
    }

    // Buttons
    for (const auto& b : buttons_) {
        if (PtInRect(&b.rc, pt)) {
            return {b.action, 0};
        }
    }

    // Playlist rows
    if (PtInRect(&playlistRc_, pt) && y >= playlistRc_.top + 19) {
        int row = (y - (playlistRc_.top + 19)) / playlistRowH_;
        int idx = playlistScroll_ + row;
        selectedPlaylistIdx_ = idx;
        return {isDoubleClick ? HitAction::PlaylistPlay : HitAction::PlaylistSelect, idx};
    }

    return {HitAction::None, 0};
}

HitResult MdxVisualizer::hitTestDrag(int x, int y) {
    RECT expanded = volBarRc_;
    expanded.left -= 12;
    expanded.right += 12;
    expanded.top -= 10;
    expanded.bottom += 10;
    POINT pt{x, y};
    if (PtInRect(&expanded, pt)) {
        int w = std::max(1, static_cast<int>(volBarRc_.right - volBarRc_.left));
        int v = std::clamp<int>(((x - volBarRc_.left) * 100) / w, 0, 100);
        return {HitAction::VolumeSet, v};
    }
    return {HitAction::None, 0};
}

HitResult MdxVisualizer::hitTestSeekDrag(int x, int /*y*/) {
    int w = std::max(1, static_cast<int>(progBarRc_.right - progBarRc_.left));
    int permille = std::clamp<int>(((x - progBarRc_.left) * 1000) / w, 0, 1000);
    return {HitAction::SeekFraction, permille};
}

int MdxVisualizer::hitTestPlaylistIndex(int x, int y) const {
    POINT pt{x, y};
    if (PtInRect(&playlistRc_, pt) && y >= playlistRc_.top + 19) {
        int row = (y - (playlistRc_.top + 19)) / playlistRowH_;
        return playlistScroll_ + row;
    }
    return -1;
}

bool MdxVisualizer::isPointOverVolume(int x, int y) const {
    POINT pt{x, y};
    return PtInRect(&volAreaRc_, pt) != FALSE;
}

void MdxVisualizer::onMouseWheel(int delta, int playlistCount) {
    int lines = (delta > 0) ? -3 : 3;
    int maxScroll = std::max(0, playlistCount - playlistVisibleRows_);
    playlistScroll_ = std::clamp(playlistScroll_ + lines, 0, maxScroll);
}

void MdxVisualizer::ensurePlaylistVisible(int index, int playlistCount) {
    if (index < 0 || index >= playlistCount) return;
    selectedPlaylistIdx_ = index;
    if (index < playlistScroll_) {
        playlistScroll_ = index;
    } else if (index >= playlistScroll_ + playlistVisibleRows_) {
        playlistScroll_ = index - playlistVisibleRows_ + 1;
    }
    int maxScroll = std::max(0, playlistCount - playlistVisibleRows_);
    playlistScroll_ = std::clamp(playlistScroll_, 0, maxScroll);
}

} // namespace player
