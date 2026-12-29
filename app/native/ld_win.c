// Lingual: everything that talks to Windows. No product logic lives here; Blood drives it.
//
// Threads: UI (window, keyboard hook, tray, overlay, clipboard), capture (WASAPI),
// engine (transcribe.dll), download. Each posts events that Blood reads with ld_next_event.
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef COBJMACROS
#define COBJMACROS
#endif
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <winhttp.h>
#include <bcrypt.h>
#include <uiautomation.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "transcribe/vad.h"

#define RATE 16000
#define MAGIC ((ULONG_PTR)0x4C444354) // marks keys we inject, so our own hook ignores them
// The program was called Localdict until 0.3. The names Windows knows it by (this one, the mutex, the shared
// memory) stay the same, so a new version still finds an old one and takes its place.
#define APP_CLASS L"LocaldictMain"

enum {
    EV_NONE = 0, EV_KEY_DOWN, EV_KEY_UP, EV_CANCEL, EV_MENU, EV_TEXT, EV_MODEL,
    EV_DL_PROGRESS, EV_DL_DONE, EV_PASTED, EV_MIC_ERROR, EV_COMMAND, EV_CAPTURED, EV_SEEN
};

// ---------------------------------------------------------------- strings

static wchar_t *to_w(const uint8_t *s, size_t n) {
    int k = n ? MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, NULL, 0) : 0;
    wchar_t *w = calloc((size_t)k + 1, sizeof *w);
    if (w && k) MultiByteToWideChar(CP_UTF8, 0, (const char *)s, (int)n, w, k);
    return w;
}
static char *to_u8(const wchar_t *w) {
    int k = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = calloc((size_t)(k > 0 ? k : 1), 1);
    if (s && k > 0) WideCharToMultiByte(CP_UTF8, 0, w, -1, s, k, NULL, NULL);
    return s;
}
static char *dup_n(const uint8_t *s, size_t n) {
    char *d = malloc(n + 1);
    if (d) { memcpy(d, s, n); d[n] = 0; }
    return d;
}
static uint64_t put_u8(const char *s, uint8_t *out, size_t cap) {
    size_t n = s ? strlen(s) : 0;
    if (n > cap) { n = cap; while (n && ((uint8_t)s[n] & 0xC0) == 0x80) n--; }
    if (n) memcpy(out, s, n);
    return n;
}
static uint64_t put_w(const wchar_t *w, uint8_t *out, size_t cap) {
    char *s = to_u8(w);
    uint64_t n = put_u8(s, out, cap);
    free(s);
    return n;
}
static int64_t now_ms(void) {
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return c.QuadPart / (f.QuadPart / 1000);
}

// ---------------------------------------------------------------- event queue

typedef struct Ev { struct Ev *next; int kind; int64_t a; char *s; } Ev;
static SRWLOCK g_evl = SRWLOCK_INIT;
static CONDITION_VARIABLE g_evc = CONDITION_VARIABLE_INIT;
static Ev *g_head, *g_tail;

static void post(int kind, int64_t a, const char *s) {
    Ev *e = calloc(1, sizeof *e);
    if (!e) return;
    e->kind = kind; e->a = a; e->s = s ? _strdup(s) : NULL;
    AcquireSRWLockExclusive(&g_evl);
    if (g_tail) g_tail->next = e; else g_head = e;
    g_tail = e;
    ReleaseSRWLockExclusive(&g_evl);
    WakeConditionVariable(&g_evc);
}

int32_t ld_next_event(uint32_t timeout_ms, int64_t *a, uint8_t *out, size_t cap, uint64_t *len) {
    *a = 0; *len = 0;
    int64_t until = now_ms() + timeout_ms;
    AcquireSRWLockExclusive(&g_evl);
    while (!g_head) {
        int64_t left = until - now_ms();
        if (left <= 0) { ReleaseSRWLockExclusive(&g_evl); return EV_NONE; }
        SleepConditionVariableSRW(&g_evc, &g_evl, (DWORD)left, 0);
    }
    Ev *e = g_head;
    g_head = e->next;
    if (!g_head) g_tail = NULL;
    ReleaseSRWLockExclusive(&g_evl);
    int kind = e->kind;
    *a = e->a;
    *len = put_u8(e->s, out, cap);
    free(e->s); free(e);
    return kind;
}

// ---------------------------------------------------------------- status for the window (a separate program)
// Shared memory: the writer makes seq odd while it changes the text, so a reader can tell a torn copy.

typedef struct { volatile LONG seq; uint32_t len; volatile float level; uint32_t live; char text[131072]; } Share;
static Share *g_share;
static SRWLOCK g_share_lock = SRWLOCK_INIT;

static void share_open(void) {
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, sizeof(Share), L"Local\\LocaldictStatus");
    if (h) g_share = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Share));
}
void ld_status(const uint8_t *s, size_t n) {
    if (!g_share || n > sizeof g_share->text) return;
    AcquireSRWLockExclusive(&g_share_lock);
    InterlockedIncrement(&g_share->seq);
    memcpy(g_share->text, s, n);
    g_share->len = (uint32_t)n;
    InterlockedIncrement(&g_share->seq);
    ReleaseSRWLockExclusive(&g_share_lock);
}

// ---------------------------------------------------------------- capture (WASAPI)

static const GUID k_CLSID_Enum = {0xBCDE0395, 0xE52F, 0x467C, {0x8E, 0x3D, 0xC4, 0x57, 0x92, 0x91, 0x69, 0x2E}};
static const GUID k_IID_Enum = {0xA95664D2, 0x9614, 0x4F35, {0xA7, 0x46, 0xDE, 0x8D, 0xB6, 0x36, 0x17, 0xE6}};
static const GUID k_IID_Client = {0x1CB9AD4C, 0xDBFA, 0x4C32, {0xB1, 0x78, 0xC2, 0xF5, 0x68, 0xA7, 0x03, 0xB2}};
static const GUID k_IID_Capture = {0xC8ADBD64, 0xE71E, 0x48A0, {0xA4, 0xDE, 0x18, 0x5C, 0x39, 0x5C, 0xD3, 0x17}};
static const PROPERTYKEY k_FriendlyName = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

#define PREROLL (RATE / 4) // 250 ms kept from before the key press while the mic stays open
#define MAX_SAMPLES ((size_t)RATE * 60 * 30)

static SRWLOCK g_cap_lock = SRWLOCK_INIT;
static HANDLE g_cap_wake, g_cap_stopped;
static float *g_pcm; static size_t g_pcm_n, g_pcm_cap;
static float g_ring[PREROLL]; static size_t g_ring_n, g_ring_at;
static volatile LONG g_rec, g_stop_req;      // recording now / stop asked for
static volatile LONG g_tail_ms, g_keep_ms;
static volatile LONG g_quit;
static wchar_t *g_mic_want;
static volatile float g_level;
static int64_t g_first_sample_ms, g_rec_asked_ms;
static SRWLOCK g_last_lock = SRWLOCK_INIT;
static float *g_last; static size_t g_last_n; // audio of the last finished job, for ld_save_wav

static void pcm_add(const float *x, size_t n) {
    if (g_pcm_n + n > MAX_SAMPLES) return;
    if (g_pcm_n + n > g_pcm_cap) {
        size_t c = g_pcm_cap ? g_pcm_cap * 2 : (size_t)RATE * 30;
        while (c < g_pcm_n + n) c *= 2;
        float *p = realloc(g_pcm, c * sizeof *p);
        if (!p) return;
        g_pcm = p; g_pcm_cap = c;
    }
    if (x) memcpy(g_pcm + g_pcm_n, x, n * sizeof *x);
    else memset(g_pcm + g_pcm_n, 0, n * sizeof *x);
    g_pcm_n += n;
}
static void ring_add(const float *x, size_t n) {
    for (size_t i = 0; i < n; i++) {
        g_ring[g_ring_at] = x ? x[i] : 0;
        g_ring_at = (g_ring_at + 1) % PREROLL;
        if (g_ring_n < PREROLL) g_ring_n++;
    }
}

static wchar_t *device_name(IMMDevice *d) {
    IPropertyStore *ps = NULL;
    PROPVARIANT v;
    wchar_t *r = NULL;
    memset(&v, 0, sizeof v);
    if (SUCCEEDED(IMMDevice_OpenPropertyStore(d, STGM_READ, &ps))) {
        if (SUCCEEDED(IPropertyStore_GetValue(ps, &k_FriendlyName, &v)) && v.vt == VT_LPWSTR && v.pwszVal)
            r = _wcsdup(v.pwszVal);
        if (v.vt == VT_LPWSTR) CoTaskMemFree(v.pwszVal);
        IPropertyStore_Release(ps);
    }
    return r;
}
static bool contains_ci(const wchar_t *hay, const wchar_t *needle) {
    size_t n = wcslen(needle);
    for (; *hay; hay++) if (_wcsnicmp(hay, needle, n) == 0) return true;
    return n == 0;
}

typedef struct { IAudioClient *client; IAudioCaptureClient *cap; HANDLE ev; wchar_t *id; bool on; } Mic;

static void mic_close(Mic *m) {
    if (m->on) IAudioClient_Stop(m->client);
    if (m->cap) IAudioCaptureClient_Release(m->cap);
    if (m->client) IAudioClient_Release(m->client);
    if (m->ev) CloseHandle(m->ev);
    free(m->id);
    memset(m, 0, sizeof *m);
}
// The microphone the settings name, or the Windows default.
static HRESULT mic_find(IMMDevice **dev, wchar_t **id) {
    IMMDeviceEnumerator *en = NULL;
    *dev = NULL; *id = NULL;
    HRESULT hr = CoCreateInstance(&k_CLSID_Enum, NULL, CLSCTX_ALL, &k_IID_Enum, (void **)&en);
    if (FAILED(hr)) return hr;
    AcquireSRWLockShared(&g_cap_lock);
    wchar_t *want = g_mic_want && *g_mic_want ? _wcsdup(g_mic_want) : NULL;
    ReleaseSRWLockShared(&g_cap_lock);
    if (want) {
        IMMDeviceCollection *col = NULL;
        UINT n = 0;
        if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &col))) {
            IMMDeviceCollection_GetCount(col, &n);
            for (UINT i = 0; i < n && !*dev; i++) {
                IMMDevice *d = NULL;
                if (FAILED(IMMDeviceCollection_Item(col, i, &d))) continue;
                wchar_t *name = device_name(d);
                if (name && contains_ci(name, want)) *dev = d; else IMMDevice_Release(d);
                free(name);
            }
            IMMDeviceCollection_Release(col);
        }
        free(want);
    }
    if (!*dev) hr = IMMDeviceEnumerator_GetDefaultAudioEndpoint(en, eCapture, eConsole, dev);
    IMMDeviceEnumerator_Release(en);
    LPWSTR w = NULL;
    if (*dev && SUCCEEDED(IMMDevice_GetId(*dev, &w))) { *id = _wcsdup(w); CoTaskMemFree(w); }
    return *dev ? S_OK : hr;
}
// Sets the stream up without starting it: nothing is heard, Windows shows no microphone icon,
// and starting it later takes milliseconds.
static HRESULT mic_ready(Mic *m) {
    IMMDevice *dev;
    wchar_t *id;
    HRESULT hr = mic_find(&dev, &id);
    if (FAILED(hr)) { mic_close(m); free(id); return hr; }
    if (m->client && m->id && id && !wcscmp(m->id, id)) { IMMDevice_Release(dev); free(id); return S_OK; }
    mic_close(m);
    m->id = id;
    hr = IMMDevice_Activate(dev, &k_IID_Client, CLSCTX_ALL, NULL, (void **)&m->client);
    IMMDevice_Release(dev);
    if (FAILED(hr)) { mic_close(m); return hr; }
    // Windows converts to what the engine wants: 16 kHz mono float.
    WAVEFORMATEX wf = {0};
    wf.wFormatTag = 3; // WAVE_FORMAT_IEEE_FLOAT
    wf.nChannels = 1; wf.nSamplesPerSec = RATE; wf.wBitsPerSample = 32;
    wf.nBlockAlign = 4; wf.nAvgBytesPerSec = RATE * 4;
    hr = IAudioClient_Initialize(m->client, AUDCLNT_SHAREMODE_SHARED,
                                 0x00040000 /*EVENTCALLBACK*/ | 0x80000000 /*AUTOCONVERTPCM*/ | 0x08000000 /*SRC_DEFAULT_QUALITY*/,
                                 2000000, 0, &wf, NULL);
    if (SUCCEEDED(hr)) {
        m->ev = CreateEventW(NULL, FALSE, FALSE, NULL);
        hr = IAudioClient_SetEventHandle(m->client, m->ev);
    }
    if (SUCCEEDED(hr)) hr = IAudioClient_GetService(m->client, &k_IID_Capture, (void **)&m->cap);
    if (FAILED(hr)) mic_close(m);
    return hr;
}
static HRESULT mic_start(Mic *m) {
    HRESULT hr = mic_ready(m);
    if (FAILED(hr)) return hr;
    hr = IAudioClient_Start(m->client);
    if (FAILED(hr)) { // the prepared stream went stale, for example after sleep: build a new one
        mic_close(m);
        hr = mic_ready(m);
        if (SUCCEEDED(hr)) hr = IAudioClient_Start(m->client);
        if (FAILED(hr)) mic_close(m);
    }
    m->on = SUCCEEDED(hr);
    return hr;
}
static void mic_rest(Mic *m) {
    if (g_share) { g_share->level = 0; g_share->live = 0; }
    if (!m->on) return;
    IAudioClient_Stop(m->client);
    IAudioClient_Reset(m->client);
    m->on = false;
}
static HRESULT mic_drain(Mic *m) {
    for (;;) {
        BYTE *p = NULL; UINT32 n = 0; DWORD fl = 0;
        HRESULT hr = IAudioCaptureClient_GetBuffer(m->cap, &p, &n, &fl, NULL, NULL);
        if (FAILED(hr)) return hr;
        if (hr == AUDCLNT_S_BUFFER_EMPTY || n == 0) return S_OK;
        const float *x = (fl & AUDCLNT_BUFFERFLAGS_SILENT) ? NULL : (const float *)p;
        float pk = 0;
        for (UINT32 i = 0; x && i < n; i++) { float v = fabsf(x[i]); if (v > pk) pk = v; }
        if (pk > g_level) g_level = pk;
        if (g_share) { g_share->level = g_rec ? pk : 0; g_share->live = g_rec && g_first_sample_ms; }
        AcquireSRWLockExclusive(&g_cap_lock);
        if (g_rec) {
            if (!g_first_sample_ms) g_first_sample_ms = now_ms();
            pcm_add(x, n);
        } else ring_add(x, n);
        ReleaseSRWLockExclusive(&g_cap_lock);
        IAudioCaptureClient_ReleaseBuffer(m->cap, n);
    }
}
static const char *mic_reason(HRESULT hr) {
    if (hr == HRESULT_FROM_WIN32(ERROR_NOT_FOUND)) return "No microphone found";
    if (hr == E_ACCESSDENIED) return "Microphone access is off in Windows privacy settings";
    if (hr == (HRESULT)0x8889000A) return "Another app is using the microphone exclusively";
    if (hr == (HRESULT)0x88890004) return "The microphone was unplugged";
    return "Couldn't open the microphone";
}
static DWORD WINAPI capture_thread(LPVOID arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    Mic m = {0};
    int64_t idle_since = 0, stop_at = 0;
    while (!g_quit) {
        if (!m.on) {
            if (!g_rec) {
                if (g_stop_req) { g_stop_req = 0; SetEvent(g_cap_stopped); }
                mic_ready(&m); // also follows a changed default or setting; an error here waits for the key press
                WaitForSingleObject(g_cap_wake, INFINITE);
                if (g_quit || !g_rec) continue;
            }
            HRESULT hr = mic_start(&m);
            if (FAILED(hr)) {
                g_rec = 0; g_stop_req = 0;
                SetEvent(g_cap_stopped);
                post(EV_MIC_ERROR, (int64_t)(uint32_t)hr, mic_reason(hr));
                continue;
            }
            stop_at = 0; idle_since = 0;
        }
        HANDLE hs[2] = {m.ev, g_cap_wake};
        WaitForMultipleObjects(2, hs, FALSE, 50);
        HRESULT hr = mic_drain(&m);
        int64_t t = now_ms();
        if (FAILED(hr)) {
            bool was = g_rec != 0 && !g_stop_req;
            mic_close(&m);
            g_rec = 0; g_stop_req = 0;
            SetEvent(g_cap_stopped);
            if (was) post(EV_MIC_ERROR, (int64_t)(uint32_t)hr, mic_reason(hr));
            continue;
        }
        if (g_stop_req) {
            if (!stop_at) stop_at = t + g_tail_ms;
            if (t >= stop_at || !g_rec) {
                AcquireSRWLockExclusive(&g_cap_lock);
                g_rec = 0; g_ring_n = 0; g_ring_at = 0;
                ReleaseSRWLockExclusive(&g_cap_lock);
                g_stop_req = 0; stop_at = 0; g_level = 0;
                idle_since = t;
                SetEvent(g_cap_stopped);
            }
        }
        if (!g_rec) {
            if (!idle_since) idle_since = t;
            if (t - idle_since >= g_keep_ms) { mic_rest(&m); idle_since = 0; g_ring_n = 0; }
        } else idle_since = 0;
    }
    mic_close(&m);
    CoUninitialize();
    return 0;
}
void ld_mic_config(const uint8_t *name, size_t n, uint32_t keep_open_ms, uint32_t tail_ms) {
    wchar_t *w = to_w(name, n);
    AcquireSRWLockExclusive(&g_cap_lock);
    free(g_mic_want); g_mic_want = w;
    ReleaseSRWLockExclusive(&g_cap_lock);
    g_keep_ms = (LONG)keep_open_ms; g_tail_ms = (LONG)tail_ms;
    if (g_cap_wake) SetEvent(g_cap_wake);
}
void ld_rec_start(void) {
    AcquireSRWLockExclusive(&g_cap_lock);
    g_pcm_n = 0; g_first_sample_ms = 0; g_rec_asked_ms = now_ms(); g_level = 0;
    if (g_ring_n) { // the mic was still open: take the moment before the press too
        size_t from = g_ring_n == PREROLL ? g_ring_at : 0;
        for (size_t i = 0; i < g_ring_n; i++) pcm_add(&g_ring[(from + i) % PREROLL], 1);
        g_ring_n = 0; g_ring_at = 0;
    }
    g_rec = 1; g_stop_req = 0;
    ReleaseSRWLockExclusive(&g_cap_lock);
    ResetEvent(g_cap_stopped);
    SetEvent(g_cap_wake);
}
// Stops and returns how many milliseconds were captured. *opened_ms is how long the mic took to deliver sound.
uint64_t ld_rec_stop(uint64_t *opened_ms) {
    if (g_rec) {
        g_stop_req = 1;
        SetEvent(g_cap_wake);
        WaitForSingleObject(g_cap_stopped, 3000);
        g_rec = 0;
    }
    *opened_ms = g_first_sample_ms ? (uint64_t)(g_first_sample_ms - g_rec_asked_ms) : 0;
    return (uint64_t)g_pcm_n * 1000 / RATE;
}
uint64_t ld_list_mics(uint8_t *out, size_t cap) {
    size_t at = 0;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator *en = NULL;
    if (FAILED(CoCreateInstance(&k_CLSID_Enum, NULL, CLSCTX_ALL, &k_IID_Enum, (void **)&en))) return 0;
    IMMDeviceCollection *col = NULL;
    UINT n = 0;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eCapture, DEVICE_STATE_ACTIVE, &col))) {
        IMMDeviceCollection_GetCount(col, &n);
        for (UINT i = 0; i < n; i++) {
            IMMDevice *d = NULL;
            if (FAILED(IMMDeviceCollection_Item(col, i, &d))) continue;
            wchar_t *w = device_name(d);
            if (w) {
                char *s = to_u8(w);
                size_t k = strlen(s);
                if (at + k + 1 <= cap) { memcpy(out + at, s, k); at += k; out[at++] = '\n'; }
                free(s); free(w);
            }
            IMMDevice_Release(d);
        }
        IMMDeviceCollection_Release(col);
    }
    IMMDeviceEnumerator_Release(en);
    return at;
}
static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
// Loads a PCM16 or float WAV as if it had been spoken. Returns its length in ms, 0 when unreadable.
uint64_t ld_load_wav(const uint8_t *path, size_t n) {
    wchar_t *w = to_w(path, n);
    FILE *f = _wfopen(w, L"rb");
    free(w);
    if (!f) return 0;
    uint8_t h[12], c[8], fmt[16] = {0};
    uint64_t ms = 0;
    if (fread(h, 1, 12, f) == 12 && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVE", 4)) {
        while (fread(c, 1, 8, f) == 8) {
            uint32_t sz = rd32(c + 4);
            if (!memcmp(c, "fmt ", 4) && sz >= 16) {
                if (fread(fmt, 1, 16, f) != 16) break;
                fseek(f, (long)(sz - 16 + (sz & 1)), SEEK_CUR);
            } else if (!memcmp(c, "data", 4)) {
                int ch = fmt[2] | fmt[3] << 8, bits = fmt[14] | fmt[15] << 8, sr = (int)rd32(fmt + 4);
                int bytes = bits / 8 * ch;
                if (ch < 1 || sr < 8000 || (bits != 16 && bits != 32)) break;
                if (sz > 1u << 30) sz = 1u << 30;
                uint8_t *d = malloc(sz ? sz : 1);
                size_t got = d ? fread(d, 1, sz, f) : 0, fr = got / (size_t)bytes;
                g_pcm_n = 0;
                size_t outn = (size_t)((uint64_t)fr * RATE / (uint64_t)sr);
                for (size_t i = 0; i < outn; i++) {
                    double pos = (double)i * sr / RATE;
                    size_t a = (size_t)pos, b = a + 1 < fr ? a + 1 : a;
                    float v[2] = {0, 0};
                    for (int k = 0; k < 2; k++) for (int j = 0; j < ch; j++) {
                        const uint8_t *q = d + (k ? b : a) * (size_t)bytes + (size_t)(j * bits / 8);
                        float x;
                        if (bits == 16) x = (float)(int16_t)(q[0] | q[1] << 8) / 32768.0f; else memcpy(&x, q, 4);
                        v[k] += x / (float)ch;
                    }
                    float y = v[0] + (v[1] - v[0]) * (float)(pos - (double)a);
                    pcm_add(&y, 1);
                }
                free(d);
                ms = (uint64_t)g_pcm_n * 1000 / RATE;
                break;
            } else fseek(f, (long)(sz + (sz & 1)), SEEK_CUR);
        }
    }
    fclose(f);
    return ms;
}
// Writes the last recording, so speech is never lost when a transcription fails.
int32_t ld_save_wav(const uint8_t *path, size_t n) {
    wchar_t *w = to_w(path, n);
    FILE *f = _wfopen(w, L"wb");
    free(w);
    if (!f) return 0;
    AcquireSRWLockShared(&g_last_lock);
    uint32_t bytes = (uint32_t)(g_last_n * 2), v;
    uint16_t s;
    fwrite("RIFF", 1, 4, f); v = 36 + bytes; fwrite(&v, 4, 1, f); fwrite("WAVEfmt ", 1, 8, f);
    v = 16; fwrite(&v, 4, 1, f); s = 1; fwrite(&s, 2, 1, f); fwrite(&s, 2, 1, f);
    v = RATE; fwrite(&v, 4, 1, f); v = RATE * 2; fwrite(&v, 4, 1, f);
    s = 2; fwrite(&s, 2, 1, f); s = 16; fwrite(&s, 2, 1, f);
    fwrite("data", 1, 4, f); fwrite(&bytes, 4, 1, f);
    for (size_t i = 0; i < g_last_n; i++) {
        float x = g_last[i] > 1 ? 1 : g_last[i] < -1 ? -1 : g_last[i];
        int16_t y = (int16_t)(x * 32767);
        fwrite(&y, 2, 1, f);
    }
    ReleaseSRWLockShared(&g_last_lock);
    return fclose(f) == 0;
}

// ---------------------------------------------------------------- engine (transcribe.dll)

#define FN(name) static __typeof__(&name) p_##name;
#define ENGINE_FNS(X) \
    X(transcribe_init_backends) X(transcribe_status_string) X(transcribe_model_load_params_init) \
    X(transcribe_model_load_file) X(transcribe_model_free) X(transcribe_model_backend) X(transcribe_model_device) \
    X(transcribe_device_info_init) X(transcribe_device_get_info) X(transcribe_device_count) X(transcribe_device_get) \
    X(transcribe_session_init) X(transcribe_session_free) X(transcribe_run_params_init) X(transcribe_run) \
    X(transcribe_full_text) X(transcribe_detected_language) X(transcribe_set_abort_callback) X(transcribe_model_supports) \
    X(transcribe_vad_session_init) X(transcribe_vad_session_free) X(transcribe_vad_params_init) X(transcribe_vad_run) \
    X(transcribe_vad_result_init) X(transcribe_vad_get_result) X(transcribe_vad_segment_init) X(transcribe_vad_get_segment)
ENGINE_FNS(FN)

typedef struct Job { struct Job *next; int kind; char *path, *lang, *vocab; int cpu, translate; float *pcm; size_t n; } Job;
enum { JOB_LOAD = 1, JOB_RUN, JOB_UNLOAD };
static SRWLOCK g_jl = SRWLOCK_INIT;
static CONDITION_VARIABLE g_jc = CONDITION_VARIABLE_INIT;
static Job *g_jobs, *g_jobs_tail;
static volatile LONG g_abort;
static struct transcribe_model *g_model, *g_vad_model;
static struct transcribe_session *g_sess;
static struct transcribe_vad_session *g_vad;
static wchar_t g_dir[MAX_PATH]; // folder of the exe

static void job_push(Job *j) {
    AcquireSRWLockExclusive(&g_jl);
    if (g_jobs_tail) g_jobs_tail->next = j; else g_jobs = j;
    g_jobs_tail = j;
    ReleaseSRWLockExclusive(&g_jl);
    WakeConditionVariable(&g_jc);
}
static bool aborted(void *u) { (void)u; return g_abort != 0; }

static const char *engine_open(void) {
    static bool tried; static const char *err;
    if (tried) return err;
    tried = true;
    wchar_t p[MAX_PATH + 40];
    swprintf(p, MAX_PATH + 40, L"%ls\\engine\\transcribe.dll", g_dir);
    if (GetFileAttributesW(p) == INVALID_FILE_ATTRIBUTES)
        return err = "The engine folder is missing. Keep it next to Lingual.exe";
    HMODULE h = LoadLibraryExW(p, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
    if (!h) return err = "Install the Microsoft Visual C++ Redistributable (x64), then restart Lingual";
#define GET(name) p_##name = (__typeof__(p_##name))(void *)GetProcAddress(h, #name); if (!p_##name) return err = "The engine version doesn't match";
    ENGINE_FNS(GET)
    swprintf(p, MAX_PATH + 40, L"%ls\\engine", g_dir);
    char *d = to_u8(p);
    transcribe_status st = p_transcribe_init_backends(d);
    free(d);
    if (st != TRANSCRIBE_OK) return err = "The engine found no usable processor";
    swprintf(p, MAX_PATH + 40, L"%ls\\engine\\silero-vad.bin", g_dir);
    char *v = to_u8(p);
    struct transcribe_model_load_params lp;
    p_transcribe_model_load_params_init(&lp);
    lp.backend = TRANSCRIBE_BACKEND_CPU;
    if (p_transcribe_model_load_file(v, &lp, &g_vad_model) == TRANSCRIBE_OK)
        p_transcribe_vad_session_init(g_vad_model, NULL, &g_vad);
    free(v);
    return NULL;
}
static void model_drop(void) {
    if (g_sess) p_transcribe_session_free(g_sess);
    if (g_model) p_transcribe_model_free(g_model);
    g_sess = NULL; g_model = NULL;
}
static void job_load(Job *j) {
    const char *e = engine_open();
    if (e) { post(EV_MODEL, 1, e); return; }
    model_drop();
    transcribe_status st = TRANSCRIBE_ERR_BACKEND;
    bool fell_back = false;
    for (int pass = j->cpu ? 1 : 0; pass < 2; pass++) {
        struct transcribe_model_load_params lp;
        p_transcribe_model_load_params_init(&lp);
        lp.backend = pass ? TRANSCRIBE_BACKEND_CPU : TRANSCRIBE_BACKEND_AUTO;
        st = p_transcribe_model_load_file(j->path, &lp, &g_model);
        if (st == TRANSCRIBE_OK) st = p_transcribe_session_init(g_model, NULL, &g_sess);
        if (st == TRANSCRIBE_OK) break;
        model_drop();
        fell_back = pass == 0;
    }
    if (st != TRANSCRIBE_OK) { post(EV_MODEL, 2, p_transcribe_status_string(st)); return; }
    p_transcribe_set_abort_callback(g_sess, aborted, NULL);
    // One silent second now compiles GPU shaders, so the first dictation isn't the slow one.
    float *z = calloc(RATE, sizeof *z);
    struct transcribe_run_params rp;
    p_transcribe_run_params_init(&rp);
    int64_t t = now_ms();
    if (z) p_transcribe_run(g_sess, z, RATE, &rp);
    free(z);
    struct transcribe_device_info di;
    p_transcribe_device_info_init(&di);
    char msg[512];
    transcribe_device_t d = p_transcribe_model_device(g_model);
    if (d) p_transcribe_device_get_info(d, &di);
    snprintf(msg, sizeof msg, "%s%s (%s, warm-up %d ms)", fell_back ? "GPU failed, using " : "",
             di.description ? di.description : "CPU", p_transcribe_model_backend(g_model), (int)(now_ms() - t));
    post(EV_MODEL, 0, msg);
}
// Keeps speech plus 250 ms around it. Returns the new length, 0 when nobody spoke.
static size_t keep_speech(const float *pcm, size_t total, float **out) {
    const int pad = RATE / 4;
    *out = NULL;
    if (!g_vad) {
        *out = malloc(total * sizeof(float) + 4);
        if (*out) memcpy(*out, pcm, total * sizeof(float));
        return *out ? total : 0;
    }
    struct transcribe_vad_params vp;
    p_transcribe_vad_params_init(&vp);
    vp.threshold = 0.4; vp.min_speech_ms = 120;
    if (p_transcribe_vad_run(g_vad, pcm, (int)total, &vp) != TRANSCRIBE_OK) return 0;
    struct transcribe_vad_result r;
    p_transcribe_vad_result_init(&r);
    p_transcribe_vad_get_result(g_vad, &r);
    if (!r.n_segments) return 0;
    float *o = malloc(total * sizeof *o);
    if (!o) return 0;
    size_t n = 0, done = 0;
    for (int i = 0; i < r.n_segments; i++) {
        struct transcribe_vad_segment s;
        p_transcribe_vad_segment_init(&s);
        p_transcribe_vad_get_segment(g_vad, i, &s);
        size_t a = s.start_sample > pad ? (size_t)(s.start_sample - pad) : 0;
        size_t b = (size_t)s.end_sample + (size_t)pad;
        if (a < done) a = done;
        if (b > total) b = total;
        if (b <= a) continue;
        memcpy(o + n, pcm + a, (b - a) * sizeof *o);
        n += b - a; done = b;
    }
    *out = o;
    return n;
}
// EV_TEXT codes: 0 text, 1 no speech, 2 silent mic, 3 cancelled, 4 failed, 5 no model.
static void job_run(Job *j) {
    if (!g_sess) { post(EV_TEXT, 5, "No model is loaded"); return; }
    float pk = 0;
    for (size_t i = 0; i < j->n; i++) { float v = fabsf(j->pcm[i]); if (v > pk) pk = v; }
    if (pk < 1e-5f) { post(EV_TEXT, 2, "The microphone sent only silence"); return; }
    float *x;
    size_t n = keep_speech(j->pcm, j->n, &x);
    if (!n) { free(x); post(EV_TEXT, 1, "No speech heard"); return; }
    struct transcribe_run_params rp;
    p_transcribe_run_params_init(&rp);
    if (j->lang && *j->lang) rp.language = j->lang;
    if (j->translate) { rp.task = TRANSCRIBE_TASK_TRANSLATE; rp.target_language = "en"; }
    const char *voc[128];
    int nv = 0;
    if (j->vocab && *j->vocab && p_transcribe_model_supports(g_model, TRANSCRIBE_FEATURE_VOCABULARY)) {
        for (char *p = strtok(j->vocab, "\n"); p && nv < 128; p = strtok(NULL, "\n")) voc[nv++] = p;
        rp.vocabulary = voc; rp.n_vocabulary = nv;
    }
    transcribe_status st = p_transcribe_run(g_sess, x, (int)n, &rp);
    free(x);
    if (g_abort || st == TRANSCRIBE_ERR_ABORTED) { post(EV_TEXT, 3, ""); return; }
    if (st != TRANSCRIBE_OK && st != TRANSCRIBE_ERR_OUTPUT_TRUNCATED && st != TRANSCRIBE_ERR_OUTPUT_REPETITION) {
        post(EV_TEXT, 4, p_transcribe_status_string(st));
        return;
    }
    // First line: language. The rest: the transcript.
    const char *l = p_transcribe_detected_language(g_sess), *t = p_transcribe_full_text(g_sess);
    size_t k = strlen(t ? t : "") + 40;
    char *m = malloc(k);
    if (!m) return;
    snprintf(m, k, "%.16s\n%s", l && *l ? l : (j->lang ? j->lang : ""), t ? t : "");
    post(EV_TEXT, 0, m);
    free(m);
}
static DWORD WINAPI engine_thread(LPVOID arg) {
    (void)arg;
    while (!g_quit) {
        AcquireSRWLockExclusive(&g_jl);
        while (!g_jobs && !g_quit) SleepConditionVariableSRW(&g_jc, &g_jl, 500, 0);
        Job *j = g_jobs;
        if (j) { g_jobs = j->next; if (!g_jobs) g_jobs_tail = NULL; }
        ReleaseSRWLockExclusive(&g_jl);
        if (!j) break;
        if (j->kind == JOB_LOAD) job_load(j);
        else if (j->kind == JOB_RUN) {
            job_run(j);
            AcquireSRWLockExclusive(&g_last_lock);
            free(g_last); g_last = j->pcm; g_last_n = j->n; j->pcm = NULL;
            ReleaseSRWLockExclusive(&g_last_lock);
        }
        else if (j->kind == JOB_UNLOAD && p_transcribe_model_free) model_drop();
        free(j->path); free(j->lang); free(j->vocab); free(j);
    }
    return 0;
}
void ld_model_load(const uint8_t *path, size_t n, int32_t cpu_only) {
    Job *j = calloc(1, sizeof *j);
    j->kind = JOB_LOAD; j->path = dup_n(path, n); j->cpu = cpu_only;
    job_push(j);
}
void ld_model_unload(void) {
    Job *j = calloc(1, sizeof *j);
    j->kind = JOB_UNLOAD;
    job_push(j);
}
void ld_transcribe(const uint8_t *lang, size_t ln, const uint8_t *vocab, size_t vn, int32_t translate) {
    Job *j = calloc(1, sizeof *j);
    j->kind = JOB_RUN; j->lang = dup_n(lang, ln); j->vocab = dup_n(vocab, vn); j->translate = translate;
    j->n = g_pcm_n;
    j->pcm = malloc(g_pcm_n * sizeof(float) + 4); // its own copy: the next dictation can start right away
    if (j->pcm) memcpy(j->pcm, g_pcm, g_pcm_n * sizeof(float)); else j->n = 0;
    g_abort = 0;
    job_push(j);
}
void ld_abort(void) { g_abort = 1; }

// ---------------------------------------------------------------- download

typedef struct { wchar_t *url, *dest; char *sha; } Dl;
static volatile LONG g_dl_stop, g_dl_busy;

static bool sha256_file(const wchar_t *path, char hex[65]) {
    BCRYPT_ALG_HANDLE a = NULL; BCRYPT_HASH_HANDLE h = NULL;
    bool ok = false;
    FILE *f = _wfopen(path, L"rb");
    uint8_t *b = malloc(1 << 20), d[32];
    if (f && b && BCryptOpenAlgorithmProvider(&a, BCRYPT_SHA256_ALGORITHM, NULL, 0) == 0 && BCryptCreateHash(a, &h, NULL, 0, NULL, 0, 0) == 0) {
        size_t n;
        while ((n = fread(b, 1, 1 << 20, f)) > 0) BCryptHashData(h, b, (ULONG)n, 0);
        ok = BCryptFinishHash(h, d, 32, 0) == 0;
        for (int i = 0; ok && i < 32; i++) snprintf(hex + i * 2, 3, "%02x", d[i]);
    }
    if (h) BCryptDestroyHash(h);
    if (a) BCryptCloseAlgorithmProvider(a, 0);
    if (f) fclose(f);
    free(b);
    return ok;
}
static const char *dl_run(Dl *d) {
    wchar_t part[MAX_PATH * 2], host[256] = {0}, path[2048] = {0};
    swprintf(part, MAX_PATH * 2, L"%ls.part", d->dest);
    URL_COMPONENTS u = {0};
    u.dwStructSize = sizeof u;
    u.lpszHostName = host; u.dwHostNameLength = 255;
    u.lpszUrlPath = path; u.dwUrlPathLength = 2047;
    if (!WinHttpCrackUrl(d->url, 0, 0, &u)) return "Bad download address";
    const char *err = NULL;
    int damaged = 0;
    for (int attempt = 0; attempt < 6 && !g_dl_stop; attempt++) {
        err = "Download failed. Check your connection";
        if (attempt) Sleep(1000u << attempt);
        FILE *f = _wfopen(part, L"ab");
        if (!f) return "Can't write to the models folder";
        _fseeki64(f, 0, SEEK_END);
        int64_t have = _ftelli64(f), total = 0;
        HINTERNET s = WinHttpOpen(L"Lingual/0.4", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, NULL, NULL, 0);
        if (s) WinHttpSetTimeouts(s, 10000, 10000, 12000, 12000); // a frozen connection is retried, resuming where it stopped
        HINTERNET c = s ? WinHttpConnect(s, host, u.nPort, 0) : NULL;
        HINTERNET r = c ? WinHttpOpenRequest(c, L"GET", path, NULL, NULL, NULL, u.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
        wchar_t range[64] = L"";
        if (have) swprintf(range, 64, L"Range: bytes=%lld-", (long long)have);
        bool whole = false;
        if (r && WinHttpSendRequest(r, have ? range : NULL, have ? (DWORD)-1 : 0, NULL, 0, 0, 0) && WinHttpReceiveResponse(r, NULL)) {
            DWORD code = 0, k = sizeof code;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, NULL, &code, &k, NULL);
            wchar_t cl[32] = L"";
            k = sizeof cl;
            WinHttpQueryHeaders(r, WINHTTP_QUERY_CONTENT_LENGTH, NULL, cl, &k, NULL);
            total = _wtoi64(cl);
            if (code == 416) whole = true; // nothing left to fetch: the hash decides
            else if (code == 200 || code == 206) {
                if (code == 200 && have) { fclose(f); f = _wfopen(part, L"wb"); have = 0; }
                total += have;
                uint8_t *b = malloc(1 << 16);
                int last = -1;
                for (;;) {
                    DWORD n = 0;
                    if (!f || !b || g_dl_stop || !WinHttpReadData(r, b, 1 << 16, &n)) break;
                    if (!n) { whole = total == 0 || have >= total; break; }
                    if (fwrite(b, 1, n, f) != n) { err = "The disk is full"; break; }
                    have += n;
                    int pc = total ? (int)(have * 100 / total) : 0;
                    if (pc != last) { last = pc; post(EV_DL_PROGRESS, pc, NULL); }
                }
                free(b);
            }
        }
        if (r) WinHttpCloseHandle(r);
        if (c) WinHttpCloseHandle(c);
        if (s) WinHttpCloseHandle(s);
        if (f) fclose(f);
        if (whole) {
            char hex[65] = "";
            if (!sha256_file(part, hex) || (d->sha[0] && _stricmp(hex, d->sha))) {
                DeleteFileW(part);
                err = "The downloaded file was damaged";
                if (damaged++) return err; // one fresh try, not six
                continue;
            }
            return MoveFileExW(part, d->dest, MOVEFILE_REPLACE_EXISTING) ? NULL : "Can't write to the models folder";
        }
    }
    return g_dl_stop ? "Download stopped" : err;
}
static DWORD WINAPI dl_thread(LPVOID arg) {
    Dl *d = arg;
    const char *e = dl_run(d);
    g_dl_busy = 0;
    post(EV_DL_DONE, e ? 1 : 0, e);
    free(d->url); free(d->dest); free(d->sha); free(d);
    return 0;
}
int32_t ld_download(const uint8_t *url, size_t un, const uint8_t *dest, size_t dn, const uint8_t *sha, size_t sn) {
    if (InterlockedExchange(&g_dl_busy, 1)) return 0;
    Dl *d = calloc(1, sizeof *d);
    d->url = to_w(url, un); d->dest = to_w(dest, dn); d->sha = dup_n(sha, sn);
    g_dl_stop = 0;
    CloseHandle(CreateThread(NULL, 0, dl_thread, d, 0, NULL));
    return 1;
}
void ld_download_stop(void) { g_dl_stop = 1; }

// ---------------------------------------------------------------- UI thread: hook, tray, overlay, paste

enum { M_TRAY = WM_APP + 1, M_PASTE, M_OVERLAY, M_TRAYSET, M_QUIT, M_HOOK };
enum { T_ANIM = 1, T_HIDE, T_RESTORE, T_SUBMIT };
static HWND g_wnd, g_ov;
static HHOOK g_hook;
static HANDLE g_ui_ready;
static UINT g_taskbar_msg;

static volatile LONG g_hk_vk, g_hk_mods, g_cancel_vk, g_cancel_on, g_hk_paused;
static bool g_hk_down;
static volatile LONG g_capture; // the next key press becomes the new shortcut
#define MOD_C 1
#define MOD_S 2
#define MOD_A 4
#define MOD_W 8

static bool down(int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; }
static int held_mods(void) {
    return (down(VK_CONTROL) ? MOD_C : 0) | (down(VK_SHIFT) ? MOD_S : 0) | (down(VK_MENU) ? MOD_A : 0) |
           (down(VK_LWIN) || down(VK_RWIN) ? MOD_W : 0);
}
static void key_in(INPUT *in, WORD vk, bool up) {
    memset(in, 0, sizeof *in);
    in->type = INPUT_KEYBOARD;
    in->ki.wVk = vk;
    in->ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in->ki.dwFlags = (up ? KEYEVENTF_KEYUP : 0) | (vk == VK_LWIN || vk == VK_RWIN || vk == VK_RCONTROL || vk == VK_RMENU ? KEYEVENTF_EXTENDEDKEY : 0);
    in->ki.dwExtraInfo = MAGIC;
}
static LRESULT CALLBACK hook_proc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const KBDLLHOOKSTRUCT *k = (const KBDLLHOOKSTRUCT *)lp;
        bool dn = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
        if (g_capture && dn && k->dwExtraInfo != MAGIC) {
            DWORD v = k->vkCode;
            bool mod = v == VK_LCONTROL || v == VK_LSHIFT || v == VK_RSHIFT || v == VK_LMENU || v == VK_LWIN || v == VK_RWIN || v == VK_CONTROL || v == VK_SHIFT || v == VK_MENU;
            if ((v == VK_RCONTROL || v == VK_RMENU) && !held_mods()) mod = false; // alone, these make good push-to-talk keys
            else if (v == VK_RCONTROL || v == VK_RMENU) mod = true;
            if (!mod) {
                g_capture = 0;
                int64_t mods = held_mods();
                post(EV_CAPTURED, (int64_t)v | mods << 16, NULL);
                if (mods & (MOD_A | MOD_W)) { INPUT in[2]; key_in(&in[0], 0xE8, false); key_in(&in[1], 0xE8, true); SendInput(2, in, sizeof *in); }
                return 1;
            }
        }
        if (k->dwExtraInfo != MAGIC && g_hk_vk && !g_hk_paused) {
            if ((LONG)k->vkCode == g_hk_vk) {
                if (dn && g_hk_down) return 1; // auto-repeat
                if (dn && held_mods() == g_hk_mods) {
                    g_hk_down = true;
                    post(EV_KEY_DOWN, now_ms(), NULL);
                    if (g_hk_mods & (MOD_A | MOD_W)) { // stop Alt or Win from opening a menu when released
                        INPUT in[2]; key_in(&in[0], 0xE8, false); key_in(&in[1], 0xE8, true);
                        SendInput(2, in, sizeof *in);
                    }
                    return 1;
                }
                if (!dn && g_hk_down) { g_hk_down = false; post(EV_KEY_UP, now_ms(), NULL); return 1; }
            }
            if (g_cancel_on && (LONG)k->vkCode == g_cancel_vk) {
                if (dn) post(EV_CANCEL, now_ms(), NULL);
                return 1;
            }
        }
    }
    return CallNextHookEx(NULL, code, wp, lp);
}
void ld_hotkey(uint32_t vk, uint32_t mods, uint32_t cancel_vk) { g_hk_vk = (LONG)vk; g_hk_mods = (LONG)mods; g_cancel_vk = (LONG)cancel_vk; }
void ld_cancel_key(int32_t on) { g_cancel_on = on; }
void ld_capture_key(int32_t on) { g_capture = on; }

// ---- paste

typedef struct { UINT fmt; HGLOBAL h; } Saved;
static Saved g_saved[8]; static int g_nsaved;
static wchar_t *g_paste_text;
static int g_paste_submit, g_paste_keep;
static bool g_paste_live, g_paste_read;
static int64_t g_paste_t0;

static HGLOBAL dup_global(HGLOBAL h) {
    SIZE_T n = h ? GlobalSize(h) : 0;
    if (!n || n > (SIZE_T)256 << 20) return NULL;
    HGLOBAL c = GlobalAlloc(GMEM_MOVEABLE, n);
    void *a = GlobalLock(h), *b = c ? GlobalLock(c) : NULL;
    if (a && b) memcpy(b, a, n);
    if (a) GlobalUnlock(h);
    if (b) GlobalUnlock(c);
    if (c && (!a || !b)) { GlobalFree(c); c = NULL; }
    return c;
}
static HGLOBAL text_global(const wchar_t *s) {
    size_t n = (wcslen(s) + 1) * sizeof *s;
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    void *p = h ? GlobalLock(h) : NULL;
    if (p) { memcpy(p, s, n); GlobalUnlock(h); }
    return h;
}
static bool clip_open(void) {
    for (int i = 0; i < 40; i++) { if (OpenClipboard(g_wnd)) return true; Sleep(5); }
    return false;
}
static void clip_save(void) {
    UINT want[] = {CF_UNICODETEXT, CF_HDROP, RegisterClipboardFormatW(L"HTML Format"), RegisterClipboardFormatW(L"Rich Text Format"),
                   RegisterClipboardFormatW(L"PNG"), CF_DIB};
    bool text = IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
    g_nsaved = 0;
    for (int i = 0; i < 6; i++) {
        if (i >= 4 && text) break; // pictures only when that's what was copied
        if (!IsClipboardFormatAvailable(want[i])) continue;
        HGLOBAL c = dup_global(GetClipboardData(want[i]));
        if (c) { g_saved[g_nsaved].fmt = want[i]; g_saved[g_nsaved++].h = c; }
    }
}
static void clip_private(void) { // keep dictations out of clipboard history and cloud sync
    const wchar_t *names[] = {L"ExcludeClipboardContentFromMonitorProcessing", L"CanIncludeInClipboardHistory", L"CanUploadToCloudClipboard"};
    for (int i = 0; i < 3; i++) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, 4);
        if (h && !SetClipboardData(RegisterClipboardFormatW(names[i]), h)) GlobalFree(h);
    }
}
static void clip_restore(void) {
    KillTimer(g_wnd, T_RESTORE);
    if (!g_paste_live) return;
    g_paste_live = false;
    // Someone copied something newer meanwhile: leave it alone.
    if (GetClipboardOwner() == g_wnd && clip_open()) {
        EmptyClipboard();
        if (g_paste_keep) SetClipboardData(CF_UNICODETEXT, text_global(g_paste_text));
        else {
            for (int i = 0; i < g_nsaved; i++) if (SetClipboardData(g_saved[i].fmt, g_saved[i].h)) g_saved[i].h = NULL;
        }
        CloseClipboard();
    }
    for (int i = 0; i < g_nsaved; i++) if (g_saved[i].h) GlobalFree(g_saved[i].h);
    g_nsaved = 0;
    if (!g_paste_read) post(EV_PASTED, 1, "The app didn't take the text"); 
}
static void release_mods(void) {
    const int vks[] = {VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN, VK_LCONTROL, VK_RCONTROL};
    INPUT in[8]; int n = 0;
    for (int i = 0; i < 8; i++) if (down(vks[i])) key_in(&in[n++], (WORD)vks[i], true);
    if (n) SendInput((UINT)n, in, sizeof *in);
}
static bool target_elevated(void) {
    HWND f = GetForegroundWindow();
    DWORD pid = 0;
    GetWindowThreadProcessId(f, &pid);
    TOKEN_ELEVATION me = {0}, it = {0};
    DWORD k;
    HANDLE t = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &t)) { GetTokenInformation(t, TokenElevation, &me, sizeof me, &k); CloseHandle(t); }
    if (me.TokenIsElevated || !pid) return false;
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return false;
    if (OpenProcessToken(p, TOKEN_QUERY, &t)) { GetTokenInformation(t, TokenElevation, &it, sizeof it, &k); CloseHandle(t); }
    else it.TokenIsElevated = GetLastError() == ERROR_ACCESS_DENIED;
    CloseHandle(p);
    return it.TokenIsElevated != 0;
}
// ---------------------------------------------------------------- reading the window in front
// Windows' accessibility service (UI Automation) gives the text that's on screen, not the whole document.
// Another program answers these calls and may be slow or stuck, so they run on a thread of their own with
// time limits, and nobody ever waits for it.

#define SEE_CAP 24000 // characters
static const GUID k_CLSID_Uia = {0xff48dba4, 0x60ef, 0x4201, {0xaa, 0x87, 0x54, 0x10, 0x3e, 0xef, 0x59, 0x4e}};
static const GUID k_CLSID_Uia8 = {0xe22ad333, 0xb25f, 0x460c, {0x83, 0xd0, 0x05, 0x81, 0x10, 0x73, 0x95, 0xc9}};
static const GUID k_IID_Uia = {0x30cbe57d, 0xd9d0, 0x452a, {0xab, 0x13, 0x7a, 0xc5, 0xac, 0x48, 0x25, 0xee}};
static const GUID k_IID_Uia2 = {0x34723aff, 0x0c9d, 0x49d0, {0x98, 0x96, 0x7a, 0xb5, 0x2d, 0xf8, 0xcd, 0x8a}};
static const GUID k_IID_UiaText = {0x32eba289, 0x3583, 0x42c9, {0x9c, 0x59, 0x3b, 0x6d, 0x9a, 0x1e, 0x9b, 0x6a}};
static HANDLE g_see_wake;
static volatile LONG g_see_busy;
static HWND g_see_wnd;
static int g_see_tries;

typedef struct { wchar_t *s; size_t n; } Seen;
static void see_add(Seen *o, const wchar_t *s, size_t n) {
    if (!s || !n || o->n + 2 >= SEE_CAP) return;
    if (n > SEE_CAP - o->n - 2) n = SEE_CAP - o->n - 2;
    memcpy(o->s + o->n, s, n * sizeof *s);
    o->n += n;
    o->s[o->n++] = L'\n';
    o->s[o->n] = 0;
}
static bool see_ranges(IUIAutomationTextPattern *tp, Seen *o) {
    IUIAutomationTextRangeArray *rs = NULL;
    size_t before = o->n;
    if (FAILED(IUIAutomationTextPattern_GetVisibleRanges(tp, &rs)) || !rs) return false;
    int k = 0;
    IUIAutomationTextRangeArray_get_Length(rs, &k);
    for (int i = 0; i < k && i < 400; i++) {
        IUIAutomationTextRange *r = NULL;
        if (FAILED(IUIAutomationTextRangeArray_GetElement(rs, i, &r)) || !r) continue;
        BSTR b = NULL;
        if (SUCCEEDED(IUIAutomationTextRange_GetText(r, SEE_CAP, &b)) && b) { see_add(o, b, SysStringLen(b)); SysFreeString(b); }
        IUIAutomationTextRange_Release(r);
    }
    IUIAutomationTextRangeArray_Release(rs);
    return o->n > before;
}
static IUIAutomationTextPattern *see_pattern(IUIAutomationElement *e) {
    IUIAutomationTextPattern *tp = NULL;
    if (FAILED(IUIAutomationElement_GetCurrentPatternAs(e, UIA_TextPatternId, &k_IID_UiaText, (void **)&tp))) return NULL;
    return tp;
}
static IUIAutomationCondition *see_is(IUIAutomation *ui, PROPERTYID p, VARTYPE t, LONG v) {
    VARIANT x;
    VariantInit(&x);
    x.vt = t;
    if (t == VT_BOOL) x.boolVal = v ? VARIANT_TRUE : VARIANT_FALSE; else x.lVal = v;
    IUIAutomationCondition *c = NULL;
    IUIAutomation_CreatePropertyCondition(ui, p, x, &c);
    return c;
}
static IUIAutomationCondition *see_both(IUIAutomation *ui, IUIAutomationCondition *a, IUIAutomationCondition *b) {
    IUIAutomationCondition *c = NULL;
    if (a && b) IUIAutomation_CreateAndCondition(ui, a, b, &c);
    if (a) IUIAutomationCondition_Release(a);
    if (b) IUIAutomationCondition_Release(b);
    return c;
}
// One attempt. Returns how the text was read: "document", "labels", "password", or "" for nothing.
static const char *see_once(IUIAutomation *ui, HWND h, Seen *o, bool *caret, int64_t until) {
    *caret = false;
    IUIAutomationElement *f = NULL, *top = NULL;
    const char *how = "";
    if (SUCCEEDED(IUIAutomation_GetFocusedElement(ui, &f)) && f) {
        BOOL secret = FALSE;
        IUIAutomationElement_get_CurrentIsPassword(f, &secret);
        if (secret) { IUIAutomationElement_Release(f); return "password"; }
        IUIAutomationTextPattern *tp = see_pattern(f);
        if (tp) {
            IUIAutomationTextRangeArray *sel = NULL;
            int k = 0;
            if (SUCCEEDED(IUIAutomationTextPattern_GetSelection(tp, &sel)) && sel) { IUIAutomationTextRangeArray_get_Length(sel, &k); IUIAutomationTextRangeArray_Release(sel); }
            *caret = k > 0;
            IUIAutomationTextPattern_Release(tp);
        }
        IUIAutomationElement_Release(f);
    }
    if (now_ms() > until || FAILED(IUIAutomation_ElementFromHandle(ui, h, &top)) || !top) return how;
    // First choice: whatever knows which of its text is visible (web pages, editors, terminals).
    IUIAutomationCondition *c = see_both(ui, see_is(ui, UIA_IsTextPatternAvailablePropertyId, VT_BOOL, 1), see_is(ui, UIA_IsPasswordPropertyId, VT_BOOL, 0));
    IUIAutomationCondition *doc = see_both(ui, see_is(ui, UIA_ControlTypePropertyId, VT_I4, UIA_DocumentControlTypeId), see_is(ui, UIA_IsOffscreenPropertyId, VT_BOOL, 0));
    IUIAutomationCondition *tries[2] = {doc, c};
    for (int t = 0; t < 2 && !*how && now_ms() < until; t++) {
        IUIAutomationElementArray *es = NULL;
        if (!tries[t] || FAILED(IUIAutomationElement_FindAll(top, TreeScope_Subtree, tries[t], &es)) || !es) continue;
        int k = 0;
        IUIAutomationElementArray_get_Length(es, &k);
        for (int i = 0; i < k && i < 12 && now_ms() < until; i++) {
            IUIAutomationElement *e = NULL;
            if (FAILED(IUIAutomationElementArray_GetElement(es, i, &e)) || !e) continue;
            IUIAutomationTextPattern *tp = see_pattern(e);
            if (tp) { if (see_ranges(tp, o)) how = "document"; IUIAutomationTextPattern_Release(tp); }
            IUIAutomationElement_Release(e);
        }
        IUIAutomationElementArray_Release(es);
    }
    if (doc) IUIAutomationCondition_Release(doc);
    if (c) IUIAutomationCondition_Release(c);
    // Otherwise: the names of the visible things, fetched in one go.
    if (o->n < 200 && now_ms() < until) {
        IUIAutomationCacheRequest *cr = NULL;
        IUIAutomationElementArray *es = NULL;
        IUIAutomationCondition *v = see_both(ui, see_is(ui, UIA_IsOffscreenPropertyId, VT_BOOL, 0), see_is(ui, UIA_IsPasswordPropertyId, VT_BOOL, 0));
        if (v && SUCCEEDED(IUIAutomation_CreateCacheRequest(ui, &cr)) && cr) {
            IUIAutomationCacheRequest_AddProperty(cr, UIA_NamePropertyId);
            if (SUCCEEDED(IUIAutomationElement_FindAllBuildCache(top, TreeScope_Descendants, v, cr, &es)) && es) {
                int k = 0;
                size_t before = o->n;
                IUIAutomationElementArray_get_Length(es, &k);
                for (int i = 0; i < k && i < 1500 && now_ms() < until; i++) {
                    IUIAutomationElement *e = NULL;
                    BSTR b = NULL;
                    if (FAILED(IUIAutomationElementArray_GetElement(es, i, &e)) || !e) continue;
                    if (SUCCEEDED(IUIAutomationElement_get_CachedName(e, &b)) && b) { see_add(o, b, SysStringLen(b)); SysFreeString(b); }
                    IUIAutomationElement_Release(e);
                }
                IUIAutomationElementArray_Release(es);
                if (o->n > before && !*how) how = "labels";
            }
            IUIAutomationCacheRequest_Release(cr);
        }
        if (v) IUIAutomationCondition_Release(v);
    }
    IUIAutomationElement_Release(top);
    return how;
}
static DWORD WINAPI see_thread(void *arg) {
    (void)arg;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IUIAutomation *ui = NULL;
    IUIAutomation2 *ui2 = NULL;
    if (FAILED(CoCreateInstance(&k_CLSID_Uia8, NULL, CLSCTX_INPROC_SERVER, &k_IID_Uia, (void **)&ui)))
        CoCreateInstance(&k_CLSID_Uia, NULL, CLSCTX_INPROC_SERVER, &k_IID_Uia, (void **)&ui);
    if (ui && SUCCEEDED(IUIAutomation_QueryInterface(ui, &k_IID_Uia2, (void **)&ui2)) && ui2) {
        IUIAutomation2_put_ConnectionTimeout(ui2, 1000);
        IUIAutomation2_put_TransactionTimeout(ui2, 1500);
        IUIAutomation2_Release(ui2);
    }
    for (;;) {
        WaitForSingleObject(g_see_wake, INFINITE);
        HWND h = g_see_wnd;
        Seen o = {calloc(SEE_CAP + 2, sizeof(wchar_t)), 0};
        const char *how = "";
        bool caret = false;
        int64_t took = 0;
        int tries = 0;
        if (!ui) how = "off";
        // Browsers and apps built on them only start describing themselves after the first question.
        while (ui && o.s && tries < g_see_tries) {
            int64_t t = now_ms();
            o.n = 0; o.s[0] = 0;
            how = see_once(ui, h, &o, &caret, t + 3000);
            took = now_ms() - t;
            tries++;
            if (o.n >= 200 || !strcmp(how, "password") || tries >= g_see_tries) break;
            Sleep(600);
        }
        char *u = to_u8(o.s ? o.s : L""), *msg = malloc(strlen(u) + 96);
        if (msg) {
            sprintf(msg, "%s\t%lld\t%d\t%d\n%s", how, (long long)took, tries, caret, !strcmp(how, "password") ? "" : u);
            post(EV_SEEN, (int64_t)(intptr_t)h, msg);
            SecureZeroMemory(msg, strlen(msg));
        }
        if (o.s) SecureZeroMemory(o.s, SEE_CAP * sizeof(wchar_t));
        free(msg); free(u); free(o.s);
        g_see_busy = 0;
    }
    return 0;
}
// Reads the window in front and posts EV_SEEN. 0 if the last reading hasn't finished, 2 for an administrator's window.
int32_t ld_see(uint32_t tries) {
    if (target_elevated()) return 2;
    if (InterlockedExchange(&g_see_busy, 1)) return 0;
    if (!g_see_wake) {
        g_see_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
        HANDLE t = CreateThread(NULL, 0, see_thread, NULL, 0, NULL);
        if (t) CloseHandle(t);
    }
    g_see_wnd = GetForegroundWindow();
    g_see_tries = (int)tries;
    SetEvent(g_see_wake);
    return 1;
}
// The window in front, as a number that only serves to notice a change.
int64_t ld_front(void) { return (int64_t)(intptr_t)GetForegroundWindow(); }

static void send_enter(void) {
    INPUT in[2]; key_in(&in[0], VK_RETURN, false); key_in(&in[1], VK_RETURN, true);
    SendInput(2, in, sizeof *in);
}
static void type_text(const wchar_t *s) {
    size_t n = wcslen(s), k = 0;
    INPUT *in = calloc(n * 2 + 2, sizeof *in);
    if (!in) return;
    for (size_t i = 0; i < n; i++) {
        if (s[i] == '\r') continue;
        if (s[i] == '\n') { key_in(&in[k++], VK_RETURN, false); key_in(&in[k++], VK_RETURN, true); continue; }
        for (int up = 0; up < 2; up++) {
            in[k].type = INPUT_KEYBOARD; in[k].ki.wScan = s[i];
            in[k].ki.dwFlags = KEYEVENTF_UNICODE | (up ? KEYEVENTF_KEYUP : 0);
            in[k].ki.dwExtraInfo = MAGIC; k++;
        }
    }
    for (size_t at = 0; at < k; at += 200) SendInput((UINT)(k - at < 200 ? k - at : 200), in + at, sizeof *in);
    free(in);
}
typedef struct { wchar_t *text; int method, submit, keep; } Paste;
// EV_PASTED codes: 0 done, 1 not taken, 2 administrator window, 3 clipboard busy.
static void do_paste(Paste *p) {
    clip_restore(); // finish an earlier paste first
    free(g_paste_text);
    g_paste_text = p->text; g_paste_submit = p->submit; g_paste_keep = p->keep;
    g_paste_t0 = now_ms();
    bool copy_only = p->method == 2, elevated = !copy_only && target_elevated();
    if (copy_only || elevated) {
        if (clip_open()) { EmptyClipboard(); SetClipboardData(CF_UNICODETEXT, text_global(g_paste_text)); CloseClipboard(); }
        post(EV_PASTED, elevated ? 2 : 0, NULL);
        return;
    }
    if (p->method == 1) {
        release_mods();
        type_text(g_paste_text);
        if (g_paste_submit) send_enter();
        post(EV_PASTED, 0, NULL);
        return;
    }
    if (!clip_open()) { post(EV_PASTED, 3, NULL); return; }
    clip_save();
    EmptyClipboard();
    // Promise the text instead of putting it there: Windows then tells us the moment the app reads it,
    // so the old clipboard comes back neither too early nor after a guessed delay.
    SetClipboardData(CF_UNICODETEXT, NULL);
    clip_private();
    CloseClipboard();
    g_paste_live = true; g_paste_read = false;
    release_mods();
    INPUT in[4];
    key_in(&in[0], VK_CONTROL, false); key_in(&in[1], 'V', false); key_in(&in[2], 'V', true); key_in(&in[3], VK_CONTROL, true);
    SendInput(4, in, sizeof *in);
    SetTimer(g_wnd, T_RESTORE, 2000, NULL);
}
void ld_paste(const uint8_t *s, size_t n, uint32_t method, int32_t submit, int32_t keep) {
    Paste *p = calloc(1, sizeof *p);
    // Windows text uses CRLF.
    wchar_t *w = to_w(s, n), *o = calloc(wcslen(w) * 2 + 1, sizeof *o);
    size_t k = 0;
    for (wchar_t *c = w; *c; c++) { if (*c == '\n' && (c == w || c[-1] != '\r')) o[k++] = '\r'; o[k++] = *c; }
    free(w);
    p->text = o; p->method = (int)method; p->submit = submit; p->keep = keep;
    PostMessageW(g_wnd, M_PASTE, 0, (LPARAM)p);
}

// ---- overlay: a small pill drawn with per-pixel alpha

enum { OV_HIDE = 0, OV_REC, OV_WORK, OV_MSG, OV_INFO };
static int g_ov_state, g_dpi = 96, g_ov_tick;
static wchar_t *g_ov_text;
static float g_bars[24];
static bool g_ov_on = true, g_ov_top;

static float pill(float x, float y, float w, float h, float r) { // coverage of a rounded box centred on 0,0
    float dx = fabsf(x) - (w / 2 - r), dy = fabsf(y) - (h / 2 - r);
    float ax = dx > 0 ? dx : 0, ay = dy > 0 ? dy : 0, in = dx > dy ? dx : dy;
    float d = sqrtf(ax * ax + ay * ay) + (in < 0 ? in : 0) - r;
    float a = 0.5f - d;
    return a < 0 ? 0 : a > 1 ? 1 : a;
}
static void blend(uint32_t *px, int r, int g, int b, float a) {
    uint32_t p = *px;
    float ia = 1 - a;
    int A = (int)((p >> 24) * ia + 255 * a + 0.5f), R = (int)((p >> 16 & 255) * ia + r * a + 0.5f);
    int G = (int)((p >> 8 & 255) * ia + g * a + 0.5f), B = (int)((p & 255) * ia + b * a + 0.5f);
    *px = (uint32_t)A << 24 | (uint32_t)R << 16 | (uint32_t)G << 8 | (uint32_t)B;
}
static void ov_draw(void) {
    if (!g_ov) return;
    float k = (float)g_dpi / 96;
    HDC scr = GetDC(NULL), dc = CreateCompatibleDC(scr);
    HFONT font = CreateFontW(-(int)(14 * k), 0, 0, 0, FW_MEDIUM, 0, 0, 0, DEFAULT_CHARSET, 0, 0, ANTIALIASED_QUALITY, 0, L"Segoe UI");
    HGDIOBJ of = SelectObject(dc, font);
    const wchar_t *txt = g_ov_state == OV_REC ? NULL : g_ov_text && *g_ov_text ? g_ov_text : L"Transcribing";
    SIZE ts = {0, 0};
    if (txt) GetTextExtentPoint32W(dc, txt, (int)wcslen(txt), &ts);
    int w = txt ? ts.cx + (int)((g_ov_state == OV_MSG ? 36 : 54) * k) : (int)(132 * k), h = (int)(38 * k);
    BITMAPINFO bi = {0};
    bi.bmiHeader.biSize = sizeof bi.bmiHeader; bi.bmiHeader.biWidth = w; bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32;
    uint32_t *px = NULL;
    HBITMAP bm = CreateDIBSection(scr, &bi, DIB_RGB_COLORS, (void **)&px, NULL, 0);
    if (!bm || !px) { DeleteObject(font); DeleteDC(dc); ReleaseDC(NULL, scr); return; }
    HGDIOBJ ob = SelectObject(dc, bm);
    if (txt) { // white on black gives a coverage mask
        SetTextColor(dc, RGB(255, 255, 255)); SetBkMode(dc, TRANSPARENT);
        RECT rc = {(int)((g_ov_state == OV_MSG ? 18 : 38) * k), 0, w, h};
        DrawTextW(dc, txt, -1, &rc, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
        GdiFlush();
    }
    uint8_t *mask = calloc((size_t)(w * h), 1);
    for (int i = 0; i < w * h; i++) { if (mask) mask[i] = (uint8_t)(px[i] >> 8); px[i] = 0; }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) {
        uint32_t *p = &px[y * w + x];
        float cx = (float)x + 0.5f - (float)w / 2, cy = (float)y + 0.5f - (float)h / 2;
        blend(p, 86, 90, 100, pill(cx, cy, (float)w, (float)h, (float)h / 2) * 0.96f);
        blend(p, 24, 25, 30, pill(cx, cy, (float)w - 2 * k, (float)h - 2 * k, (float)h / 2 - k));
        if (g_ov_state == OV_REC) {
            bool live = g_first_sample_ms != 0; // grey until the microphone really delivers
            blend(p, live ? 255 : 120, live ? 84 : 124, live ? 72 : 134, pill((float)x + 0.5f - 20 * k, cy, 10 * k, 10 * k, 5 * k));
            for (int i = 0; i < 18; i++) {
                float bh = (3 + 19 * g_bars[i]) * k;
                float bx = (float)x + 0.5f - (36 + (float)i * 4.6f) * k;
                if (bx > -3 * k && bx < 3 * k) blend(p, 236, 238, 243, pill(bx, cy, 2.4f * k, bh, 1.2f * k));
            }
        } else if (g_ov_state == OV_WORK || g_ov_state == OV_INFO) {
            for (int i = 0; i < 3; i++) {
                float ph = (float)((g_ov_tick * 9 + 360 - i * 60) % 360) / 360, a = 0.35f + 0.65f * (0.5f + 0.5f * cosf(ph * 6.2832f));
                blend(p, 255, 104, 124, a * pill((float)x + 0.5f - (15 + (float)i * 7) * k, cy, 4.6f * k, 4.6f * k, 2.3f * k));
            }
        }
        if (mask && mask[y * w + x]) blend(p, 240, 241, 245, (float)mask[y * w + x] / 255);
    }
    free(mask);
    HWND fg = GetForegroundWindow();
    MONITORINFO mi = {0};
    mi.cbSize = sizeof mi;
    GetMonitorInfoW(MonitorFromWindow(fg, MONITOR_DEFAULTTOPRIMARY), &mi);
    POINT pos = {(mi.rcWork.left + mi.rcWork.right - w) / 2, g_ov_top ? mi.rcWork.top + (int)(14 * k) : mi.rcWork.bottom - h - (int)(18 * k)}, src = {0, 0};
    SIZE sz = {w, h};
    BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_ov, scr, &pos, &sz, dc, &src, 0, &bf, ULW_ALPHA);
    SelectObject(dc, ob); SelectObject(dc, of);
    DeleteObject(bm); DeleteObject(font); DeleteDC(dc); ReleaseDC(NULL, scr);
}
static void ov_set(int state, wchar_t *text) {
    free(g_ov_text);
    g_ov_text = text;
    KillTimer(g_wnd, T_HIDE);
    if (state == OV_REC && g_ov_state != OV_REC) memset(g_bars, 0, sizeof g_bars);
    g_ov_state = (g_ov_on || state == OV_MSG || state == OV_INFO) ? state : OV_HIDE;
    if (g_ov_state == OV_HIDE) { KillTimer(g_wnd, T_ANIM); ShowWindow(g_ov, SW_HIDE); return; }
    HDC s = GetDC(NULL); g_dpi = GetDeviceCaps(s, LOGPIXELSY); ReleaseDC(NULL, s);
    if (g_ov_state == OV_MSG) { KillTimer(g_wnd, T_ANIM); SetTimer(g_wnd, T_HIDE, 3500, NULL); }
    else SetTimer(g_wnd, T_ANIM, 33, NULL);
    ov_draw();
    ShowWindow(g_ov, SW_SHOWNOACTIVATE);
}
void ld_overlay(uint32_t state, const uint8_t *s, size_t n) { PostMessageW(g_wnd, M_OVERLAY, state, (LPARAM)to_w(s, n)); }
void ld_overlay_config(int32_t on, int32_t top) { g_ov_on = on != 0; g_ov_top = top != 0; }

// ---- tray. The menu is described by Blood: "depth\tid\tflags\tlabel" per line; flags: c checked, g greyed, - separator.

static SRWLOCK g_ml = SRWLOCK_INIT;
static char *g_menu;
static NOTIFYICONDATAW g_nid;

// Lingual's mark at its smallest (brand/glyph-16.svg): points along the line, in a box of 100 by 100.
static const float g_mark[][2] = {
    {4.0f, 66.0f}, {11.0f, 65.8f}, {18.3f, 63.7f}, {25.5f, 59.9f}, {32.2f, 54.8f}, {38.1f, 48.4f}, {42.8f, 41.0f},
    {45.9f, 32.8f}, {47.0f, 24.0f}, {46.8f, 19.8f}, {46.1f, 16.3f}, {45.1f, 13.3f}, {43.8f, 11.0f}, {42.1f, 9.2f},
    {40.2f, 8.0f}, {38.2f, 7.2f}, {36.0f, 7.0f}, {32.5f, 7.8f}, {29.6f, 10.0f}, {27.2f, 13.4f}, {25.2f, 18.0f},
    {23.8f, 23.5f}, {22.8f, 29.8f}, {22.2f, 36.7f}, {22.0f, 44.0f}, {22.2f, 54.7f}, {22.8f, 64.2f}, {24.0f, 72.4f},
    {25.8f, 79.2f}, {28.2f, 84.7f}, {31.3f, 88.7f}, {35.2f, 91.2f}, {40.0f, 92.0f}, {44.1f, 91.5f}, {47.6f, 90.2f},
    {50.3f, 88.2f}, {52.5f, 85.5f}, {54.1f, 82.2f}, {55.2f, 78.5f}, {55.8f, 74.4f}, {56.0f, 70.0f}, {56.0f, 67.0f},
    {56.0f, 64.0f}, {56.0f, 61.0f}, {56.0f, 58.0f}, {56.0f, 55.0f}, {56.0f, 52.0f}, {56.0f, 49.0f}, {56.0f, 46.0f},
    {56.2f, 43.8f}, {56.9f, 41.7f}, {57.9f, 39.8f}, {59.2f, 38.2f}, {60.8f, 36.9f}, {62.7f, 35.9f}, {64.8f, 35.2f},
    {67.0f, 35.0f}, {69.2f, 35.2f}, {71.3f, 35.9f}, {73.2f, 36.9f}, {74.8f, 38.2f}, {76.1f, 39.8f}, {77.1f, 41.7f},
    {77.8f, 43.8f}, {78.0f, 46.0f}, {78.0f, 47.5f}, {78.0f, 49.0f}, {78.0f, 50.5f}, {78.0f, 52.0f}, {78.0f, 53.5f},
    {78.0f, 55.0f}, {78.0f, 56.5f}, {78.0f, 58.0f}, {78.2f, 60.1f}, {78.8f, 61.8f}, {80.0f, 63.2f}, {81.8f, 64.2f},
    {84.2f, 65.1f}, {87.3f, 65.6f}, {91.2f, 65.9f}, {96.0f, 66.0f}
};
static float mark_dist(float x, float y) {
    float best = 1e9f;
    for (size_t i = 1; i < sizeof g_mark / sizeof *g_mark; i++) {
        float ax = g_mark[i - 1][0], ay = g_mark[i - 1][1], dx = g_mark[i][0] - ax, dy = g_mark[i][1] - ay;
        float t = ((x - ax) * dx + (y - ay) * dy) / (dx * dx + dy * dy + 1e-6f);
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        best = fminf(best, hypotf(x - ax - t * dx, y - ay - t * dy));
    }
    return best;
}
static HICON make_icon(int state) {
    int n = GetSystemMetrics(SM_CXSMICON);
    if (n < 16) n = 16;
    BITMAPV5HEADER v = {0};
    v.bV5Size = sizeof v; v.bV5Width = n; v.bV5Height = -n; v.bV5Planes = 1; v.bV5BitCount = 32; v.bV5Compression = BI_BITFIELDS;
    v.bV5RedMask = 0xFF0000; v.bV5GreenMask = 0xFF00; v.bV5BlueMask = 0xFF; v.bV5AlphaMask = 0xFF000000;
    uint32_t *px = NULL;
    HDC s = GetDC(NULL);
    HBITMAP c = CreateDIBSection(s, (BITMAPINFO *)&v, DIB_RGB_COLORS, (void **)&px, NULL, 0), m = CreateBitmap(n, n, 1, 1, NULL);
    ReleaseDC(NULL, s);
    // Ready: the red mark. Recording: white on red. Working: amber. No model yet: grey.
    static const int col[4][3] = {{240, 38, 66}, {255, 255, 255}, {242, 166, 40}, {138, 142, 152}};
    float k = (float)n / 16, size = (float)n * (state == 1 ? 0.72f : 1);
    for (int y = 0; px && y < n; y++) for (int x = 0; x < n; x++) {
        float cx = (float)x + 0.5f - (float)n / 2, cy = (float)y + 0.5f - (float)n / 2;
        uint32_t *p = &px[y * n + x];
        *p = 0;
        if (state == 1) blend(p, 229, 18, 46, pill(cx, cy, (float)n, (float)n, 4.5f * k));
        float off = mark_dist(cx / size * 100 + 50, cy / size * 100 + 50) * size / 100;
        blend(p, col[state][0], col[state][1], col[state][2], fmaxf(0, fminf(1, 6.8f * size / 100 - off + 0.5f)));
    }
    ICONINFO ii = {TRUE, 0, 0, m, c};
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(c); DeleteObject(m);
    return ic;
}
void ld_tray(uint32_t state, const uint8_t *tip, size_t tn, const uint8_t *menu, size_t mn) {
    char *m = dup_n(menu, mn);
    AcquireSRWLockExclusive(&g_ml);
    free(g_menu); g_menu = m;
    ReleaseSRWLockExclusive(&g_ml);
    PostMessageW(g_wnd, M_TRAYSET, state & 3, (LPARAM)to_w(tip, tn));
}
static void show_menu(void) {
    HMENU st[4] = {CreatePopupMenu()};
    int depth = 0;
    AcquireSRWLockShared(&g_ml);
    char *m = _strdup(g_menu ? g_menu : "");
    ReleaseSRWLockShared(&g_ml);
    for (char *line = m, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next) *next++ = 0;
        char *id = strchr(line, '\t'); if (!id) continue; *id++ = 0;
        char *fl = strchr(id, '\t'); if (!fl) continue; *fl++ = 0;
        char *lb = strchr(fl, '\t'); if (!lb) continue; *lb++ = 0;
        int d = atoi(line);
        if (d > 3) d = 3;
        if (d < depth) depth = d;
        if (strchr(fl, '-')) { AppendMenuW(st[depth], MF_SEPARATOR, 0, NULL); continue; }
        wchar_t *w = to_w((const uint8_t *)lb, strlen(lb));
        if (strchr(fl, '>')) {
            if (depth < 3) { st[depth + 1] = CreatePopupMenu(); AppendMenuW(st[depth], MF_POPUP, (UINT_PTR)st[depth + 1], w); depth++; }
        } else AppendMenuW(st[depth], MF_STRING | (strchr(fl, 'c') ? MF_CHECKED : 0) | (strchr(fl, 'g') ? MF_GRAYED : 0), (UINT_PTR)atoi(id), w);
        free(w);
    }
    free(m);
    POINT p; GetCursorPos(&p);
    SetForegroundWindow(g_wnd);
    int id = TrackPopupMenu(st[0], TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY, p.x, p.y, 0, g_wnd, NULL);
    PostMessageW(g_wnd, WM_NULL, 0, 0);
    DestroyMenu(st[0]);
    if (id) post(EV_MENU, id, NULL);
}

static LRESULT CALLBACK wnd_proc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_taskbar_msg && msg == g_taskbar_msg) { Shell_NotifyIconW(NIM_ADD, &g_nid); return 0; } // Explorer restarted
    switch (msg) {
    case M_TRAY:
        if (LOWORD(lp) == WM_RBUTTONUP) show_menu();
        if (LOWORD(lp) == WM_LBUTTONUP) post(EV_COMMAND, 0, "window");
        return 0;
    case M_TRAYSET: {
        wchar_t *tip = (wchar_t *)lp;
        HICON old = g_nid.hIcon;
        g_nid.hIcon = make_icon((int)wp);
        lstrcpynW(g_nid.szTip, tip, 127);
        if (!Shell_NotifyIconW(NIM_MODIFY, &g_nid)) Shell_NotifyIconW(NIM_ADD, &g_nid);
        if (old) DestroyIcon(old);
        free(tip);
        return 0;
    }
    case M_PASTE: do_paste((Paste *)lp); free((void *)lp); return 0;
    case M_OVERLAY: ov_set((int)wp, (wchar_t *)lp); return 0;
    case WM_RENDERFORMAT:
        if (wp == CF_UNICODETEXT && g_paste_text) {
            SetClipboardData(CF_UNICODETEXT, text_global(g_paste_text));
            if (g_paste_live && !g_paste_read) {
                g_paste_read = true;
                post(EV_PASTED, 0, NULL);
                if (g_paste_submit) SetTimer(g_wnd, T_SUBMIT, 40, NULL);
                SetTimer(g_wnd, T_RESTORE, 250, NULL);
            }
        }
        return 0;
    case WM_RENDERALLFORMATS:
        if (g_paste_text && OpenClipboard(h)) {
            if (GetClipboardOwner() == h) SetClipboardData(CF_UNICODETEXT, text_global(g_paste_text));
            CloseClipboard();
        }
        return 0;
    case WM_TIMER:
        if (wp == T_ANIM) {
            g_ov_tick++;
            if (g_ov_state == OV_REC) {
                memmove(g_bars, g_bars + 1, 17 * sizeof *g_bars);
                float l = g_level, v = l > 0.003f ? (log10f(l) + 2.5f) / 2.4f : 0;
                v = v > 0 ? v * sqrtf(v) : 0;
                g_bars[17] = v < 0 ? 0 : v > 1 ? 1 : v;
                g_level = l * 0.35f;
            }
            ov_draw();
        } else if (wp == T_HIDE) ov_set(OV_HIDE, NULL);
        else if (wp == T_SUBMIT) { KillTimer(h, T_SUBMIT); send_enter(); }
        else if (wp == T_RESTORE) clip_restore();
        return 0;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *c = (const COPYDATASTRUCT *)lp;
        if (c->dwData == MAGIC && c->cbData < 1 << 20) { char *s = dup_n(c->lpData, c->cbData); post(EV_COMMAND, 0, s); free(s); return TRUE; }
        return FALSE;
    }
    case WM_QUERYENDSESSION: return TRUE;
    case WM_ENDSESSION: if (wp) { clip_restore(); Shell_NotifyIconW(NIM_DELETE, &g_nid); } return 0;
    case M_QUIT: clip_restore(); DestroyWindow(h); return 0;
    case WM_DESTROY: Shell_NotifyIconW(NIM_DELETE, &g_nid); PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
static DWORD WINAPI ui_thread(LPVOID arg) {
    (void)arg;
    SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_SYSTEM_AWARE);
    HINSTANCE in = GetModuleHandleW(NULL);
    WNDCLASSW c = {0};
    c.lpfnWndProc = wnd_proc; c.hInstance = in; c.lpszClassName = APP_CLASS;
    RegisterClassW(&c);
    WNDCLASSW o = {0};
    o.lpfnWndProc = DefWindowProcW; o.hInstance = in; o.lpszClassName = L"LocaldictOverlay";
    RegisterClassW(&o);
    g_wnd = CreateWindowExW(0, APP_CLASS, L"Lingual", WS_OVERLAPPED, 0, 0, 0, 0, NULL, NULL, in, NULL);
    g_ov = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                           L"LocaldictOverlay", L"", WS_POPUP, 0, 0, 1, 1, NULL, NULL, in, NULL);
    g_taskbar_msg = RegisterWindowMessageW(L"TaskbarCreated");
    g_nid.cbSize = sizeof g_nid; g_nid.hWnd = g_wnd; g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP; g_nid.uCallbackMessage = M_TRAY;
    g_nid.hIcon = make_icon(3);
    lstrcpynW(g_nid.szTip, L"Lingual", 127);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
    g_hook = SetWindowsHookExW(WH_KEYBOARD_LL, hook_proc, in, 0);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST); // a slow hook would make typing lag
    SetEvent(g_ui_ready);
    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
    if (g_hook) UnhookWindowsHookEx(g_hook);
    return 0;
}

// ---------------------------------------------------------------- start, stop, small helpers

static HANDLE g_ui_th, g_cap_th;

static void find_dir(void) {
    if (g_dir[0]) return;
    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    wchar_t *s = wcsrchr(g_dir, L'\\');
    if (s) *s = 0;
}
// Engine only, for --file. No window, hook or microphone.
void ld_init_headless(void) {
    find_dir();
    CloseHandle(CreateThread(NULL, 16 << 20, engine_thread, NULL, 0, NULL));
}
// 0 started, 1 already running, 2 the keyboard hook failed.
int32_t ld_init(void) {
    find_dir();
    HANDLE mu = CreateMutexW(NULL, FALSE, L"Local\\LocaldictSingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) { CloseHandle(mu); return 1; }
    share_open();
    g_cap_wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    g_cap_stopped = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_ui_ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_ui_th = CreateThread(NULL, 0, ui_thread, NULL, 0, NULL);
    WaitForSingleObject(g_ui_ready, 10000);
    g_cap_th = CreateThread(NULL, 0, capture_thread, NULL, 0, NULL);
    CloseHandle(CreateThread(NULL, 16 << 20, engine_thread, NULL, 0, NULL));
    return g_hook ? 0 : 2;
}
void ld_shutdown(void) {
    g_abort = 1; g_dl_stop = 1; g_quit = 1;
    SetEvent(g_cap_wake);
    PostMessageW(g_wnd, M_QUIT, 0, 0);
    WaitForSingleObject(g_ui_th, 2000);
    WaitForSingleObject(g_cap_th, 2000);
}
int32_t ld_send_command(const uint8_t *s, size_t n) {
    HWND h = FindWindowW(APP_CLASS, NULL);
    if (!h) return 0;
    COPYDATASTRUCT c = {MAGIC, (DWORD)n, (void *)s};
    DWORD_PTR r = 0;
    SendMessageTimeoutW(h, WM_COPYDATA, 0, (LPARAM)&c, SMTO_ABORTIFHUNG, 2000, &r);
    return r != 0;
}
// The status text of the copy already running; empty for one too old to have it.
uint64_t ld_other_status(uint8_t *out, size_t cap) {
    HANDLE h = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\LocaldictStatus");
    if (!h) return 0;
    Share *s = MapViewOfFile(h, FILE_MAP_READ, 0, 0, sizeof(Share));
    CloseHandle(h);
    if (!s) return 0;
    uint64_t n = 0;
    for (int i = 0; i < 50 && !n; i++) {
        LONG a = s->seq;
        uint32_t k = s->len;
        if (!(a & 1) && k <= sizeof s->text && k <= cap) {
            memcpy(out, s->text, k);
            MemoryBarrier();
            if (s->seq == a) n = k;
        }
        if (!n) Sleep(1);
    }
    UnmapViewOfFile(s);
    return n;
}
// Asks the copy already running to quit, and waits until it has. 0 if it won't.
int32_t ld_replace(void) {
    ld_send_command((const uint8_t *)"quit", 4);
    for (int i = 0; i < 100; i++) {
        HANDLE mu = OpenMutexW(SYNCHRONIZE, FALSE, L"Local\\LocaldictSingleInstance");
        if (!mu) return 1;
        CloseHandle(mu);
        Sleep(100);
    }
    return 0;
}
// what: 0 exe folder, 1 roaming app data, 2 local app data, 3 user profile, 4 local time, 5 foreground app, 6 exe path
uint64_t ld_info(uint32_t what, uint8_t *out, size_t cap) {
    wchar_t w[1024] = L"";
    find_dir();
    if (what == 0) return put_w(g_dir, out, cap);
    if (what >= 1 && what <= 3) {
        GetEnvironmentVariableW(what == 1 ? L"APPDATA" : what == 2 ? L"LOCALAPPDATA" : L"USERPROFILE", w, 1024);
    } else if (what == 4) {
        SYSTEMTIME t; GetLocalTime(&t);
        swprintf(w, 1024, L"%04d-%02d-%02dT%02d:%02d:%02d", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    } else if (what == 5) {
        DWORD pid = 0, k = 1024;
        GetWindowThreadProcessId(GetForegroundWindow(), &pid);
        HANDLE p = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : NULL;
        if (p) {
            if (!QueryFullProcessImageNameW(p, 0, w, &k)) w[0] = 0;
            CloseHandle(p);
            wchar_t *s = wcsrchr(w, L'\\');
            if (s) return put_w(s + 1, out, cap);
        }
    } else if (what == 6) GetModuleFileNameW(NULL, w, 1024);
    return put_w(w, out, cap);
}
// Renames a folder. 0 if something still has it open, or it's on another drive.
int32_t ld_move_dir(const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    wchar_t *from = to_w(a, an), *to = to_w(b, bn);
    int32_t ok = MoveFileExW(from, to, 0) != 0;
    free(from); free(to);
    return ok;
}
int64_t ld_now_ms(void) { return now_ms(); }
// Starts a program from our own folder.
int32_t ld_run(const uint8_t *name, size_t n) {
    find_dir();
    wchar_t *w = to_w(name, n), cmd[MAX_PATH + 80];
    swprintf(cmd, MAX_PATH + 80, L"\"%ls\\%ls\"", g_dir, w);
    free(w);
    STARTUPINFOW si = {0};
    PROCESS_INFORMATION pi = {0};
    si.cb = sizeof si;
    AllowSetForegroundWindow(ASFW_ANY);
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, 0, NULL, g_dir, &si, &pi)) return 0;
    CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
    return 1;
}
void ld_tell(const uint8_t *s, size_t n) {
    wchar_t *w = to_w(s, n);
    MessageBoxW(NULL, w, L"Lingual", MB_OK | MB_ICONINFORMATION | MB_SETFOREGROUND | MB_TOPMOST);
    free(w);
}
void ld_open(const uint8_t *s, size_t n) {
    wchar_t *w = to_w(s, n);
    DWORD a = GetFileAttributesW(w);
    if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ShellExecuteW(NULL, L"open", L"notepad.exe", w, NULL, SW_SHOWNORMAL);
    else ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    free(w);
}
// set: 0 off, 1 on, 2 just ask. Returns whether Lingual starts with Windows.
int32_t ld_autostart(uint32_t set) {
    HKEY k;
    wchar_t v[MAX_PATH + 32], cur[MAX_PATH + 32] = L"";
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, NULL, 0, KEY_READ | KEY_WRITE, NULL, &k, NULL)) return 0;
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(NULL, p, MAX_PATH);
    int path = swprintf(v, MAX_PATH + 32, L"\"%ls\"", p);
    wcscat(v, L" --background");
    DWORD on = 0;
    if (set == 2 && !RegQueryValueExW(k, L"Localdict", NULL, NULL, NULL, &on)) set = 1; // started with Windows under the old name
    if (set != 2) RegDeleteValueW(k, L"Localdict");
    if (set == 1) RegSetValueExW(k, L"Lingual", 0, REG_SZ, (const BYTE *)v, (DWORD)((wcslen(v) + 1) * sizeof *v));
    if (set == 0) RegDeleteValueW(k, L"Lingual");
    DWORD n = sizeof cur - 2;
    LONG r = RegQueryValueExW(k, L"Lingual", NULL, NULL, (BYTE *)cur, &n);
    RegCloseKey(k);
    return r == 0 && _wcsnicmp(cur, v, (size_t)path) == 0;
}
// Prints to the console that started us, or to a redirected file.
void ld_print(const uint8_t *s, size_t n) {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!h || h == INVALID_HANDLE_VALUE) { AttachConsole(ATTACH_PARENT_PROCESS); h = CreateFileW(L"CONOUT$", GENERIC_WRITE, FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL); }
    if (!h || h == INVALID_HANDLE_VALUE) return;
    DWORD k, mode;
    if (GetConsoleMode(h, &mode)) { wchar_t *w = to_w(s, n); WriteConsoleW(h, w, (DWORD)wcslen(w), &k, NULL); free(w); }
    else WriteFile(h, s, (DWORD)n, &k, NULL);
}
int32_t ld_append(const uint8_t *path, size_t pn, const uint8_t *s, size_t n) {
    wchar_t *w = to_w(path, pn);
    HANDLE h = CreateFileW(w, FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_ALWAYS, 0, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return 0;
    DWORD k = 0;
    WriteFile(h, s, (DWORD)n, &k, NULL);
    CloseHandle(h);
    return k == n;
}
