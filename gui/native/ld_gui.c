// The few Windows calls the Lingual window needs. The background program does everything else.
#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

// Must match ld_win.c.
#define MAGIC 0x4C444354
typedef struct { volatile LONG seq; uint32_t len; volatile float level; uint32_t live; char text[131072]; } Share;

static wchar_t *to_w(const uint8_t *s, size_t n) {
    int k = MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, NULL, 0);
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, w, k);
    return w;
}
static uint64_t put_w(const wchar_t *w, uint8_t *out, size_t cap) {
    int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, (char *)out, (int)cap, NULL, NULL);
    return k > 0 ? (uint64_t)k - 1 : 0;
}
static HWND background(void) { return FindWindowW(L"LocaldictMain", NULL); }

static BOOL CALLBACK find_open(HWND h, LPARAM lp) {
    wchar_t t[64], c[64];
    GetWindowTextW(h, t, 64); GetClassNameW(h, c, 64);
    if ((wcscmp(t, L"Lingual") && wcscmp(t, L"Localdict")) || // its name until 0.3
         !wcscmp(c, L"LocaldictMain") || !IsWindowVisible(h)) return TRUE;
    DWORD pid = 0, k = MAX_PATH;
    wchar_t p[MAX_PATH] = L"";
    GetWindowThreadProcessId(h, &pid);
    HANDLE ph = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (ph) { QueryFullProcessImageNameW(ph, 0, p, &k); CloseHandle(ph); }
    if (!wcsstr(p, L"LingualWindow") && !wcsstr(p, L"LocaldictWindow")) return TRUE;
    *(HWND *)lp = h;
    return FALSE;
}
static HANDLE g_version; // which version a window belongs to, kept on the window itself

// 0: go ahead. 1: a window was already open and is now in front. An older version's window is closed instead.
int32_t lg_init(uint32_t version) {
    g_version = (HANDLE)(uintptr_t)version;
    for (int i = 0; i < 50; i++) {
        HANDLE mu = CreateMutexW(NULL, FALSE, L"Local\\LocaldictWindow");
        if (GetLastError() != ERROR_ALREADY_EXISTS) return 0;
        CloseHandle(mu);
        HWND o = NULL;
        EnumWindows(find_open, (LPARAM)&o);
        if (!o || GetPropW(o, L"LocaldictVersion") == g_version) break;
        if (i % 10 == 0) PostMessageW(o, WM_CLOSE, 0, 0);
        Sleep(100);
    }
    HWND h = NULL;
    EnumWindows(find_open, (LPARAM)&h);
    if (!h) return 1;
    if (IsIconic(h)) ShowWindow(h, SW_RESTORE);
    SetForegroundWindow(h);
    return 1;
}
// ---------------------------------------------------------------- the window's own shape and buttons

uint32_t blood_win_set_titlebar(void *hwnd, float height_pt, uint32_t flags, const float *rects, uint32_t rect_count); // Blood's ui package
#define BAR_PT 40.0f

static HWND g_win;
static WNDPROC g_proc;
static int g_hot;         // the window button under the pointer: 1 minimise, 2 maximise, 3 close
static bool g_round;      // Windows 10 doesn't round windows, so we do
static bool g_see_through; // the corners can be transparent; otherwise they are cut off
static uint32_t g_seen_look = ~0u;
static int g_sizes, g_seen_sizes; // counts size changes, so the page is laid out again after one

static bool full(HWND h) { return IsZoomed(h) || !(GetWindowLongPtrW(h, GWL_STYLE) & WS_THICKFRAME); }

static void shape(HWND h) {
    if (!g_round) return;
    MARGINS none = {0, 0, 0, 0}; // Windows 10's shadow is square and would show behind the corners
    DwmExtendFrameIntoClientArea(h, &none);
    if (g_see_through) return;
    RECT r;
    GetWindowRect(h, &r);
    int d = (int)lroundf(24.0f * (float)GetDpiForWindow(h) / 96.0f);
    SetWindowRgn(h, full(h) ? NULL : CreateRoundRectRgn(0, 0, r.right - r.left + 1, r.bottom - r.top + 1, d, d), TRUE);
}
static LRESULT CALLBACK frame_proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_NCMOUSEMOVE) g_hot = w == HTMINBUTTON ? 1 : w == HTMAXBUTTON ? 2 : w == HTCLOSE ? 3 : 0;
    if (m == WM_NCMOUSELEAVE || m == WM_MOUSEMOVE) g_hot = 0;
    if (m == WM_SIZE) g_sizes++;
    LRESULT r = CallWindowProcW(g_proc, h, m, w, l);
    if (m == WM_SIZE || m == WM_ACTIVATE || m == WM_NCACTIVATE || m == WM_DPICHANGED || m == WM_SETTINGCHANGE || m == WM_DWMCOMPOSITIONCHANGED) shape(h);
    return r;
}
static BOOL CALLBACK find_mine(HWND h, LPARAM lp) {
    wchar_t c[64];
    GetClassNameW(h, c, 64);
    if (wcscmp(c, L"BloodUiWindowClass")) return TRUE;
    *(HWND *)lp = h;
    return FALSE;
}
// Takes over the title bar once the window exists. Cheap to call again.
void lg_frame(void) {
    if (g_win) return;
    EnumThreadWindows(GetCurrentThreadId(), find_mine, (LPARAM)&g_win);
    if (!g_win) return;
    OSVERSIONINFOW v = {.dwOSVersionInfoSize = sizeof v};
    LONG (WINAPI *ver)(OSVERSIONINFOW *) = (void *)GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion");
    if (ver) ver(&v);
    g_round = v.dwBuildNumber < 22000;
    g_see_through = GetWindowLongPtrW(g_win, GWL_EXSTYLE) & WS_EX_NOREDIRECTIONBITMAP;
    SetPropW(g_win, L"LocaldictVersion", g_version);
    blood_win_set_titlebar(g_win, BAR_PT, 1, NULL, 0); // 1: we draw the buttons, Windows still handles them
    g_proc = (WNDPROC)SetWindowLongPtrW(g_win, GWLP_WNDPROC, (LONG_PTR)frame_proc);
    shape(g_win);
}
static uint32_t look_now(void) {
    if (!g_win) return 0;
    bool f = full(g_win);
    return (g_round && !f ? 1u : 0) | (f ? 2u : 0) | (GetForegroundWindow() == g_win ? 4u : 0) | (uint32_t)g_hot << 4;
}
// How to draw the frame: 1 round the corners, 2 fills the screen, 4 in front, and the button under the pointer times 16.
uint32_t lg_look(void) { g_seen_sizes = g_sizes; return g_seen_look = look_now(); }

// ---------------------------------------------------------------- the background program

static Share *g_share;
static LONG g_seen = -1;
static int g_was_running = -1, g_was_light = -1;
int32_t lg_light(void);

// Copies the background program's status text. 0: it isn't running, or was busy writing.
uint64_t lg_status(uint8_t *out, size_t cap, float *level, uint32_t *live) {
    *level = 0; *live = 0;
    if (!background()) return 0;
    Share *s = g_share;
    if (!s) {
        HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\LocaldictStatus");
        if (!h) return 0;
        s = g_share = MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(Share));
        CloseHandle(h);
        if (!s) return 0;
    }
    *level = s->level; *live = s->live;
    for (int i = 0; i < 100; i++) {
        LONG a = s->seq;
        uint32_t n = s->len;
        if (!(a & 1) && n <= sizeof s->text && n <= cap) {
            memcpy(out, s->text, n);
            MemoryBarrier();
            if (s->seq == a) { g_seen = a; return n; }
        }
        YieldProcessor();
    }
    return 0;
}
int32_t lg_running(void) { return background() != NULL; }
// Whether there is anything new to show, so the window can sit still otherwise.
int32_t lg_changed(void) {
    static ULONGLONG at;
    if (look_now() != g_seen_look || g_sizes != g_seen_sizes) return 1;
    if (g_share && (g_share->live || g_share->seq != g_seen)) return 1;
    ULONGLONG t = GetTickCount64();
    if (t - at < 500) return 0;
    at = t;
    int r = lg_running(), l = lg_light();
    if (r == g_was_running && l == g_was_light) return 0;
    g_was_running = r; g_was_light = l;
    return 1;
}
int32_t lg_send(const uint8_t *s, size_t n) {
    HWND h = background();
    if (!h) return 0;
    COPYDATASTRUCT c = {MAGIC, (DWORD)n, (void *)s};
    DWORD_PTR r = 0;
    SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 2000, &r);
    return r != 0;
}
void lg_copy(const uint8_t *s, size_t n) {
    wchar_t *w = to_w(s, n);
    if (!w) return;
    size_t b = (wcslen(w) + 1) * sizeof *w;
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, b);
    if (g) { memcpy(GlobalLock(g), w, b); GlobalUnlock(g); }
    free(w);
    for (int i = 0; g && i < 10; i++) {
        if (OpenClipboard(NULL)) {
            EmptyClipboard();
            if (SetClipboardData(CF_UNICODETEXT, g)) g = NULL;
            CloseClipboard();
            break;
        }
        Sleep(10);
    }
    if (g) GlobalFree(g);
}
void lg_open(const uint8_t *s, size_t n) {
    wchar_t *w = to_w(s, n);
    DWORD a = GetFileAttributesW(w);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ShellExecuteW(NULL, L"open", L"notepad.exe", w, NULL, SW_SHOWNORMAL);
    else ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}
static void own_dir(wchar_t *d) {
    GetModuleFileNameW(NULL, d, MAX_PATH);
    wchar_t *s = wcsrchr(d, L'\\');
    if (s) *s = 0;
}
int32_t lg_start(void) {
    wchar_t d[MAX_PATH], p[MAX_PATH + 32];
    own_dir(d);
    swprintf(p, MAX_PATH + 32, L"%ls\\Lingual.exe", d);
    return (INT_PTR)ShellExecuteW(NULL, L"open", p, NULL, d, SW_SHOWNORMAL) > 32;
}
// what: 0 exe folder, 1 roaming app data, 4 local time. Same numbers as ld_info.
uint64_t lg_info(uint32_t what, uint8_t *out, size_t cap) {
    wchar_t w[1024] = L"";
    if (what == 0) own_dir(w);
    else if (what == 1) GetEnvironmentVariableW(L"APPDATA", w, 1024);
    else {
        SYSTEMTIME t; GetLocalTime(&t);
        swprintf(w, 1024, L"%04d-%02d-%02dT%02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    }
    return put_w(w, out, cap);
}
// Whether Windows is set to light apps.
int32_t lg_light(void) {
    DWORD v = 1, k = sizeof v;
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &v, &k);
    return v != 0;
}
