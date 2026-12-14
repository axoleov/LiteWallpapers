// LiteWallpapers - a tiny live (video) wallpaper player for Windows 10 / 11.
// Pure Win32 + Media Foundation (MFPlay). No runtime dependencies, hardware accelerated.

#define UNICODE
#define _UNICODE
#define NOMINMAX
#include <windows.h>
#include <objbase.h>
#include <propidl.h>
#include <shellapi.h>
#include <commdlg.h>
#include <commctrl.h>
#include <wtsapi32.h>
#include <dwmapi.h>
#include <mfapi.h>
#include <mfplay.h>
#include <evr.h>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfplay.lib")
#pragma comment(lib, "wtsapi32.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

// ---------------------------------------------------------------- constants
#define WM_TRAY     (WM_APP + 1)
#define WM_PLAYER   (WM_APP + 2)
#define TIMER_POLL    1
#define TIMER_REBUILD 2
#define MAX_WALLS 8

enum {
    ID_VIDEO = 101, ID_BROWSE, ID_SCALE, ID_ALLMON, ID_MUTE, ID_VOLUME, ID_AUTOSTART,
    ID_PBATT, ID_PSAVER, ID_PFULL, ID_PCOVER, ID_PAUSEBTN, ID_CLOSE
};
enum { CMD_SETTINGS = 201, CMD_CHOOSE, CMD_PAUSE, CMD_EXIT };

static const wchar_t* APP_NAME = L"LiteWallpapers";
static const wchar_t* REG_KEY  = L"Software\\LiteWallpapers";
static const wchar_t* RUN_KEY  = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";

// ---------------------------------------------------------------- settings
struct Settings {
    wchar_t video[1024];
    DWORD mute, volume, scale, allMon, pBatt, pSaver, pFull, pCover;
};
static Settings g_s;

// ---------------------------------------------------------------- globals
static HINSTANCE g_inst;
static HWND g_ctl, g_set;
static HWND g_hVideo, g_hVolume, g_hScale, g_hPauseBtn;
static UINT g_msgTaskbar, g_msgShow;
static bool g_userPaused = false, g_locked = false;
static int  g_dpi = 96, g_gen = 0, g_retry = 0;
static HFONT g_font, g_fontBold;

static int S(int v) { return MulDiv(v, g_dpi, 96); }

// ---------------------------------------------------------------- registry helpers
static DWORD RegDw(const wchar_t* name, DWORD def) {
    DWORD v = def, sz = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, name, RRF_RT_REG_DWORD, NULL, &v, &sz) != ERROR_SUCCESS) v = def;
    return v;
}

static void LoadSettings() {
    ZeroMemory(&g_s, sizeof(g_s));
    DWORD sz = sizeof(g_s.video);
    if (RegGetValueW(HKEY_CURRENT_USER, REG_KEY, L"Video", RRF_RT_REG_SZ, NULL, g_s.video, &sz) != ERROR_SUCCESS)
        g_s.video[0] = 0;
    g_s.mute   = RegDw(L"Mute", 1);
    g_s.volume = RegDw(L"Volume", 50);
    if (g_s.volume > 100) g_s.volume = 100;
    g_s.scale  = RegDw(L"Scale", 0);
    if (g_s.scale > 2) g_s.scale = 0;
    g_s.allMon = RegDw(L"AllMonitors", 0);
    g_s.pBatt  = RegDw(L"PauseOnBattery", 1);
    g_s.pSaver = RegDw(L"PauseOnBatterySaver", 1);
    g_s.pFull  = RegDw(L"PauseOnFullscreen", 1);
    g_s.pCover = RegDw(L"PauseWhenCovered", 1);
}

static void SaveSettings() {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, REG_KEY, 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return;
    RegSetValueExW(k, L"Video", 0, REG_SZ, (const BYTE*)g_s.video, (lstrlenW(g_s.video) + 1) * sizeof(wchar_t));
    struct { const wchar_t* n; DWORD v; } items[] = {
        { L"Mute", g_s.mute }, { L"Volume", g_s.volume }, { L"Scale", g_s.scale },
        { L"AllMonitors", g_s.allMon }, { L"PauseOnBattery", g_s.pBatt },
        { L"PauseOnBatterySaver", g_s.pSaver }, { L"PauseOnFullscreen", g_s.pFull },
        { L"PauseWhenCovered", g_s.pCover }
    };
    for (auto& it : items) RegSetValueExW(k, it.n, 0, REG_DWORD, (const BYTE*)&it.v, sizeof(DWORD));
    RegCloseKey(k);
}

static bool GetAutostart() {
    return RegGetValueW(HKEY_CURRENT_USER, RUN_KEY, APP_NAME, RRF_RT_REG_SZ, NULL, NULL, NULL) == ERROR_SUCCESS;
}

static void SetAutostart(bool on) {
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS) return;
    if (on) {
        wchar_t exe[MAX_PATH], cmd[MAX_PATH + 32];
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        wsprintfW(cmd, L"\"%s\" --autostart", exe);
        RegSetValueExW(k, APP_NAME, 0, REG_SZ, (const BYTE*)cmd, (lstrlenW(cmd) + 1) * sizeof(wchar_t));
    } else {
        RegDeleteValueW(k, APP_NAME);
    }
    RegCloseKey(k);
}

// ---------------------------------------------------------------- walls (one per monitor)
class PlayerCb : public IMFPMediaPlayerCallback {
public:
    PlayerCb(int idx, int gen) : m_ref(1), m_idx(idx), m_gen(gen) {}
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) {
        if (riid == __uuidof(IUnknown) || riid == __uuidof(IMFPMediaPlayerCallback)) {
            *ppv = static_cast<IMFPMediaPlayerCallback*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = NULL;
        return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef()  { return InterlockedIncrement(&m_ref); }
    STDMETHODIMP_(ULONG) Release() { ULONG r = InterlockedDecrement(&m_ref); if (!r) delete this; return r; }
    void STDMETHODCALLTYPE OnMediaPlayerEvent(MFP_EVENT_HEADER* h) {
        if (!h) return;
        WPARAM wp = (WPARAM)h->eEventType | (FAILED(h->hrEvent) ? 0x10000 : 0);
        PostMessageW(g_ctl, WM_PLAYER, wp, (LPARAM)((m_gen << 4) | m_idx));
    }
private:
    LONG m_ref;
    int m_idx, m_gen;
};

struct Wall {
    HWND hwnd;
    IMFPMediaPlayer* player;
    PlayerCb* cb;
    HMONITOR mon;
    RECT rc;
    bool paused, itemSet, covered;
};
static Wall g_walls[MAX_WALLS];
static int  g_nWalls = 0;

struct MonInfo { HMONITOR h; RECT rc; bool primary; };
static MonInfo g_mons[MAX_WALLS];
static int g_nm = 0;

static BOOL CALLBACK EnumMon(HMONITOR h, HDC, LPRECT, LPARAM) {
    if (g_nm < MAX_WALLS) {
        MONITORINFO mi = { sizeof(mi) };
        GetMonitorInfoW(h, &mi);
        g_mons[g_nm].h = h;
        g_mons[g_nm].rc = mi.rcMonitor;
        g_mons[g_nm].primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        g_nm++;
    }
    return TRUE;
}

static void Balloon(const wchar_t* title, const wchar_t* text) {
    NOTIFYICONDATAW n = { sizeof(n) };
    n.hWnd = g_ctl; n.uID = 1; n.uFlags = NIF_INFO;
    lstrcpynW(n.szInfoTitle, title, 64);
    lstrcpynW(n.szInfo, text, 256);
    n.dwInfoFlags = NIIF_INFO;
    Shell_NotifyIconW(NIM_MODIFY, &n);
}

static void RefreshDesktopWallpaper() {
    wchar_t path[MAX_PATH] = { 0 };
    SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH, path, 0);
    SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, path, SPIF_SENDCHANGE);
}

static void DestroyWalls() {
    g_gen++;
    for (int i = 0; i < g_nWalls; i++) {
        Wall& w = g_walls[i];
        if (w.player) { w.player->Shutdown(); w.player->Release(); }
        if (w.cb) w.cb->Release();
        if (w.hwnd) DestroyWindow(w.hwnd);
    }
    ZeroMemory(g_walls, sizeof(g_walls));
    g_nWalls = 0;
}

static BOOL CALLBACK EnumWorkerW(HWND h, LPARAM lp) {
    if (FindWindowExW(h, NULL, L"SHELLDLL_DefView", NULL)) {
        HWND ww = FindWindowExW(NULL, h, L"WorkerW", NULL);
        if (ww) *(HWND*)lp = ww;
    }
    return TRUE;
}

// Finds the window that sits behind the desktop icons.
static bool FindDesktopParent(HWND& parent, bool& underProgman) {
    HWND prog = FindWindowW(L"Progman", NULL);
    if (!prog) return false;
    DWORD_PTR r;
    SendMessageTimeoutW(prog, 0x052C, 0xD, 1, SMTO_NORMAL, 1000, &r);
    HWND ww = NULL;
    EnumWindows(EnumWorkerW, (LPARAM)&ww);
    if (ww) { parent = ww; underProgman = false; return true; }
    parent = prog; underProgman = true;   // newer Windows builds: draw as child of Progman, at the bottom
    return true;
}

static void ApplyAudio() {
    for (int i = 0; i < g_nWalls; i++) {
        if (!g_walls[i].player) continue;
        g_walls[i].player->SetMute(g_s.mute ? TRUE : FALSE);
        g_walls[i].player->SetVolume(g_s.volume / 100.0f);
    }
}

static void ApplyScaling(Wall& w) {
    if (!w.player || !w.hwnd) return;
    SIZE vid = { 0, 0 }, ar = { 0, 0 };
    w.player->GetNativeVideoSize(&vid, &ar);
    RECT cr; GetClientRect(w.hwnd, &cr);
    float cw = (float)cr.right, ch = (float)cr.bottom;
    MFVideoNormalizedRect nr = { 0.f, 0.f, 1.f, 1.f };
    DWORD mode = MFVideoARMode_None;
    if (g_s.scale == 1) {
        mode = MFVideoARMode_PreservePicture;                   // fit (letterbox)
    } else if (g_s.scale == 0 && vid.cx > 0 && vid.cy > 0 && cw > 0 && ch > 0) {   // fill (crop)
        float va = (ar.cx > 0 && ar.cy > 0) ? (float)ar.cx / (float)ar.cy : (float)vid.cx / (float)vid.cy;
        float ta = cw / ch;
        if (va > ta) { float f = ta / va; nr.left = (1.f - f) / 2.f; nr.right = nr.left + f; }
        else         { float f = va / ta; nr.top = (1.f - f) / 2.f;  nr.bottom = nr.top + f; }
    }
    w.player->SetVideoSourceRect(&nr);
    w.player->SetAspectRatioMode(mode);
    w.player->SetBorderColor(RGB(0, 0, 0));
}

static LRESULT CALLBACK WallProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void BuildWalls() {
    DestroyWalls();
    KillTimer(g_ctl, TIMER_REBUILD);
    if (!g_s.video[0]) return;
    if (GetFileAttributesW(g_s.video) == INVALID_FILE_ATTRIBUTES) {
        Balloon(APP_NAME, L"The selected video file was not found. Please choose another one.");
        return;
    }
    HWND parent = NULL; bool underProg = false;
    if (!FindDesktopParent(parent, underProg)) {
        if (++g_retry < 30) SetTimer(g_ctl, TIMER_REBUILD, 2000, NULL);   // explorer not ready yet
        return;
    }
    g_nm = 0;
    EnumDisplayMonitors(NULL, NULL, EnumMon, 0);
    for (int i = 0; i < g_nm && g_nWalls < MAX_WALLS; i++) {
        if (!g_s.allMon && !g_mons[i].primary) continue;
        Wall& w = g_walls[g_nWalls];
        w.mon = g_mons[i].h; w.rc = g_mons[i].rc;
        int W = w.rc.right - w.rc.left, H = w.rc.bottom - w.rc.top;
        w.hwnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"LWWall", APP_NAME, WS_POPUP,
                                 w.rc.left, w.rc.top, W, H, NULL, NULL, g_inst, NULL);
        if (!w.hwnd) continue;
        SetParent(w.hwnd, parent);
        LONG st = GetWindowLongW(w.hwnd, GWL_STYLE);
        st = (st & ~WS_POPUP) | WS_CHILD | WS_VISIBLE;
        SetWindowLongW(w.hwnd, GWL_STYLE, st);
        POINT pt = { w.rc.left, w.rc.top };
        ScreenToClient(parent, &pt);
        SetWindowPos(w.hwnd, underProg ? HWND_BOTTOM : HWND_TOP, pt.x, pt.y, W, H,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
        w.cb = new PlayerCb(g_nWalls, g_gen);
        HRESULT hr = MFPCreateMediaPlayer(g_s.video, FALSE, MFP_OPTION_NONE, w.cb, w.hwnd, &w.player);
        if (FAILED(hr)) {
            w.player = NULL;
            Balloon(APP_NAME, L"Could not open this video. Try an MP4 (H.264) file.");
        }
        g_nWalls++;
    }
    g_retry = 0;
}

// ---------------------------------------------------------------- pause logic
static BOOL CALLBACK EnumCover(HWND h, LPARAM) {
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    if ((ex & WS_EX_LAYERED) && (ex & WS_EX_TRANSPARENT)) return TRUE;
    BOOL cloaked = FALSE;
    DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    if (cloaked) return TRUE;
    wchar_t cls[64] = { 0 };
    GetClassNameW(h, cls, 64);
    if (!lstrcmpW(cls, L"Progman") || !lstrcmpW(cls, L"WorkerW") ||
        !lstrcmpW(cls, L"Shell_TrayWnd") || !lstrcmpW(cls, L"Shell_SecondaryTrayWnd")) return TRUE;
    RECT r; GetWindowRect(h, &r);
    HMONITOR m = MonitorFromWindow(h, MONITOR_DEFAULTTONULL);
    bool zoomed = IsZoomed(h) != 0;
    for (int i = 0; i < g_nWalls; i++) {
        Wall& w = g_walls[i];
        if (w.mon != m) continue;
        if (zoomed || (r.left <= w.rc.left && r.top <= w.rc.top && r.right >= w.rc.right && r.bottom >= w.rc.bottom))
            w.covered = true;
    }
    return TRUE;
}

static bool GlobalPause() {
    if (g_userPaused || g_locked) return true;
    SYSTEM_POWER_STATUS sp;
    if (GetSystemPowerStatus(&sp)) {
        if (g_s.pBatt && sp.ACLineStatus == 0) return true;
        if (g_s.pSaver && (sp.SystemStatusFlag & 1)) return true;
    }
    if (g_s.pFull) {
        QUERY_USER_NOTIFICATION_STATE st;
        if (SUCCEEDED(SHQueryUserNotificationState(&st)) &&
            (st == QUNS_BUSY || st == QUNS_RUNNING_D3D_FULL_SCREEN || st == QUNS_PRESENTATION_MODE)) return true;
    }
    return false;
}

static void UpdatePause() {
    bool global = GlobalPause();
    for (int i = 0; i < g_nWalls; i++) g_walls[i].covered = false;
    if (!global && g_s.pCover && g_nWalls) EnumWindows(EnumCover, 0);
    for (int i = 0; i < g_nWalls; i++) {
        Wall& w = g_walls[i];
        bool want = global || (g_s.pCover && w.covered);
        if (w.player && w.itemSet && want != w.paused) {
            if (want) w.player->Pause(); else w.player->Play();
            w.paused = want;
        }
    }
    if (g_hPauseBtn) SetWindowTextW(g_hPauseBtn, g_userPaused ? L"Resume wallpaper" : L"Pause wallpaper");
}

// ---------------------------------------------------------------- tray
static void AddTray() {
    NOTIFYICONDATAW n = { sizeof(n) };
    n.hWnd = g_ctl; n.uID = 1;
    n.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    n.uCallbackMessage = WM_TRAY;
    n.hIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    lstrcpynW(n.szTip, L"LiteWallpapers", 128);
    Shell_NotifyIconW(NIM_ADD, &n);
}

static void RemoveTray() {
    NOTIFYICONDATAW n = { sizeof(n) };
    n.hWnd = g_ctl; n.uID = 1;
    Shell_NotifyIconW(NIM_DELETE, &n);
}

// ---------------------------------------------------------------- settings window
static void ShowSettings();

static void SetVideo(const wchar_t* path) {
    lstrcpynW(g_s.video, path, 1024);
    SaveSettings();
    if (g_hVideo) SetWindowTextW(g_hVideo, g_s.video);
    g_retry = 0;
    BuildWalls();
    if (!g_s.video[0]) RefreshDesktopWallpaper();
}

static void ChooseVideo(HWND owner) {
    wchar_t file[1024] = { 0 };
    OPENFILENAMEW ofn = { sizeof(ofn) };
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = L"Video files\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm\0All files\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = L"Choose a video for your wallpaper";
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (GetOpenFileNameW(&ofn)) SetVideo(file);
}

static BOOL CALLBACK SetFontProc(HWND h, LPARAM) {
    SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
    return TRUE;
}

static HWND Ctl(HWND parent, const wchar_t* cls, const wchar_t* txt, DWORD style, int x, int y, int w, int h, int id, DWORD ex = 0) {
    return CreateWindowExW(ex, cls, txt, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h),
                           parent, (HMENU)(INT_PTR)id, g_inst, NULL);
}

static void Head(HWND p, const wchar_t* text, int y) {
    HWND h = Ctl(p, L"STATIC", text, SS_LEFT, 16, y, 408, 18, 0);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
    Ctl(p, L"STATIC", L"", SS_ETCHEDHORZ, 16, y + 20, 408, 1, 0);
}

static HWND Check(HWND p, const wchar_t* text, int y, int id, DWORD on) {
    HWND h = Ctl(p, L"BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP, 16, y, 408, 20, id);
    SendMessageW(h, BM_SETCHECK, on ? BST_CHECKED : BST_UNCHECKED, 0);
    return h;
}

static bool IsOn(HWND p, int id) { return SendDlgItemMessageW(p, id, BM_GETCHECK, 0, 0) == BST_CHECKED; }

static LRESULT CALLBACK SettingsProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE: {
        g_set = h;
        int y = 12;
        Head(h, L"Wallpaper", y);
        g_hVideo = Ctl(h, L"EDIT", g_s.video, ES_AUTOHSCROLL | ES_READONLY, 16, 40, 312, 24, ID_VIDEO, WS_EX_CLIENTEDGE);
        Ctl(h, L"BUTTON", L"Browse\u2026", BS_PUSHBUTTON | WS_TABSTOP, 336, 40, 88, 24, ID_BROWSE);
        Ctl(h, L"STATIC", L"Scaling", SS_LEFT, 16, 80, 60, 20, 0);
        g_hScale = Ctl(h, L"COMBOBOX", L"", CBS_DROPDOWNLIST | WS_TABSTOP | WS_VSCROLL, 80, 76, 150, 120, ID_SCALE);
        SendMessageW(g_hScale, CB_ADDSTRING, 0, (LPARAM)L"Fill (crop to fit)");
        SendMessageW(g_hScale, CB_ADDSTRING, 0, (LPARAM)L"Fit (black bars)");
        SendMessageW(g_hScale, CB_ADDSTRING, 0, (LPARAM)L"Stretch");
        SendMessageW(g_hScale, CB_SETCURSEL, g_s.scale, 0);
        Check(h, L"Show on all monitors", 108, ID_ALLMON, g_s.allMon);
        Head(h, L"Audio and startup", 140);
        Check(h, L"Mute audio", 168, ID_MUTE, g_s.mute);
        Ctl(h, L"STATIC", L"Volume", SS_LEFT, 16, 200, 60, 20, 0);
        g_hVolume = Ctl(h, L"msctls_trackbar32", L"", TBS_HORZ | TBS_NOTICKS | WS_TABSTOP, 80, 194, 344, 30, ID_VOLUME);
        SendMessageW(g_hVolume, TBM_SETRANGE, TRUE, MAKELONG(0, 100));
        SendMessageW(g_hVolume, TBM_SETPOS, TRUE, g_s.volume);
        EnableWindow(g_hVolume, !g_s.mute);
        Check(h, L"Start LiteWallpapers with Windows", 230, ID_AUTOSTART, GetAutostart());
        Head(h, L"Power saving", 262);
        Check(h, L"Pause when running on battery", 290, ID_PBATT, g_s.pBatt);
        Check(h, L"Pause when Battery Saver is on", 314, ID_PSAVER, g_s.pSaver);
        Check(h, L"Pause when a game or fullscreen app is running", 338, ID_PFULL, g_s.pFull);
        Check(h, L"Pause when a window covers the desktop", 362, ID_PCOVER, g_s.pCover);
        Ctl(h, L"STATIC", L"Playback also pauses while the PC is locked.", SS_LEFT, 16, 392, 408, 18, 0);
        g_hPauseBtn = Ctl(h, L"BUTTON", L"Pause wallpaper", BS_PUSHBUTTON | WS_TABSTOP, 16, 420, 150, 28, ID_PAUSEBTN);
        Ctl(h, L"BUTTON", L"Close", BS_DEFPUSHBUTTON | WS_TABSTOP, 336, 420, 88, 28, ID_CLOSE);
        EnumChildWindows(h, SetFontProc, 0);
        // bold headers keep their own font (set after the generic pass)
        for (HWND c = GetWindow(h, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
            wchar_t t[64]; GetWindowTextW(c, t, 64);
            if (!lstrcmpW(t, L"Wallpaper") || !lstrcmpW(t, L"Audio and startup") || !lstrcmpW(t, L"Power saving"))
                SendMessageW(c, WM_SETFONT, (WPARAM)g_fontBold, TRUE);
        }
        DragAcceptFiles(h, TRUE);
        UpdatePause();
        return 0;
    }
    case WM_DROPFILES: {
        wchar_t f[1024];
        if (DragQueryFileW((HDROP)wp, 0, f, 1024)) SetVideo(f);
        DragFinish((HDROP)wp);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        switch (id) {
        case ID_BROWSE: ChooseVideo(h); break;
        case ID_SCALE:
            if (code == CBN_SELCHANGE) {
                g_s.scale = (DWORD)SendMessageW(g_hScale, CB_GETCURSEL, 0, 0);
                for (int i = 0; i < g_nWalls; i++) ApplyScaling(g_walls[i]);
                SaveSettings();
            }
            break;
        case ID_ALLMON:
            g_s.allMon = IsOn(h, id); SaveSettings(); g_retry = 0; BuildWalls(); break;
        case ID_MUTE:
            g_s.mute = IsOn(h, id); EnableWindow(g_hVolume, !g_s.mute); ApplyAudio(); SaveSettings(); break;
        case ID_AUTOSTART: SetAutostart(IsOn(h, id)); break;
        case ID_PBATT:  g_s.pBatt  = IsOn(h, id); SaveSettings(); UpdatePause(); break;
        case ID_PSAVER: g_s.pSaver = IsOn(h, id); SaveSettings(); UpdatePause(); break;
        case ID_PFULL:  g_s.pFull  = IsOn(h, id); SaveSettings(); UpdatePause(); break;
        case ID_PCOVER: g_s.pCover = IsOn(h, id); SaveSettings(); UpdatePause(); break;
        case ID_PAUSEBTN: g_userPaused = !g_userPaused; UpdatePause(); break;
        case ID_CLOSE: DestroyWindow(h); break;
        }
        return 0;
    }
    case WM_HSCROLL:
        if ((HWND)lp == g_hVolume) {
            g_s.volume = (DWORD)SendMessageW(g_hVolume, TBM_GETPOS, 0, 0);
            ApplyAudio();
            if (LOWORD(wp) == TB_ENDTRACK) SaveSettings();
        }
        return 0;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        SaveSettings();
        g_set = g_hVideo = g_hVolume = g_hScale = g_hPauseBtn = NULL;
        return 0;
    }
    return DefWindowProcW(h, m, wp, lp);
}

static void ShowSettings() {
    if (g_set) {
        ShowWindow(g_set, SW_RESTORE);
        SetForegroundWindow(g_set);
        return;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r = { 0, 0, S(440), S(464) };
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_APPWINDOW);
    int W = r.right - r.left, H = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - W) / 2, y = (GetSystemMetrics(SM_CYSCREEN) - H) / 2;
    HWND h = CreateWindowExW(WS_EX_APPWINDOW, L"LWSettings", L"LiteWallpapers", style, x, y, W, H,
                             NULL, NULL, g_inst, NULL);
    if (!h) return;
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
}

// ---------------------------------------------------------------- controller window
static LRESULT CALLBACK CtlProc(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_CREATE:
        g_ctl = h;
        WTSRegisterSessionNotification(h, NOTIFY_FOR_THIS_SESSION);
        AddTray();
        SetTimer(h, TIMER_POLL, 2000, NULL);
        return 0;
    case WM_TIMER:
        if (wp == TIMER_POLL) UpdatePause();
        else if (wp == TIMER_REBUILD) { KillTimer(h, TIMER_REBUILD); BuildWalls(); }
        return 0;
    case WM_PLAYER: {
        int gen = (int)(lp >> 4), idx = (int)(lp & 15);
        if (gen != g_gen || idx >= g_nWalls) return 0;
        Wall& w = g_walls[idx];
        if (!w.player) return 0;
        int ev = (int)(wp & 0xFFFF);
        bool fail = (wp & 0x10000) != 0;
        if (ev == MFP_EVENT_TYPE_MEDIAITEM_SET) {
            if (fail) {
                if (idx == 0) Balloon(APP_NAME, L"This video format is not supported. Try an MP4 (H.264) file.");
                return 0;
            }
            w.itemSet = true;
            ApplyScaling(w);
            w.player->SetMute(g_s.mute ? TRUE : FALSE);
            w.player->SetVolume(g_s.volume / 100.0f);
            w.player->Play();
            w.paused = false;
            UpdatePause();
        } else if (ev == MFP_EVENT_TYPE_PLAYBACK_ENDED) {
            PROPVARIANT pv; ZeroMemory(&pv, sizeof(pv));
            pv.vt = VT_I8; pv.hVal.QuadPart = 0;
            w.player->SetPosition(MFP_POSITIONTYPE_100NS, &pv);
            if (!w.paused) w.player->Play();
        } else if (ev == MFP_EVENT_TYPE_ERROR) {
            if (idx == 0) Balloon(APP_NAME, L"Playback error. Try a different video file.");
        }
        return 0;
    }
    case WM_TRAY:
        if (LOWORD(lp) == WM_LBUTTONUP) ShowSettings();
        else if (LOWORD(lp) == WM_RBUTTONUP) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, CMD_SETTINGS, L"Settings\u2026");
            AppendMenuW(menu, MF_STRING, CMD_CHOOSE, L"Choose video\u2026");
            AppendMenuW(menu, MF_STRING, CMD_PAUSE, g_userPaused ? L"Resume wallpaper" : L"Pause wallpaper");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, CMD_EXIT, L"Exit");
            SetMenuDefaultItem(menu, CMD_SETTINGS, FALSE);
            POINT p; GetCursorPos(&p);
            SetForegroundWindow(h);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RIGHTALIGN | TPM_BOTTOMALIGN, p.x, p.y, 0, h, NULL);
            PostMessageW(h, WM_NULL, 0, 0);
            DestroyMenu(menu);
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case CMD_SETTINGS: ShowSettings(); break;
        case CMD_CHOOSE:   ChooseVideo(g_set); break;
        case CMD_PAUSE:    g_userPaused = !g_userPaused; UpdatePause(); break;
        case CMD_EXIT:     DestroyWindow(h); break;
        }
        return 0;
    case WM_WTSSESSION_CHANGE:
        if (wp == WTS_SESSION_LOCK) { g_locked = true; UpdatePause(); }
        else if (wp == WTS_SESSION_UNLOCK) { g_locked = false; UpdatePause(); }
        return 0;
    case WM_POWERBROADCAST:
        UpdatePause();
        return TRUE;
    case WM_DISPLAYCHANGE:
        SetTimer(h, TIMER_REBUILD, 1500, NULL);
        return 0;
    case WM_DESTROY:
        KillTimer(h, TIMER_POLL);
        WTSUnRegisterSessionNotification(h);
        RemoveTray();
        if (g_set) DestroyWindow(g_set);
        DestroyWalls();
        RefreshDesktopWallpaper();
        PostQuitMessage(0);
        return 0;
    }
    if (g_msgTaskbar && m == g_msgTaskbar) {      // explorer restarted
        AddTray();
        g_retry = 0;
        SetTimer(h, TIMER_REBUILD, 2000, NULL);
        return 0;
    }
    if (g_msgShow && m == g_msgShow) { ShowSettings(); return 0; }
    return DefWindowProcW(h, m, wp, lp);
}

// ---------------------------------------------------------------- entry point
int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, PWSTR, int) {
    g_inst = hi;

    typedef BOOL(WINAPI * SetCtxFn)(HANDLE);
    SetCtxFn setCtx = (SetCtxFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext");
    if (setCtx) setCtx((HANDLE)-4);      // per-monitor v2
    else SetProcessDPIAware();

    HANDLE mtx = CreateMutexW(NULL, FALSE, L"Local\\LiteWallpapers.Singleton");
    DWORD err = GetLastError();
    g_msgShow = RegisterWindowMessageW(L"LiteWallpapers.Show");
    if (err == ERROR_ALREADY_EXISTS) {
        PostMessageW(HWND_BROADCAST, g_msgShow, 0, 0);
        return 0;
    }
    g_msgTaskbar = RegisterWindowMessageW(L"TaskbarCreated");

    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    MFStartup(MF_VERSION);
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);

    HDC dc = GetDC(NULL);
    g_dpi = GetDeviceCaps(dc, LOGPIXELSX);
    ReleaseDC(NULL, dc);
    g_font = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    g_fontBold = CreateFontW(-MulDiv(9, g_dpi, 72), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");

    LoadSettings();

    HICON icon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    WNDCLASSW wc = { 0 };
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.lpfnWndProc = CtlProc;     wc.lpszClassName = L"LWCtl";      RegisterClassW(&wc);
    wc.lpfnWndProc = WallProc;    wc.lpszClassName = L"LWWall";     wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); RegisterClassW(&wc);
    wc.lpfnWndProc = SettingsProc; wc.lpszClassName = L"LWSettings"; wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1); wc.hIcon = icon; RegisterClassW(&wc);

    g_ctl = CreateWindowExW(0, L"LWCtl", APP_NAME, WS_POPUP, 0, 0, 0, 0, NULL, NULL, hi, NULL);
    if (!g_ctl) return 1;

    bool autostart = wcsstr(GetCommandLineW(), L"--autostart") != NULL;
    BuildWalls();
    if (!autostart || !g_s.video[0]) ShowSettings();

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (g_set && IsDialogMessageW(g_set, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    MFShutdown();
    CoUninitialize();
    if (mtx) CloseHandle(mtx);
    return 0;
}
