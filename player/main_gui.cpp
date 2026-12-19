#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include "engine.hpp"
#include "visualizer.hpp"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr int ID_BTN_OPEN_FOLDER = 1001;
constexpr int ID_BTN_DRIVES      = 1002;
constexpr int ID_BTN_REFRESH     = 1003;
constexpr int ID_TREE_FILES      = 1004;
constexpr UINT_PTR TIMER_VIS     = 1;

constexpr int kToolbarH  = 30;
constexpr int kSplitterW = 5;

struct TreeNodeData {
    fs::path path;
    bool isDir = false;
    bool populated = false;
};

struct AppState {
    HWND mainHwnd = nullptr;
    HWND treeHwnd = nullptr;
    HWND visHwnd  = nullptr;
    HWND btnOpen  = nullptr;
    HWND btnDrives = nullptr;
    HWND btnRefresh = nullptr;
    HFONT uiFont = nullptr;

    int splitX = 310;
    bool draggingSplit = false;
    bool draggingVol = false;
    bool draggingSeek = false;

    bool showingDrives = false;
    fs::path rootFolder;

    player::PlayerEngine engine;
    player::MdxVisualizer vis;

    std::vector<std::unique_ptr<TreeNodeData>> nodePool;
    std::unordered_map<std::wstring, HTREEITEM> pathToItem;
};

std::wstring toLowerW(std::wstring s) {
    for (auto& c : s) {
        if (c >= L'A' && c <= L'Z') c = wchar_t(c - L'A' + L'a');
    }
    return s;
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), n, nullptr, nullptr);
    return out;
}

std::wstring utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    std::wstring out(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), n);
    return out;
}

fs::path getSettingsFilePath() {
    wchar_t appData[MAX_PATH * 4]{};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, appData)) && appData[0]) {
        return fs::path(appData) / L"FMSPCPlayer" / L"settings.ini";
    }
    wchar_t exePath[MAX_PATH * 4]{};
    GetModuleFileNameW(nullptr, exePath, _countof(exePath));
    return fs::path(exePath).parent_path() / L"FMSPCPlayer.ini";
}

struct SavedSettings {
    fs::path lastDir;
    bool showingDrives = false;
    int volume = 90;
    bool autoAdvance = true;
    player::LoopMode loopMode = player::LoopMode::Off;
    fm::PcmMode pcmMode = fm::PcmMode::Auto;
};

SavedSettings loadSettings() {
    SavedSettings st;
    fs::path p = getSettingsFilePath();
    std::ifstream f(p, std::ios::binary);
    if (!f) return st;
    std::string line;
    while (std::getline(f, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string key = line.substr(0, eq);
        std::string val = line.substr(eq + 1);
        if (key == "last_dir" && !val.empty()) {
            st.lastDir = fs::path(utf8ToWide(val));
        } else if (key == "showing_drives") {
            st.showingDrives = (val == "1");
        } else if (key == "volume") {
            try { st.volume = std::clamp(std::stoi(val), 0, 100); } catch (...) {}
        } else if (key == "auto_advance") {
            st.autoAdvance = (val != "0");
        } else if (key == "loop_mode") {
            if (val == "dir") st.loopMode = player::LoopMode::Directory;
            else if (val == "single") st.loopMode = player::LoopMode::Single;
            else st.loopMode = player::LoopMode::Off;
        } else if (key == "pcm_mode") {
            if (val == "drums") st.pcmMode = fm::PcmMode::Drums;
            else if (val == "off") st.pcmMode = fm::PcmMode::Off;
            else st.pcmMode = fm::PcmMode::Auto;
        }
    }
    return st;
}

void saveSettings(const AppState& app) {
    fs::path p = getSettingsFilePath();
    std::error_code ec;
    fs::create_directories(p.parent_path(), ec);
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return;

    fs::path dirToSave = app.rootFolder;
    if (dirToSave.empty()) dirToSave = app.engine.getCurrentFolder();

    f << "last_dir=" << wideToUtf8(dirToSave.wstring()) << "\n";
    f << "showing_drives=" << (app.showingDrives ? "1" : "0") << "\n";
    f << "volume=" << app.engine.getVolume() << "\n";
    f << "auto_advance=" << (app.engine.getAutoAdvance() ? "1" : "0") << "\n";

    const char* lm = "off";
    if (app.engine.getLoopMode() == player::LoopMode::Directory) lm = "dir";
    else if (app.engine.getLoopMode() == player::LoopMode::Single) lm = "single";
    f << "loop_mode=" << lm << "\n";

    const char* pm = "auto";
    if (app.engine.getPcmMode() == fm::PcmMode::Drums) pm = "drums";
    else if (app.engine.getPcmMode() == fm::PcmMode::Off) pm = "off";
    f << "pcm_mode=" << pm << "\n";
}

TreeNodeData* allocNode(AppState& app, const fs::path& p, bool isDir) {
    auto ptr = std::make_unique<TreeNodeData>();
    ptr->path = p;
    ptr->isDir = isDir;
    ptr->populated = false;
    TreeNodeData* raw = ptr.get();
    app.nodePool.push_back(std::move(ptr));
    return raw;
}

HTREEITEM insertTreeItem(AppState& app, HTREEITEM parent, const std::wstring& label,
                         TreeNodeData* data, bool hasDummyChild) {
    TVINSERTSTRUCTW tvis{};
    tvis.hParent = parent;
    tvis.hInsertAfter = TVI_LAST;
    tvis.item.mask = TVIF_TEXT | TVIF_PARAM | TVIF_CHILDREN;
    tvis.item.pszText = const_cast<LPWSTR>(label.c_str());
    tvis.item.lParam = reinterpret_cast<LPARAM>(data);
    tvis.item.cChildren = hasDummyChild ? 1 : 0;
    HTREEITEM hItem = TreeView_InsertItem(app.treeHwnd, &tvis);
    if (hItem && data) {
        app.pathToItem[toLowerW(data->path.wstring())] = hItem;
    }
    return hItem;
}

void populateDirectoryNode(AppState& app, HTREEITEM hParent, TreeNodeData* parentData) {
    if (!parentData || !parentData->isDir || parentData->populated) return;
    parentData->populated = true;

    std::vector<fs::path> dirs;
    std::vector<fs::path> files;

    std::error_code ec;
    for (const auto& entry : fs::directory_iterator(parentData->path, fs::directory_options::skip_permission_denied, ec)) {
        if (ec) break;
        std::error_code ec2;
        if (entry.is_directory(ec2)) {
            auto name = entry.path().filename().wstring();
            if (!name.empty() && name[0] == L'.') continue; // skip hidden dot dirs like .git
            dirs.push_back(entry.path());
        } else if (entry.is_regular_file(ec2) && player::isPlayableExtension(entry.path())) {
            files.push_back(entry.path());
        }
    }

    auto cmp = [](const fs::path& a, const fs::path& b) {
        return toLowerW(a.filename().wstring()) < toLowerW(b.filename().wstring());
    };
    std::sort(dirs.begin(), dirs.end(), cmp);
    std::sort(files.begin(), files.end(), cmp);

    SendMessageW(app.treeHwnd, WM_SETREDRAW, FALSE, 0);
    for (const auto& d : dirs) {
        auto* nd = allocNode(app, d, true);
        std::wstring label = L"[+] " + d.filename().wstring();
        insertTreeItem(app, hParent, label, nd, true);
    }
    for (const auto& f : files) {
        auto* nd = allocNode(app, f, false);
        std::wstring ext = toLowerW(f.extension().wstring());
        std::wstring icon = (ext == L".spc" || ext == L".rsn") ? L"\u266A " : L"\u266B ";
        insertTreeItem(app, hParent, icon + f.filename().wstring(), nd, false);
    }
    SendMessageW(app.treeHwnd, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(app.treeHwnd, nullptr, TRUE);
}

void clearTree(AppState& app) {
    TreeView_DeleteAllItems(app.treeHwnd);
    app.nodePool.clear();
    app.pathToItem.clear();
}

void loadRootFolder(AppState& app, const fs::path& folder, bool persist = true) {
    app.showingDrives = false;
    app.rootFolder = folder;
    clearTree(app);

    std::wstring label = folder.filename().wstring();
    if (label.empty()) label = folder.wstring();
    auto* rootNode = allocNode(app, folder, true);
    HTREEITEM hRoot = insertTreeItem(app, TVI_ROOT, L"[DIR] " + label, rootNode, true);
    populateDirectoryNode(app, hRoot, rootNode);
    TreeView_Expand(app.treeHwnd, hRoot, TVE_EXPAND);
    if (persist) saveSettings(app);
}

void loadDrivesTree(AppState& app, bool persist = true) {
    app.showingDrives = true;
    clearTree(app);

    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[4] = {wchar_t(L'A' + i), L':', L'\\', L'\0'};
        UINT type = GetDriveTypeW(root);
        if (type == DRIVE_NO_ROOT_DIR || type == DRIVE_UNKNOWN) continue;
        fs::path dp(root);
        auto* nd = allocNode(app, dp, true);
        std::wstring lbl = std::wstring(L"[DRIVE] ") + root;
        insertTreeItem(app, TVI_ROOT, lbl, nd, true);
    }
    if (persist) saveSettings(app);
}

void syncTreeSelectionToCurrentTrack(AppState& app) {
    auto snap = app.engine.getSnapshot();
    if (snap.filePath.empty()) return;
    auto it = app.pathToItem.find(toLowerW(snap.filePath));
    if (it != app.pathToItem.end()) {
        TreeView_SelectItem(app.treeHwnd, it->second);
        TreeView_EnsureVisible(app.treeHwnd, it->second);
    }
}

void copyTextToClipboard(HWND owner, const std::wstring& text) {
    if (text.empty()) return;
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* dst = GlobalLock(hMem);
        if (dst) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        } else {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

void saveS98(HWND owner, const std::shared_ptr<const player::Opna>& opna, fs::path source) {
    if (!opna) {
        MessageBoxW(owner,L"OPNA モードで SPC の変換が完了してから保存してください。",L"S98",MB_OK);
        return;
    }
    std::vector<wchar_t> name(32768);
    auto proposed=source.filename().replace_extension(L".s98").wstring();
    if (proposed.size()>=name.size()) return;
    std::copy(proposed.begin(),proposed.end(),name.begin());
    OPENFILENAMEW dlg{};
    dlg.lStructSize=sizeof(dlg);
    dlg.hwndOwner=owner;
    dlg.lpstrTitle=L"OPNA の演奏を S98 に保存";
    dlg.lpstrFilter=L"S98 v3 (YM2608)\0*.s98\0\0";
    dlg.lpstrDefExt=L"s98";
    dlg.lpstrFile=name.data();
    dlg.nMaxFile=DWORD(name.size());
    dlg.Flags=OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST|OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&dlg)) return;
    fs::path path(name.data());
    if (toLowerW(path.extension().wstring())!=L".s98") {
        MessageBoxW(owner,L"拡張子に .s98 を指定してください。",L"S98",MB_ICONWARNING);
        return;
    }
    try {
        auto stream=opna->s98();
        std::ofstream file;
        file.exceptions(std::ios::badbit|std::ios::failbit);
        file.open(path,std::ios::binary);
        file.write(reinterpret_cast<const char*>(stream.data()),stream.size());
        file.close();
    } catch (const std::exception&) {
        MessageBoxW(owner,L"S98 ファイルを保存できませんでした。",L"S98",MB_ICONERROR);
    }
}

void showPathContextMenu(HWND owner, int screenX, int screenY, const fs::path& targetPath,
                         player::PlayerEngine& engine) {
    if (targetPath.empty()) return;
    HMENU hMenu = CreatePopupMenu();
    if (!hMenu) return;
    AppendMenuW(hMenu, MF_STRING, 1, L"パスをコピー (&C)");
    AppendMenuW(hMenu, MF_STRING, 2, L"エクスプローラーで表示 (&E)");

    fs::path source;
    std::wstring member;
    auto opna=engine.currentOpna(source,&member);
    if (opna && source==targetPath)
        AppendMenuW(hMenu,MF_STRING,3,L"OPNA の演奏を S98 に保存 (&S)\tCtrl+S");
    SetForegroundWindow(owner);
    UINT cmd = TrackPopupMenu(hMenu, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenX, screenY, 0, owner, nullptr);
    DestroyMenu(hMenu);

    if (cmd == 3) saveS98(owner,opna,member.empty() ? source:fs::path(member));
    else if (cmd == 1) {
        copyTextToClipboard(owner, targetPath.wstring());
    } else if (cmd == 2) {
        std::wstring args = L"/select,\"" + targetPath.wstring() + L"\"";
        ShellExecuteW(owner, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    }
}

bool pickFolderDialog(HWND owner, fs::path& outPath) {
    BROWSEINFOW bi{};
    bi.hwndOwner = owner;
    bi.lpszTitle = L"SPC / MDX フォルダを選択してください";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t buf[MAX_PATH * 4]{};
    bool ok = (SHGetPathFromIDListW(pidl, buf) != FALSE);
    CoTaskMemFree(pidl);
    if (ok && buf[0]) {
        outPath = fs::path(buf);
        return true;
    }
    return false;
}

void layoutChildren(AppState& app) {
    RECT rc{};
    GetClientRect(app.mainHwnd, &rc);
    int W = rc.right - rc.left;
    int H = rc.bottom - rc.top;
    if (W <= 0 || H <= 0) return;

    int minLeft = 180;
    int minRight = 460;
    app.splitX = std::clamp(app.splitX, minLeft, std::max(minLeft, W - minRight));

    int btnW = (app.splitX - 12) / 3;
    MoveWindow(app.btnOpen,    4,                  3, btnW,     kToolbarH - 6, TRUE);
    MoveWindow(app.btnDrives,  6 + btnW,           3, btnW,     kToolbarH - 6, TRUE);
    MoveWindow(app.btnRefresh, 8 + btnW * 2,       3, app.splitX - (10 + btnW * 2), kToolbarH - 6, TRUE);

    MoveWindow(app.treeHwnd, 0, kToolbarH, app.splitX, std::max(0, H - kToolbarH), TRUE);
    int visX = app.splitX + kSplitterW;
    MoveWindow(app.visHwnd, visX, 0, std::max(0, W - visX), H, TRUE);
}

void handleVisHitAction(AppState& app, const player::HitResult& hr) {
    switch (hr.action) {
        case player::HitAction::Play: {
            auto snap = app.engine.getSnapshot();
            if (snap.status == player::PlayStatus::Paused) {
                app.engine.togglePause();
            } else if (snap.status == player::PlayStatus::Stopped) {
                int idx = app.engine.getCurrentIndex();
                if (idx >= 0) app.engine.playIndex(idx);
                else if (!app.engine.getPlaylist().empty()) app.engine.playIndex(0);
            }
            break;
        }
        case player::HitAction::Pause:
            app.engine.togglePause();
            break;
        case player::HitAction::Stop:
            app.engine.stop();
            break;
        case player::HitAction::Prev:
            app.engine.playPrev();
            break;
        case player::HitAction::Next:
            app.engine.playNext(true);
            break;
        case player::HitAction::ToggleAuto:
            app.engine.setAutoAdvance(!app.engine.getAutoAdvance());
            saveSettings(app);
            break;
        case player::HitAction::ToggleLoop:
            app.engine.cycleLoopMode();
            saveSettings(app);
            break;
        case player::HitAction::CyclePcm:
            app.engine.cyclePcmMode();
            saveSettings(app);
            break;
        case player::HitAction::VisBar:
            app.vis.setVisMode(player::VisMode::Bar);
            break;
        case player::HitAction::VisWave:
            app.vis.setVisMode(player::VisMode::Wave);
            break;
        case player::HitAction::VisLine:
            app.vis.setVisMode(player::VisMode::Line);
            break;
        case player::HitAction::VisDual:
            app.vis.setVisMode(player::VisMode::Dual);
            break;
        case player::HitAction::VolumeSet:
            app.engine.setVolume(hr.value);
            break;
        case player::HitAction::VolumeDown:
            app.engine.adjustVolume(-5);
            break;
        case player::HitAction::VolumeUp:
            app.engine.adjustVolume(5);
            break;
        case player::HitAction::ToggleMute:
            app.engine.toggleMute();
            break;
        case player::HitAction::SeekFraction: {
            auto snap = app.engine.getSnapshot();
            if (snap.totalDurationMs > 0) {
                long targetMs = static_cast<long>((static_cast<int64_t>(snap.totalDurationMs) * hr.value) / 1000);
                app.engine.seekToMs(targetMs);
            }
            break;
        }
        case player::HitAction::PlaylistPlay:
            app.engine.playIndex(hr.value);
            break;
        case player::HitAction::PlaylistSelect:
        case player::HitAction::None:
            break;
    }
    InvalidateRect(app.visHwnd, nullptr, FALSE);
}

void activateTreeItem(AppState& app, HTREEITEM hItem) {
    if (!hItem) return;
    TVITEMW tvi{};
    tvi.mask = TVIF_PARAM;
    tvi.hItem = hItem;
    if (!TreeView_GetItem(app.treeHwnd, &tvi)) return;
    auto* nd = reinterpret_cast<TreeNodeData*>(tvi.lParam);
    if (!nd) return;
    if (nd->isDir) {
        TreeView_Expand(app.treeHwnd, hItem, TVE_TOGGLE);
    } else {
        app.engine.playFileInFolder(nd->path);
        auto pl = app.engine.getPlaylist();
        app.vis.ensurePlaylistVisible(app.engine.getCurrentIndex(), static_cast<int>(pl.size()));
    }
}

LRESULT CALLBACK VisPaneProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (msg) {
        case WM_ERASEBKGND:
            return 1; // handled by double-buffered WM_PAINT
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (app) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                auto snap = app->engine.getSnapshot();
                auto pl = app->engine.getPlaylist();
                app->vis.render(hdc, rc, snap, pl, app->engine.getCurrentIndex(),
                                app->engine.getAutoAdvance(),
                                app->engine.getLoopMode(),
                                app->engine.getLoopModeLabel(),
                                app->engine.getPcmModeLabel());
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            if (!app) break;
            SetFocus(hwnd);
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            if (x >= 8 && x < 96 && y >= 1 && y < 25) {
                bool opna = app->engine.toggleOpna();
                TreeView_SetBkColor(app->treeHwnd, opna ? RGB(27,13,6) : RGB(8,8,22));
                TreeView_SetTextColor(app->treeHwnd, opna ? RGB(255,218,170) : RGB(210,215,250));
                TreeView_SetLineColor(app->treeHwnd, opna ? RGB(177,83,30) : RGB(78,82,150));
                SetWindowTextW(app->mainHwnd, opna ? L"FMSPC Player  -  YM2608 / OPNA"
                    : L"FMSPC Player  -  SPC -> YM2151 MDX Live Player");
                InvalidateRect(app->mainHwnd, nullptr, FALSE);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            auto hr = app->vis.hitTestClick(x, y, false);
            if (hr.action == player::HitAction::VolumeSet) {
                app->draggingVol = true;
                SetCapture(hwnd);
            } else if (hr.action == player::HitAction::SeekFraction) {
                app->draggingSeek = true;
                SetCapture(hwnd);
            }
            handleVisHitAction(*app, hr);
            return 0;
        }
        case WM_RBUTTONUP: {
            if (!app) break;
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            fs::path targetPath;
            int plIdx = app->vis.hitTestPlaylistIndex(x, y);
            auto pl = app->engine.getPlaylist();
            if (plIdx >= 0 && plIdx < static_cast<int>(pl.size())) {
                targetPath = pl[plIdx].path;
            } else {
                auto snap = app->engine.getSnapshot();
                if (!snap.filePath.empty()) targetPath = fs::path(snap.filePath);
            }
            if (!targetPath.empty()) {
                POINT pt{x, y};
                ClientToScreen(hwnd, &pt);
                showPathContextMenu(app->mainHwnd, pt.x, pt.y, targetPath, app->engine);
            }
            return 0;
        }
        case WM_LBUTTONDBLCLK: {
            if (!app) break;
            int x = GET_X_LPARAM(lp);
            int y = GET_Y_LPARAM(lp);
            auto hr = app->vis.hitTestClick(x, y, true);
            handleVisHitAction(*app, hr);
            return 0;
        }
        case WM_MOUSEMOVE: {
            if (app && (wp & MK_LBUTTON)) {
                int x = GET_X_LPARAM(lp);
                int y = GET_Y_LPARAM(lp);
                if (app->draggingVol) {
                    auto hr = app->vis.hitTestDrag(x, y);
                    if (hr.action != player::HitAction::None) {
                        handleVisHitAction(*app, hr);
                    }
                } else if (app->draggingSeek) {
                    auto hr = app->vis.hitTestSeekDrag(x, y);
                    if (hr.action != player::HitAction::None) {
                        handleVisHitAction(*app, hr);
                    }
                }
            }
            return 0;
        }
        case WM_LBUTTONUP: {
            if (app && (app->draggingVol || app->draggingSeek)) {
                app->draggingVol = false;
                app->draggingSeek = false;
                ReleaseCapture();
            }
            return 0;
        }
        case WM_MOUSEWHEEL: {
            if (app) {
                int delta = GET_WHEEL_DELTA_WPARAM(wp);
                POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
                ScreenToClient(hwnd, &pt);
                if (app->vis.isPointOverVolume(pt.x, pt.y)) {
                    app->engine.adjustVolume(delta > 0 ? 5 : -5);
                } else {
                    app->vis.onMouseWheel(delta, static_cast<int>(app->engine.getPlaylist().size()));
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_KEYDOWN: {
            if (!app) break;
            if (wp == VK_SPACE) app->engine.togglePause();
            else if (wp == 'N' || wp == VK_NEXT) app->engine.playNext(true);
            else if (wp == 'P' || wp == VK_PRIOR) app->engine.playPrev();
            else if (wp == 'S') app->engine.stop();
            else if (wp == VK_UP || wp == VK_OEM_PLUS || wp == VK_ADD) app->engine.adjustVolume(5);
            else if (wp == VK_DOWN || wp == VK_OEM_MINUS || wp == VK_SUBTRACT) app->engine.adjustVolume(-5);
            else if (wp == VK_LEFT) app->engine.seekRelativeMs(-5000);
            else if (wp == VK_RIGHT) app->engine.seekRelativeMs(5000);
            else if (wp == 'M') app->engine.toggleMute();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* app = reinterpret_cast<AppState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));

    switch (msg) {
        case WM_CREATE: {
            auto* cs = reinterpret_cast<CREATESTRUCTW*>(lp);
            app = reinterpret_cast<AppState*>(cs->lpCreateParams);
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));
            app->mainHwnd = hwnd;
            app->engine.setNotifyWindow(hwnd);

            app->uiFont = CreateFontW(-13, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                      CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_SWISS, L"Segoe UI");

            app->btnOpen = CreateWindowExW(0, L"BUTTON", L"Folder...",
                                           WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                           0, 0, 80, 24, hwnd, (HMENU)(INT_PTR)ID_BTN_OPEN_FOLDER,
                                           cs->hInstance, nullptr);
            app->btnDrives = CreateWindowExW(0, L"BUTTON", L"Drives",
                                             WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                             0, 0, 80, 24, hwnd, (HMENU)(INT_PTR)ID_BTN_DRIVES,
                                             cs->hInstance, nullptr);
            app->btnRefresh = CreateWindowExW(0, L"BUTTON", L"Refresh",
                                              WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                              0, 0, 80, 24, hwnd, (HMENU)(INT_PTR)ID_BTN_REFRESH,
                                              cs->hInstance, nullptr);
            SendMessageW(app->btnOpen, WM_SETFONT, (WPARAM)app->uiFont, TRUE);
            SendMessageW(app->btnDrives, WM_SETFONT, (WPARAM)app->uiFont, TRUE);
            SendMessageW(app->btnRefresh, WM_SETFONT, (WPARAM)app->uiFont, TRUE);

            app->treeHwnd = CreateWindowExW(
                WS_EX_CLIENTEDGE, WC_TREEVIEWW, L"",
                WS_CHILD | WS_VISIBLE | TVS_HASLINES | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_SHOWSELALWAYS,
                0, 0, 200, 400, hwnd, (HMENU)(INT_PTR)ID_TREE_FILES, cs->hInstance, nullptr);
            SendMessageW(app->treeHwnd, WM_SETFONT, (WPARAM)app->uiFont, TRUE);
            TreeView_SetBkColor(app->treeHwnd, RGB(8, 8, 22));
            TreeView_SetTextColor(app->treeHwnd, RGB(210, 215, 250));
            TreeView_SetLineColor(app->treeHwnd, RGB(78, 82, 150));

            app->visHwnd = CreateWindowExW(
                0, L"FMSPCVisPane", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP,
                315, 0, 800, 600, hwnd, nullptr, cs->hInstance, nullptr);
            SetWindowLongPtrW(app->visHwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(app));

            DragAcceptFiles(hwnd, TRUE);
            SetTimer(hwnd, TIMER_VIS, 16, nullptr); // ~60 FPS
            layoutChildren(*app);
            return 0;
        }
        case WM_SIZE:
            if (app) layoutChildren(*app);
            return 0;
        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lp);
            mmi->ptMinTrackSize.x = 760;
            mmi->ptMinTrackSize.y = 520;
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            if (app) {
                RECT rc{};
                GetClientRect(hwnd, &rc);
                bool warm = app->engine.getSnapshot().opna;
                // Top toolbar background
                RECT tb{0, 0, app->splitX, kToolbarH};
                HBRUSH brTb = CreateSolidBrush(warm ? RGB(48,24,9) : RGB(14,16,40));
                FillRect(hdc, &tb, brTb);
                DeleteObject(brTb);

                // Splitter bar
                RECT sp{app->splitX, 0, app->splitX + kSplitterW, rc.bottom};
                HBRUSH brSp = CreateSolidBrush(warm ? RGB(175,81,27) : RGB(68,70,145));
                FillRect(hdc, &sp, brSp);
                DeleteObject(brSp);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_SETCURSOR: {
            if (app && LOWORD(lp) == HTCLIENT) {
                POINT pt{};
                GetCursorPos(&pt);
                ScreenToClient(hwnd, &pt);
                if (pt.x >= app->splitX - 2 && pt.x <= app->splitX + kSplitterW + 2) {
                    SetCursor(LoadCursorW(nullptr, IDC_SIZEWE));
                    return TRUE;
                }
            }
            break;
        }
        case WM_LBUTTONDOWN: {
            if (app) {
                int x = GET_X_LPARAM(lp);
                if (x >= app->splitX - 2 && x <= app->splitX + kSplitterW + 2) {
                    app->draggingSplit = true;
                    SetCapture(hwnd);
                    return 0;
                }
            }
            break;
        }
        case WM_MOUSEMOVE: {
            if (app && app->draggingSplit) {
                app->splitX = GET_X_LPARAM(lp);
                layoutChildren(*app);
                InvalidateRect(hwnd, nullptr, FALSE);
                return 0;
            }
            break;
        }
        case WM_LBUTTONUP: {
            if (app && app->draggingSplit) {
                app->draggingSplit = false;
                ReleaseCapture();
                return 0;
            }
            break;
        }
        case WM_COMMAND: {
            if (!app) break;
            int id = LOWORD(wp);
            if (id == ID_BTN_OPEN_FOLDER) {
                fs::path chosen;
                if (pickFolderDialog(hwnd, chosen)) {
                    loadRootFolder(*app, chosen);
                }
                return 0;
            } else if (id == ID_BTN_DRIVES) {
                loadDrivesTree(*app);
                return 0;
            } else if (id == ID_BTN_REFRESH) {
                if (app->showingDrives) loadDrivesTree(*app);
                else if (!app->rootFolder.empty()) loadRootFolder(*app, app->rootFolder);
                return 0;
            }
            break;
        }
        case WM_NOTIFY: {
            if (!app) break;
            auto* nm = reinterpret_cast<NMHDR*>(lp);
            if (nm->idFrom == ID_TREE_FILES) {
                if (nm->code == TVN_ITEMEXPANDINGW) {
                    auto* nmtv = reinterpret_cast<NMTREEVIEWW*>(lp);
                    if (nmtv->action == TVE_EXPAND) {
                        auto* nd = reinterpret_cast<TreeNodeData*>(nmtv->itemNew.lParam);
                        populateDirectoryNode(*app, nmtv->itemNew.hItem, nd);
                    }
                } else if (nm->code == NM_DBLCLK) {
                    POINT pt{};
                    GetCursorPos(&pt);
                    ScreenToClient(app->treeHwnd, &pt);
                    TVHITTESTINFO ht{};
                    ht.pt = pt;
                    HTREEITEM hItem = TreeView_HitTest(app->treeHwnd, &ht);
                    if (hItem && (ht.flags & (TVHT_ONITEMLABEL | TVHT_ONITEMICON | TVHT_ONITEM))) {
                        activateTreeItem(*app, hItem);
                        return 1; // suppress default expand toggle on file double-click
                    }
                } else if (nm->code == NM_RCLICK) {
                    POINT screenPt{};
                    GetCursorPos(&screenPt);
                    POINT clientPt = screenPt;
                    ScreenToClient(app->treeHwnd, &clientPt);
                    TVHITTESTINFO ht{};
                    ht.pt = clientPt;
                    HTREEITEM hItem = TreeView_HitTest(app->treeHwnd, &ht);
                    if (hItem) {
                        TreeView_SelectItem(app->treeHwnd, hItem);
                        TVITEMW tvi{};
                        tvi.mask = TVIF_PARAM;
                        tvi.hItem = hItem;
                        if (TreeView_GetItem(app->treeHwnd, &tvi)) {
                            auto* nd = reinterpret_cast<TreeNodeData*>(tvi.lParam);
                            if (nd && !nd->path.empty()) {
                                showPathContextMenu(hwnd, screenPt.x, screenPt.y, nd->path, app->engine);
                                return 1;
                            }
                        }
                    }
                } else if (nm->code == NM_RETURN) {
                    HTREEITEM hSel = TreeView_GetSelection(app->treeHwnd);
                    if (hSel) {
                        activateTreeItem(*app, hSel);
                        return 1;
                    }
                }
            }
            break;
        }
        case WM_DROPFILES: {
            if (!app) break;
            HDROP hDrop = reinterpret_cast<HDROP>(wp);
            wchar_t pathBuf[MAX_PATH * 4]{};
            if (DragQueryFileW(hDrop, 0, pathBuf, _countof(pathBuf)) > 0) {
                fs::path dropped(pathBuf);
                std::error_code ec;
                if (fs::is_directory(dropped, ec)) {
                    loadRootFolder(*app, dropped);
                    // Auto-play first playable file in dropped folder if any
                    for (const auto& entry : fs::directory_iterator(dropped, ec)) {
                        if (entry.is_regular_file(ec) && player::isPlayableExtension(entry.path())) {
                            app->engine.playFileInFolder(entry.path());
                            break;
                        }
                    }
                } else if (fs::is_regular_file(dropped, ec) && player::isPlayableExtension(dropped)) {
                    loadRootFolder(*app, dropped.parent_path());
                    app->engine.playFileInFolder(dropped);
                }
            }
            DragFinish(hDrop);
            return 0;
        }
        case WM_TIMER: {
            if (app && wp == TIMER_VIS) {
                InvalidateRect(app->visHwnd, nullptr, FALSE);
            }
            return 0;
        }
        case player::WM_APP_TRACK_FINISHED: {
            if (app && app->engine.getAutoAdvance()) {
                bool wrap = (app->engine.getLoopMode() == player::LoopMode::Directory);
                app->engine.playNext(wrap);
            }
            return 0;
        }
        case player::WM_APP_STATE_CHANGED: {
            if (app) {
                auto pl = app->engine.getPlaylist();
                app->vis.ensurePlaylistVisible(app->engine.getCurrentIndex(), static_cast<int>(pl.size()));
                syncTreeSelectionToCurrentTrack(*app);
                InvalidateRect(app->visHwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_DESTROY:
            KillTimer(hwnd, TIMER_VIS);
            if (app) {
                saveSettings(*app);
                if (app->uiFont) {
                    DeleteObject(app->uiFont);
                    app->uiFont = nullptr;
                }
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int nCmdShow) {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    INITCOMMONCONTROLSEX icc{};
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_TREEVIEW_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW visWc{};
    visWc.cbSize = sizeof(visWc);
    visWc.style = CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW;
    visWc.lpfnWndProc = VisPaneProc;
    visWc.hInstance = hInst;
    visWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    visWc.lpszClassName = L"FMSPCVisPane";
    RegisterClassExW(&visWc);

    WNDCLASSEXW mainWc{};
    mainWc.cbSize = sizeof(mainWc);
    mainWc.style = CS_HREDRAW | CS_VREDRAW;
    mainWc.lpfnWndProc = MainWndProc;
    mainWc.hInstance = hInst;
    mainWc.hIcon = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR));
    mainWc.hIconSm = static_cast<HICON>(LoadImageW(hInst, MAKEINTRESOURCEW(101), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR));
    mainWc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    mainWc.hbrBackground = CreateSolidBrush(RGB(10, 10, 24));
    mainWc.lpszClassName = L"FMSPCPlayerMain";
    RegisterClassExW(&mainWc);

    auto app = std::make_unique<AppState>();
    HWND hwnd = CreateWindowExW(
        0, L"FMSPCPlayerMain", L"FMSPC Player  -  SPC -> YM2151 MDX Live Player",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, 1180, 720,
        nullptr, nullptr, hInst, app.get());

    if (!hwnd) {
        CoUninitialize();
        return 1;
    }

    // Restore persisted settings
    SavedSettings saved = loadSettings();
    app->engine.setVolume(saved.volume);
    app->engine.setAutoAdvance(saved.autoAdvance);
    app->engine.setLoopMode(saved.loopMode);
    app->engine.setPcmMode(saved.pcmMode);

    // Initial folder/file from command line, or last remembered directory, or current directory
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    fs::path initialPath;
    if (argv && argc >= 2) {
        initialPath = fs::path(argv[1]);
    }
    if (argv) LocalFree(argv);

    std::error_code ec;
    if (!initialPath.empty() && fs::is_regular_file(initialPath, ec) && player::isPlayableExtension(initialPath)) {
        loadRootFolder(*app, initialPath.parent_path(), true);
        app->engine.playFileInFolder(initialPath);
    } else if (!initialPath.empty() && fs::is_directory(initialPath, ec)) {
        loadRootFolder(*app, initialPath, true);
    } else if (saved.showingDrives) {
        app->rootFolder = saved.lastDir;
        loadDrivesTree(*app, false);
    } else if (!saved.lastDir.empty() && fs::is_directory(saved.lastDir, ec)) {
        loadRootFolder(*app, saved.lastDir, false);
    } else {
        loadRootFolder(*app, fs::current_path(ec), false);
    }

    ShowWindow(hwnd, nCmdShow);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.message==WM_KEYDOWN && msg.wParam=='S' && (GetKeyState(VK_CONTROL)&0x8000)) {
            if (!(msg.lParam & (1L<<30))) {
                fs::path source;
                std::wstring member;
                auto opna=app->engine.currentOpna(source,&member);
                if (!member.empty()) source=member;
                saveS98(hwnd,opna,source);
            }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    app.reset();
    CoUninitialize();
    return static_cast<int>(msg.wParam);
}
