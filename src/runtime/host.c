/*
 * Full Tilt! Pinball (Maxis / Cinematronics, 1996; Windows 95 build) - static
 * recompilation host.
 *
 * A 32-bit host on pcrecomp's runtime/native32. The game is four programs, all
 * at 0x00400000: a launcher and one program per table, which share an engine.
 * CMakeLists.txt builds this file into four executables, one per program
 * (PROG_EXE, PROG_DIR); the launcher and the tables start each other with
 * WinExec, which here starts the recompiled one beside this one.
 *
 * A table draws with GDI: an 8-bit picture, StretchDIBits'd to its window. Its
 * window's DC is an 8-bit screen of the host's, which the shared presenter
 * (pcrecomp runtime/present) scales into the window. The launcher's windows
 * are plain GDI and left alone.
 *
 * The table's physics moves the ball by the time since the last pass of its
 * main loop, so its step was whatever the PC's frame rate made it. Here every
 * step is STEP_MS of game time, however often the picture is shown.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <mmsystem.h>
#include <dsound.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "recomp_trace.h"
#include "present/present.h"

#define EXE_BASE 0x00400000u
#ifdef PROG_LAUNCHER
#define TABLE 0
#else
#define TABLE 1
#endif

present_hooks present_title = {
    .name = PROG_TITLE, .ini = "FullTilt.ini", .section = "display", .scale = PRESENT_SHARP,
};

static native32_module_t g_mods[] = { { PROG_EXE, EXE_BASE } };
static char g_root[MAX_PATH], g_prog_dir[MAX_PATH], g_registry[MAX_PATH];
static DWORD g_watchdog_s;
static int g_headless;

/* ---- the engine's variables ------------------------------------------------
 * The three tables' engine code is the same and at the same addresses (checked
 * at start, engine_ok); only their data moved. So each variable is read out of
 * the instruction that uses it. */
#define OPERAND(va) MEM32(va)
#define V_LAST     OPERAND(0x422494u)   /* the main loop's last timeGetTime */
#define V_TABLE    OPERAND(0x411AF0u)   /* the table object */
#define V_RES      OPERAND(0x420FEFu)   /* the resolution in use, 0..2 */
#define V_RES_W    OPERAND(0x42102Du)   /* the resolutions' table widths (a word every 12 bytes) ... */
#define V_RES_H    OPERAND(0x421026u)   /* ... and heights */
#define TABLE_SCORE 0x4A                /* -> the score box: its first dword is the score */
#define TABLE_BALLS 0x13A               /* -> the balls: +4 how many, +8 the balls */
#define BALL_ON 0x05
#define BALL_X  0x9F
#define BALL_Y  0xA3

static int engine_ok(void) {
    if (!TABLE) return 1;
    return MEM16(0x422492u) == 0x052B && MEM8(0x411AEFu) == 0xA1 && MEM8(0x420FEEu) == 0xA1 &&
           MEM16(0x42102Au) == 0xBF0F && MEM16(0x421023u) == 0xBF0F;
}

static uint32_t table_ptr(void) { return MEM32(V_TABLE); }
static int score_now(void) {
    uint32_t t = table_ptr(), s = t ? MEM32(t + TABLE_SCORE) : 0;
    return s ? (int)MEM32(s) : -1;
}
/* The first ball in play; 0 if there is none. */
static uint32_t ball_now(void) {
    uint32_t t = table_ptr(), l = t ? MEM32(t + TABLE_BALLS) : 0;
    for (uint32_t i = 0; l && i < MEM32(l + 4); i++) {
        uint32_t b = MEM32(l + 8 + 4 * i);
        if (b && MEM8(b + BALL_ON)) return b;
    }
    return 0;
}

/* ---- the clock -------------------------------------------------------------
 * The main loop asks timeGetTime once a pass, and the physics gets the
 * milliseconds since the last pass. Once the loop runs, the answer is always
 * the last pass's time plus one step, given when that time has come. After a
 * stall the steps are caught up, up to LATE_MS; past that (a pause, a dialog,
 * the window dragged) game time stood still. */
#define LATE_MS 200
static int g_step_ms = 8;
static int g_fast;                       /* --fast: no waiting, for the checks */
static LONGLONG g_qpf, g_t0;
static double g_epoch;                   /* real ms at game time 0 */
static volatile LONG g_steps, g_dropped, g_midi_blocks;
static DWORD g_asked, g_loop0;
static double g_real0, g_real1, g_lost_ms, g_late_ms, g_paused_ms;
static DWORD g_main_thread;

static double real_ms(void) {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)(t.QuadPart - g_t0) * 1000 / g_qpf;
}

static void on_step(DWORD now);
static void idle(void);

static DWORD WINAPI ft_timeGetTime(void) {
    DWORD last = TABLE && GetCurrentThreadId() == g_main_thread ? MEM32(V_LAST) : 0;
    if (!last) return 1000 + (DWORD)(real_ms() - g_epoch);
    DWORD now = last + g_step_ms;
    if (now == g_asked) return now;      /* asked twice in a pass */
    g_asked = now;
    if (!g_fast) {
        double due = g_epoch + (double)(now - 1000), t;
        while ((t = real_ms()) < due) {
            if (due - t > 1.5) Sleep(1);
            else YieldProcessor();
        }
        g_late_ms = t - due;
        if (t - due > LATE_MS) {
            if (InterlockedIncrement(&g_dropped) <= 8) printf("[stall] %.0f ms at %.2f s of game time\n", t - due, (now - g_loop0) / 1000.0);
            g_epoch += t - due;
            g_lost_ms += t - due;
        }
        if (!g_real0) g_real0 = t;
        g_real1 = t;
    }
    InterlockedIncrement(&g_steps);
    on_step(now);
    return now;
}

/* ---- the screen ------------------------------------------------------------
 * GetDC and BeginPaint on the table's window hand out g_screen, an 8-bit
 * top-down DIB section, so all the game draws lands there as palette indices.
 * The presenter turns them into colour with the system palette. */
#define MAX_W 1024
#define MAX_H 768
static HWND g_wnd;
static HDC g_screen, g_paint_dc;
static uint8_t* g_px;
static uint32_t g_pal[256];
static volatile LONG g_dirty;
static WNDPROC g_game_proc;
static HMENU g_menu;
static int g_present_ms = 8;             /* --present MS: the least time between pictures */
static double g_presented_at;
static volatile LONG g_presents;

static int ours(HWND h) { return TABLE && h && h == g_wnd; }
static int frame_w(void) { return *(short*)(uintptr_t)(V_RES_W + 12 * MEM32(V_RES)); }
static int frame_h(void) { return *(short*)(uintptr_t)(V_RES_H + 12 * MEM32(V_RES)); }

static void screen_make(void) {
    struct { BITMAPINFOHEADER h; RGBQUAD q[256]; } bi = { { sizeof(BITMAPINFOHEADER), MAX_W, -MAX_H, 1, 8, BI_RGB } };
    g_screen = CreateCompatibleDC(NULL);
    SelectObject(g_screen, CreateDIBSection(g_screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, (void**)&g_px, NULL, 0));
}

static void screen_palette(void) {
    uint32_t pal[256];
    RGBQUAD q[256];
    native32_system_palette(pal);
    if (!memcmp(pal, g_pal, sizeof pal)) return;
    memcpy(g_pal, pal, sizeof pal);
    for (int i = 0; i < 256; i++)
        q[i].rgbRed = (BYTE)(pal[i] >> 16), q[i].rgbGreen = (BYTE)(pal[i] >> 8), q[i].rgbBlue = (BYTE)pal[i], q[i].rgbReserved = 0;
    SetDIBColorTable(g_screen, 0, 256, q);    /* the game's GDI text and fills match against it */
    InterlockedExchange(&g_dirty, 1);
}

static void full_screen(int on) {
    present_set_fullscreen(on);
    present_ini_set_int("display", "fullscreen", on);
}

/* Under the presenter's procedure. Full Screen (F4, and the menu's) is the
 * presenter's: the game would change the desktop's mode. */
static LRESULT CALLBACK game_side(HWND h, UINT m, WPARAM wp, LPARAM lp) {
    switch (m) {
    case WM_COMMAND:
        if (LOWORD(wp) != 0x193) break;
        full_screen(!g_present.fullscreen);
        return 0;
    case WM_KEYDOWN:
        if (wp != VK_F4) break;
        if (!(lp & 0x40000000)) full_screen(!g_present.fullscreen);
        return 0;
    case WM_INITMENU:
        CheckMenuItem((HMENU)wp, 0x193, g_present.fullscreen ? MF_CHECKED : MF_UNCHECKED);
        break;
    case WM_SIZE:
        lp = MAKELPARAM(frame_w(), frame_h());
        break;
    case WM_GETMINMAXINFO: case WM_WINDOWPOSCHANGING:
        return DefWindowProcA(h, m, wp, lp);
    }
    return CallWindowProcA(g_game_proc, h, m, wp, lp);
}

static void screen_present(void) {
    static int full = -1;
    double now = real_ms();
    if (!g_wnd || !IsWindowVisible(g_wnd) || now - g_presented_at < g_present_ms) return;
    /* Behind the clock (or --fast): the steps come first, down to 10 pictures a second. */
    if ((g_fast || g_late_ms > g_step_ms) && now - g_presented_at < 100) return;
    screen_palette();
    if (!InterlockedExchange(&g_dirty, 0)) return;
    g_presented_at = now;
    GdiFlush();
    InterlockedIncrement(&g_presents);
    present_frame f = { g_px, frame_w(), frame_h(), 8, MAX_W, g_pal, 0, 0 };
    int first = !g_game_proc;
    present_show(g_wnd, &f);
    if (first) g_game_proc = (WNDPROC)present_swap_game_proc((void*)game_side);
    if (full != g_present.fullscreen) {   /* no menu bar in full screen */
        full = g_present.fullscreen;
        if (!g_menu) g_menu = GetMenu(g_wnd);
        SetMenu(g_wnd, full ? NULL : g_menu);
        InterlockedExchange(&g_dirty, 1);
    }
}

/* The launcher's windows into a picture (--shot): each paints itself, with
 * BeginPaint and GetDC handing out the picture's DC. Nothing is read from a
 * screen. */
static HDC g_print;
static HWND g_print_wnd;

static HWND WINAPI ft_CreateWindowExA(DWORD ex, LPCSTR cls, LPCSTR name, DWORD st, int x, int y, int w, int h,
                                      HWND parent, HMENU menu, HINSTANCE hi, LPVOID p) {
    HWND r = CreateWindowExA(ex, cls, name, st, x, y, w, h, parent, menu, hi, p);
    if (!g_wnd) printf("[window] \"%s\" %dx%d -> %p\n", name ? name : "", w, h, (void*)r);
    if (TABLE && r && !parent && !g_wnd && w == frame_w() && h == frame_h()) {   /* not the splash or its owner */
        g_wnd = r;
        InterlockedExchange(&g_dirty, 1);
    }
    return r;
}
static HDC WINAPI ft_GetDC(HWND h) { return ours(h) ? g_screen : g_print && h == g_print_wnd ? g_print : GetDC(h); }
static int WINAPI ft_ReleaseDC(HWND h, HDC dc) {
    if (dc && dc == g_print) return 1;
    if (dc && dc == g_screen) { InterlockedExchange(&g_dirty, 1); return 1; }
    return ReleaseDC(h, dc);
}
static HDC WINAPI ft_BeginPaint(HWND h, LPPAINTSTRUCT ps) {
    if (g_print && h == g_print_wnd) {
        memset(ps, 0, sizeof *ps);
        GetClientRect(h, &ps->rcPaint);
        return ps->hdc = g_print;
    }
    HDC dc = BeginPaint(h, ps);
    if (!ours(h) || !dc) return dc;
    g_paint_dc = dc;
    return ps->hdc = g_screen;
}
static BOOL WINAPI ft_EndPaint(HWND h, const PAINTSTRUCT* ps) {
    if (ps->hdc && ps->hdc == g_print) return TRUE;
    if (!ours(h) || ps->hdc != g_screen) return EndPaint(h, ps);
    PAINTSTRUCT real = *ps;
    real.hdc = g_paint_dc;
    InterlockedExchange(&g_dirty, 1);
    return EndPaint(h, &real);
}
static BOOL WINAPI ft_InvalidateRect(HWND h, const RECT* r, BOOL erase) { return InvalidateRect(h, r, ours(h) ? FALSE : erase); }

/* A picture to the screen: its indices, through the entries of the game's
 * palette they name (DIB_PAL_COLORS), which sit in the system palette's slots
 * of the same number (pcrecomp palette8.c). */
static int WINAPI ft_StretchDIBits(HDC dc, int dx, int dy, int dw, int dh, int sx, int sy, int sw, int sh,
                                   const void* bits, const BITMAPINFO* bi, UINT use, DWORD rop) {
    const BITMAPINFOHEADER* b = &bi->bmiHeader;
    if (dc != g_screen || !g_screen) return StretchDIBits(dc, dx, dy, dw, dh, sx, sy, sw, sh, bits, bi, use, rop);
    InterlockedExchange(&g_dirty, 1);
    GdiFlush();
    if (b->biBitCount != 8 || b->biCompression != BI_RGB || b->biHeight <= 0 || use != DIB_PAL_COLORS ||
        rop != SRCCOPY || dw <= 0 || dh <= 0 || sw <= 0 || sh <= 0)
        return StretchDIBits(dc, dx, dy, dw, dh, sx, sy, sw, sh, bits, bi, use, rop);
    const WORD* map = (const WORD*)((const uint8_t*)bi + b->biSize);
    int pitch = (b->biWidth + 3) & ~3, top = b->biHeight - sy - sh;   /* the source's first row, from the top */
    for (int y = 0; y < dh; y++) {
        int ty = dy + y, fy = top + (dh == sh ? y : (int)((long long)y * sh / dh));
        if (ty < 0 || ty >= MAX_H || fy < 0 || fy >= b->biHeight) continue;
        const uint8_t* s = (const uint8_t*)bits + (size_t)(b->biHeight - 1 - fy) * pitch;
        uint8_t* d = g_px + (size_t)ty * MAX_W;
        for (int x = 0; x < dw; x++) {
            int tx = dx + x, fx = sx + (dw == sw ? x : (int)((long long)x * sw / dw));
            if (tx >= 0 && tx < MAX_W && fx >= 0 && fx < b->biWidth) d[tx] = (uint8_t)map[s[fx]];
        }
    }
    return dh;
}

/* The game places its window for the screen it finds, and picks from its three
 * resolutions what fits: it finds 1024x768, and the presenter does the rest. */
static BOOL WINAPI ft_MoveWindow(HWND h, int x, int y, int w, int hh, BOOL rp) {
    return ours(h) ? TRUE : MoveWindow(h, x, y, w, hh, rp);
}
static BOOL WINAPI ft_SetWindowPos(HWND h, HWND after, int x, int y, int w, int hh, UINT f) {
    return ours(h) ? TRUE : SetWindowPos(h, after, x, y, w, hh, f);
}
static BOOL WINAPI ft_GetClientRect(HWND h, LPRECT r) {
    if (ours(h)) { SetRect(r, 0, 0, frame_w(), frame_h()); return TRUE; }
    return GetClientRect(h, r);
}
static BOOL WINAPI ft_GetWindowRect(HWND h, LPRECT r) {
    if (ours(h)) { SetRect(r, 0, 0, frame_w(), frame_h()); return TRUE; }
    if (h == GetDesktopWindow() && g_wnd) { SetRect(r, 0, 0, MAX_W, MAX_H); return TRUE; }
    return GetWindowRect(h, r);
}
static int WINAPI ft_GetSystemMetrics(int i) {
    return i == SM_CXSCREEN ? MAX_W : i == SM_CYSCREEN ? MAX_H : GetSystemMetrics(i);
}
static LONG WINAPI ft_ChangeDisplaySettingsA(DEVMODEA* dm, DWORD f) { (void)dm; (void)f; return DISP_CHANGE_FAILED; }
static HWND WINAPI ft_FindWindowA(LPCSTR cls, LPCSTR name) {
    if (cls && !strcmp(cls, "Shell_TrayWnd")) return NULL;   /* the taskbar's place is the presenter's to mind */
    return FindWindowA(cls, name);
}
static BOOL WINAPI ft_SetMenu(HWND h, HMENU m) { return ours(h) && g_game_proc ? TRUE : SetMenu(h, m); }

static BOOL WINAPI ft_PeekMessageA(LPMSG m, HWND h, UINT lo, UINT hi, UINT flags) {
    for (;;) {
        if (TABLE) screen_present();
        BOOL r = PeekMessageA(m, h, lo, hi, flags);
        if (!r && TABLE) idle();
        if (!r || !(flags & PM_REMOVE) || !TABLE || !present_takes_message(m)) return r;
        TranslateMessage(m);
        DispatchMessageA(m);
    }
}
static BOOL WINAPI ft_GetMessageA(LPMSG m, HWND h, UINT lo, UINT hi) {
    for (;;) {
        /* The game waits here while paused: its last picture is shown first. */
        if (TABLE && g_wnd) { g_presented_at = 0; screen_present(); }
        BOOL r = GetMessageA(m, h, lo, hi);
        if (r <= 0 || !TABLE || !present_takes_message(m)) return r;
        TranslateMessage(m);
        DispatchMessageA(m);
    }
}

/* ---- the other programs -------------------------------------------------- */
static HANDLE g_child;
static char g_host_args[1024];           /* what a program we start is given too */

static UINT WINAPI ft_WinExec(LPCSTR cmd, UINT show) {
    static const char* const known[] = { "FULLTILT", "CADET", "DRAGON", "PIRATES" };
    char exe[MAX_PATH], me[MAX_PATH], line[4096];
    const char *p = cmd, *end, *base;
    (void)show;
    /* The path (the game does not quote it, and it may have spaces: it ends at ".exe"). */
    while (*p == '"' || *p == ' ') p++;
    for (end = p; *end && _strnicmp(end, ".exe", 4); end++) ;
    if (!*end || end - p >= MAX_PATH) return 2;
    for (base = end; base > p && base[-1] != '\\' && base[-1] != '/' && base[-1] != ':'; base--) ;
    int k = 0;
    while (k < 4 && (strlen(known[k]) != (size_t)(end - base) || _strnicmp(base, known[k], end - base))) k++;
    const char* rest = end + 4;
    if (*rest == '"') rest++;
    printf("[exec] %s\n", cmd);
    if (k == 4) return 2;                /* only the game's own four */
    GetModuleFileNameA(NULL, me, MAX_PATH);
    *strrchr(me, '\\') = 0;
    _snprintf(exe, sizeof exe - 1, "%s\\%s.exe", me, known[k]);
    exe[sizeof exe - 1] = 0;
    _snprintf(line, sizeof line - 1, "\"%s\" --run --game \"%s\" --registry \"%s\"%s --guest%s", exe, g_root, g_registry, g_host_args, rest);
    line[sizeof line - 1] = 0;
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, line, NULL, NULL, TRUE, 0, NULL, me, &si, &pi)) {
        printf("[exec] cannot start %s (%lu)\n", exe, GetLastError());
        return 2;
    }
    CloseHandle(pi.hThread);
    if (g_child) CloseHandle(g_child);
    g_child = pi.hProcess;
    return 33;
}

static void report(void) {
    static volatile LONG once;
    if (!TABLE || InterlockedExchange(&once, 1)) return;
    double s = (g_real1 - g_real0 - g_paused_ms) / 1000;
    printf("[physics] %ld steps of %d ms", g_steps, g_step_ms);
    if (s > 0) printf(" in %.2f s: %.3f a second", s, (g_steps - 1) / s);
    printf("; %ld pictures, %ld stalls (%.0f ms), %ld music blocks; score %d\n", g_presents, g_dropped, g_lost_ms, g_midi_blocks, score_now());
}

/* native32_hold_image's job ends what this process started when it exits, so
 * it stays, windowless, until the program it handed over to is done. */
static void WINAPI ft_ExitProcess(UINT code) {
    report();
    printf("[exit] %u\n", code);
    if (g_child) WaitForSingleObject(g_child, INFINITE);
    fflush(NULL);
    ExitProcess(code);
}

/* ---- messages, music ------------------------------------------------------ */
static int g_scripted;
static int WINAPI ft_MessageBoxA(HWND w, LPCSTR text, LPCSTR title, UINT f) {
    printf("[messagebox] %s: %s\n", title ? title : "", text ? text : "");
    if (g_headless || g_scripted) return (f & 0xF) == MB_YESNO ? IDYES : IDOK;
    return MessageBoxA(w, text, title, f);
}
static void WINAPI ft_OutputDebugStringA(LPCSTR t) { printf("[debug] %s\n", t ? t : ""); }

/* The audio session's mute (PCRECOMP_MUTE) does not reach Windows' own
 * synthesizer, so a muted run opens no music device (--silent-midi: opens it
 * with its volume at 0, to run the music code). */
static int g_silent_midi;
static MMRESULT WINAPI ft_midiStreamOpen(LPHMIDISTRM h, LPUINT dev, DWORD n, DWORD_PTR cb, DWORD_PTR inst, DWORD fl) {
    char mute[8] = "";
    GetEnvironmentVariableA("PCRECOMP_MUTE", mute, sizeof mute);
    int muted = mute[0] && mute[0] != '0';
    MMRESULT r = muted && !g_silent_midi ? MMSYSERR_NODRIVER : midiStreamOpen(h, dev, n, cb, inst, fl);
    if (!r && muted && midiOutSetVolume((HMIDIOUT)*h, 0)) {
        midiStreamClose(*h);
        r = MMSYSERR_NODRIVER;
    }
    printf("[midi] stream open: %u%s\n", r, muted ? ", muted" : "");
    return r;
}
static MMRESULT WINAPI ft_midiStreamOut(HMIDISTRM h, LPMIDIHDR m, UINT n) {
    MMRESULT r = midiStreamOut(h, m, n);
    if (InterlockedIncrement(&g_midi_blocks) <= 3) printf("[midi] block of %lu bytes: %u\n", m->dwBytesRecorded, r);
    return r;
}

/* ---- the script: what a player does, by game time ---------------------------
 *   --down VK@S, --up VK@S   a key pressed, let go
 *   --key VK@S               both, 100 ms apart
 *   --command ID@S           a menu command
 *   --shot S FILE.bmp        the table's own picture
 *   --until SCORE            the run ends when the score reaches SCORE
 * S is seconds of game time from the main loop's start; events go to the
 * window between two steps, so a run repeats exactly. */
enum { EV_DOWN, EV_UP, EV_COMMAND, EV_SHOT, EV_CLICK };
typedef struct { int kind, x; double at; const char* file; int done; } event_t;
static event_t g_ev[512];
static int g_nev, g_until;
static double g_until_s;                 /* --seconds: end after this much game time */
static FILE* g_trace;

static int add_event(int kind, const char* a) {
    double at;
    int x;
    if (g_nev >= 512 || sscanf(a, "%i@%lf", &x, &at) != 2) { fprintf(stderr, "bad script argument: %s\n", a); return 0; }
    g_ev[g_nev].kind = kind, g_ev[g_nev].x = x, g_ev[g_nev++].at = at;
    return 1;
}

/* A slow disk must not hold the physics up: a thread of its own writes it. */
typedef struct { char file[MAX_PATH]; DWORD n; uint8_t bmp[1]; } shot_t;
static volatile LONG g_writing;
static DWORD WINAPI shot_write(LPVOID p) {
    shot_t* s = p;
    FILE* f = fopen(s->file, "wb");
    if (!f || fwrite(s->bmp, 1, s->n, f) != s->n) fprintf(stderr, "cannot write %s\n", s->file);
    if (f) fclose(f);
    free(s);
    InterlockedDecrement(&g_writing);
    return 0;
}
/* px: h rows of pitch bytes from the top; 8-bit through g_pal, or 32-bit. */
static void shot_bmp(const char* file, const uint8_t* px, int w, int h, int pitch, int bpp) {
    int stride = (w * 3 + 3) & ~3;
    BITMAPINFOHEADER bh = { sizeof bh, w, h, 1, 24, BI_RGB };
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bh + stride * h, 0, 0, sizeof fh + sizeof bh };
    shot_t* s = calloc(1, sizeof *s + fh.bfSize);
    if (!s) return;
    strcpy(s->file, file);
    s->n = fh.bfSize;
    memcpy(s->bmp, &fh, sizeof fh);
    memcpy(s->bmp + sizeof fh, &bh, sizeof bh);
    for (int y = 0; y < h; y++) {
        uint8_t* row = s->bmp + fh.bfOffBits + (size_t)(h - 1 - y) * stride;
        const uint8_t* q = px + (size_t)y * pitch;
        for (int x = 0; x < w; x++) memcpy(row + x * 3, bpp == 8 ? (const void*)&g_pal[q[x]] : q + x * 4, 3);
    }
    InterlockedIncrement(&g_writing);
    CloseHandle(CreateThread(NULL, 0, shot_write, s, 0, NULL));
}
static void shot(const char* file) {
    GdiFlush();
    screen_palette();
    printf("[shot] %s: %dx%d, score %d\n", file, frame_w(), frame_h(), score_now());
    shot_bmp(file, g_px, frame_w(), frame_h(), MAX_W, 8);
}

/* --no-sound: a PC without a sound card. */
static int g_no_sound;
static HRESULT WINAPI ft_DirectSoundCreate(const GUID* dev, void** out, void* outer) {
    HRESULT hr = g_no_sound ? (HRESULT)0x88780078 /* DSERR_NODRIVER */ : DirectSoundCreate(dev, (LPDIRECTSOUND*)out, outer);
    printf("[sound] DirectSoundCreate: %08lX\n", hr);
    return hr;
}

/* ---- the launcher's script: real time, on a thread of its own --------------
 *   --shot S FILE.bmp   its windows
 *   --click N@S         its Nth window (--shot lists them)
 *   --key VK@S          a key to its main window */
static HWND g_tree[64];
static int g_ntree;
static BOOL CALLBACK tree_child(HWND h, LPARAM unused) {
    (void)unused;
    if (IsWindowVisible(h) && g_ntree < 64) g_tree[g_ntree++] = h;
    return TRUE;
}
static BOOL CALLBACK tree_top(HWND h, LPARAM unused) {
    DWORD pid;
    RECT r;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(h) && GetWindowRect(h, &r) && r.right > r.left) {
        tree_child(h, 0);
        EnumChildWindows(h, tree_child, unused);
    }
    return TRUE;
}
static void tree(void) { g_ntree = 0; EnumWindows(tree_top, 0); }

static void launcher_shot(const char* file) {
    int w = GetSystemMetrics(SM_CXSCREEN), h = GetSystemMetrics(SM_CYSCREEN);
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB } };
    uint8_t* px;
    HDC dc = CreateCompatibleDC(NULL);
    HBITMAP bm = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, (void**)&px, NULL, 0);
    RECT all = { 0, 0, 0, 0 };
    if (!bm) return;
    SelectObject(dc, bm);
    tree();
    /* The top-level windows from the back to the front, each before its children. */
    for (int end = g_ntree; end > 0; ) {
        int top = end - 1;
        while (top > 0 && GetAncestor(g_tree[top], GA_ROOT) != g_tree[top]) top--;
        for (int i = top; i < end; i++) {
            char cls[64] = "", text[64] = "";
            RECT r, c;
            POINT p = { 0, 0 };
            GetClassNameA(g_tree[i], cls, sizeof cls);
            GetWindowTextA(g_tree[i], text, sizeof text);
            GetWindowRect(g_tree[i], &r);
            GetClientRect(g_tree[i], &c);
            ClientToScreen(g_tree[i], &p);
            UnionRect(&all, &all, &r);
            printf("[window %d] %s \"%s\" %ld,%ld %ldx%ld\n", i, cls, text, r.left, r.top, r.right - r.left, r.bottom - r.top);
            HRGN rg = CreateRectRgn(p.x, p.y, p.x + c.right, p.y + c.bottom);
            SelectClipRgn(dc, rg);
            DeleteObject(rg);
            SetViewportOrgEx(dc, p.x, p.y, NULL);
            int std = !_stricmp(cls, "Button") || !_stricmp(cls, "Edit") || !_stricmp(cls, "Static");
            if (std) SendMessageA(g_tree[i], WM_PRINTCLIENT, (WPARAM)dc, PRF_CLIENT | PRF_ERASEBKGND);
            else {
                g_print_wnd = g_tree[i], g_print = dc;
                SendMessageA(g_tree[i], WM_ERASEBKGND, (WPARAM)dc, 0);
                SendMessageA(g_tree[i], WM_PAINT, 0, 0);
                g_print = NULL;
            }
        }
        end = top;
    }
    GdiFlush();
    IntersectRect(&all, &all, &(RECT){ 0, 0, w, h });
    if (all.right > all.left)
        shot_bmp(file, px + (size_t)all.top * w * 4 + all.left * 4, all.right - all.left, all.bottom - all.top, w * 4, 32);
    printf("[shot] %s: %d windows at %.1f s\n", file, g_ntree, real_ms() / 1000);
    DeleteDC(dc);
    DeleteObject(bm);
}

static DWORD WINAPI launcher_script(LPVOID unused) {
    (void)unused;
    for (int i = 0; i < g_nev; i++) {
        double wait = g_ev[i].at * 1000 - real_ms();
        if (wait > 0) Sleep((DWORD)wait);
        if (g_ev[i].kind == EV_SHOT) { launcher_shot(g_ev[i].file); continue; }
        tree();
        int n = g_ev[i].kind == EV_CLICK ? g_ev[i].x : 0;
        if (n >= g_ntree) { printf("[input] no window %d\n", n); continue; }
        printf("[input] %s %d\n", g_ev[i].kind == EV_CLICK ? "click" : "key", g_ev[i].x);
        if (g_ev[i].kind == EV_CLICK) {
            RECT r;
            GetClientRect(g_tree[n], &r);
            LPARAM lp = MAKELPARAM(r.right / 2, r.bottom / 2);
            PostMessageA(g_tree[n], WM_LBUTTONDOWN, MK_LBUTTON, lp);
            Sleep(80);
            PostMessageA(g_tree[n], WM_LBUTTONUP, 0, lp);
        } else PostMessageA(g_tree[n], g_ev[i].kind == EV_DOWN ? WM_KEYDOWN : WM_KEYUP, g_ev[i].x, 1);
    }
    return 0;
}
/* --dialogs FILE.bmp: a table's dialogs hold its loop, and so the script. Take
 * a picture of each (the last one stays) and press its first button. */
static const char* g_dialogs;
static DWORD WINAPI dialog_script(LPVOID unused) {
    (void)unused;
    for (;;) {
        Sleep(1000);
        tree();
        for (int i = 0; i < g_ntree; i++) {
            char cls[16] = "", text[64] = "";
            GetClassNameA(g_tree[i], cls, sizeof cls);
            if (strcmp(cls, "#32770")) continue;
            HWND dlg = g_tree[i];
            GetWindowTextA(dlg, text, sizeof text);
            printf("[dialog] \"%s\"\n", text);
            launcher_shot(g_dialogs);
            HWND ok = FindWindowExA(dlg, NULL, "Button", NULL);    /* its id is the game's own */
            PostMessageA(dlg, WM_COMMAND, GetDlgCtrlID(ok), (LPARAM)ok);
            Sleep(1000);
            break;
        }
    }
}
/* By time, equal times in the order given: with both flippers on one step,
 * which key comes first answers the tables' "Yes [Left] No [Right]". */
static void script_sort(void) {
    for (int i = 1; i < g_nev; i++)
        for (int j = i; j > 0 && g_ev[j - 1].at > g_ev[j].at; j--) {
            event_t t = g_ev[j];
            g_ev[j] = g_ev[j - 1], g_ev[j - 1] = t;
        }
}

static void key(int vk, int down) {
    LPARAM lp = 1 | (LPARAM)MapVirtualKeyA(vk, 0) << 16;
    SendMessageA(g_wnd, down ? WM_KEYDOWN : WM_KEYUP, vk, down ? lp : lp | 0xC0000000);
}

static void script(double s) {
    for (int i = 0; i < g_nev; i++) {
        if (g_ev[i].done || g_ev[i].at > s) continue;
        g_ev[i].done = 1;
        if (g_ev[i].kind == EV_SHOT) shot(g_ev[i].file);
        else if (g_ev[i].kind == EV_COMMAND) PostMessageA(g_wnd, WM_COMMAND, g_ev[i].x, 0);
        else key(g_ev[i].x, g_ev[i].kind == EV_DOWN);
    }
}

/* An empty queue. Paused (F3), the game spins on it and never asks for the
 * time: rest the CPU, keep the pause out of the clock, and let the script's
 * time run on, or it could not send the key that ends the pause. */
static void idle(void) {
    static LONG steps;
    static int empty;
    static double t0;
    double t = real_ms();
    if (g_steps != steps || !g_loop0) { steps = g_steps, empty = 0; return; }
    if (++empty < 10) { t0 = t; return; }
    g_epoch += t - t0, g_paused_ms += t - t0;
    t0 = t;
    script((MEM32(V_LAST) - g_loop0 + g_paused_ms) / 1000.0);
    Sleep(5);
}

static void on_step(DWORD now) {
    if (!g_loop0) {
        g_loop0 = now - g_step_ms;
        printf("[loop] the main loop runs, %.1f s after the start; table %08X, %dx%d\n", real_ms() / 1000, table_ptr(), frame_w(), frame_h());
    }
    double s = (now - g_loop0) / 1000.0;
    script(s + g_paused_ms / 1000);
    uint32_t b = ball_now();
    if (g_trace)
        fprintf(g_trace, "%ld,%.3f,%.6g,%.6g,%d\n", g_steps, s, b ? *(float*)(uintptr_t)(b + BALL_X) : 0,
                b ? *(float*)(uintptr_t)(b + BALL_Y) : 0, score_now());
    if ((g_until && score_now() >= g_until) || (g_until_s && s >= g_until_s)) {
        report();
        while (g_writing) Sleep(10);
        fflush(NULL);
        TerminateProcess(GetCurrentProcess(), 0);
    }
}

/* ---- diagnostics ---------------------------------------------------------- */
void recomp_not_lifted(uint32_t va) {
    fprintf(stderr, "\n[not-lifted] sub_%08X  (called from 0x%08X)\n", va, g_cur_func);
    recomp_dump_trace("not-lifted");
    native32_dump_icalls(8);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), 2);
}
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

static LONG CALLBACK crash(EXCEPTION_POINTERS* ep) {
    static volatile LONG once;
    EXCEPTION_RECORD* r = ep->ExceptionRecord;
    HMODULE hm;
    if ((r->ExceptionCode & 0xF0000000u) != 0xC0000000u) return EXCEPTION_CONTINUE_SEARCH;
    /* A fault inside a DLL is its own business first (drivers probe with __try). */
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)r->ExceptionAddress, &hm) && hm != GetModuleHandleA(NULL))
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedExchange(&once, 1)) { Sleep(5000); TerminateProcess(GetCurrentProcess(), 3); }
    fprintf(stderr, "\n=== fault 0x%08lX at %p, thread %lu ===\n", r->ExceptionCode, r->ExceptionAddress, GetCurrentThreadId());
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2)
        fprintf(stderr, "  %s of 0x%08X\n", r->ExceptionInformation[0] == 0 ? "read" :
                r->ExceptionInformation[0] == 1 ? "write" : "execute", (uint32_t)r->ExceptionInformation[1]);
    fprintf(stderr, "  in lifted sub_%08X, last native call %s\n", g_cur_func, g_cur_import);
    fprintf(stderr, "  eax=%08X ecx=%08X edx=%08X ebx=%08X esp=%08X ebp=%08X esi=%08X edi=%08X\n",
            g_eax, g_ecx, g_edx, g_ebx, g_esp, g_ebp, g_esi, g_edi);
    native32_dump_icalls(12);
    recomp_trace_flush();
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), 3);
    return EXCEPTION_CONTINUE_SEARCH;
}

static DWORD WINAPI watchdog(LPVOID unused) {
    (void)unused;
    Sleep(g_watchdog_s * 1000);
    fprintf(stderr, "\n[watchdog] %lu s: in sub_%08X, last native call %s, %u indirect calls\n",
            g_watchdog_s, g_cur_func, g_cur_import, g_icall_count);
    report();
    recomp_trace_flush();
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), 4);
    return 0;
}

/* ---- the settings -----------------------------------------------------------
 * What the installer wrote under HKCU\Software\Cinematronics\Pinball, in a
 * file of our own (native32_registry): the player's registry is not touched.
 * The high scores are kept there too. */
static void registry_make(const char* file) {
    static const struct { const char *key, *name, *dir, *exe; } t[] = {
        { "SpaceCadet", "Space Cadet", "Cadet", "Cadet" }, { "PiratesCove", "Skulduggery", "Pirate", "Pirates" },
        { "DragonsKeep", "Dragon's Keep", "Dragon", "Dragon" },
    };
    char root[2 * MAX_PATH], *o = root;
    FILE* f;
    if (GetFileAttributesA(file) != INVALID_FILE_ATTRIBUTES || !(f = fopen(file, "w"))) return;
    for (const char* p = g_root; *p; p++) { if (*p == '\\') *o++ = '\\'; *o++ = *p; }
    *o = 0;
    fprintf(f, "REGEDIT4\n\n[HKEY_CURRENT_USER\\Software\\Cinematronics\\Pinball]\n"
               "\"Table0\"=\"SpaceCadet\"\n\"Table1\"=\"PiratesCove\"\n\"Table2\"=\"DragonsKeep\"\n"
               "\"Shell Exe\"=\"%s\\\\FULLTILT.EXE\"\n\"Intro AVI\"=\"%s\\\\LOGO.AVI\"\n", root, root);
    for (int i = 0; i < 3; i++)
        fprintf(f, "\n[HKEY_CURRENT_USER\\Software\\Cinematronics\\Pinball\\%s]\n\"Table Name\"=\"%s\"\n"
                   "\"Table CD\"=\"First Pinball CD\"\n\"Table Exe\"=\"%s\\\\%s\\\\%s.exe\"\n\"Table Bitmap\"=\"%s\\\\%s\\\\%s.bmp\"\n",
                t[i].key, t[i].name, root, t[i].dir, t[i].exe, root, t[i].dir, t[i].exe);
    fclose(f);
}

static int usage(int rc) {
    printf("usage: " PROG_NAME " --run [--game game] [--registry FILE] [--headless] [--watchdog S] [--step MS] [--guest the game's own arguments]\n"
           "       [--scale NAME] [--look natural|vivid] [--fullscreen] [--windowed] [--vsync 0|1]\n"
           "       [--down VK@S] [--up VK@S] [--key VK@S] [--command ID@S] [--shot S FILE.bmp] [--trace FILE.csv]\n"
           "       [--seconds S] [--until SCORE] [--present MS] [--fast] [--silent-midi] [--native-trace] [--callbacks]\n");
    recomp_trace_help();
    return rc;
}

static int host_main(int argc, char** argv) {
    const char *game = "game", *reg = "FullTilt-registry.reg";
    char exe[MAX_PATH], args[1024] = "", line[2 * MAX_PATH + 1100];
    int run = 0;
    LARGE_INTEGER q;
    /* A log on a slow disk must not hold the game up (unbuffered, it is one write
     * a character: 30 s to load a table). Flushed at exit, crash and watchdog. */
    setvbuf(stderr, NULL, _isatty(_fileno(stderr)) ? _IONBF : _IOFBF, 1 << 16);
    setvbuf(stdout, NULL, _isatty(_fileno(stdout)) ? _IONBF : _IOFBF, 1 << 16);
    for (int i = 1; i < argc && strcmp(argv[i], "--guest"); i++) {
        int rc;
        if (!strcmp(argv[i], "--headless") && (rc = native32_headless()) >= 0) return rc;
    }
    present_load_settings();
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        int more = i + 1 < argc, n = recomp_trace_arg(argc, argv, i);
        if (n) { i += n - 1; continue; }
        if (present_arg(argc, argv, &i)) continue;
        if (!strcmp(a, "--guest")) {          /* the rest is the game's, as its command line had it */
            for (i++; i < argc; i++) strncat(args, " ", sizeof args - 1 - strlen(args)), strncat(args, argv[i], sizeof args - 1 - strlen(args));
            break;
        }
        if (!strcmp(a, "--run")) run = 1;
        else if (!strcmp(a, "--headless")) g_headless = 1, strcat(g_host_args, " --headless");
        else if (!strcmp(a, "--game") && more) game = argv[++i];
        else if (!strcmp(a, "--registry") && more) reg = argv[++i];
        else if (!strcmp(a, "--watchdog") && more) {
            g_watchdog_s = strtoul(argv[++i], NULL, 0);
            _snprintf(g_host_args + strlen(g_host_args), 32, " --watchdog %lu", g_watchdog_s);
        }
        else if (!strcmp(a, "--step") && more) { g_step_ms = atoi(argv[++i]); if (g_step_ms < 1 || g_step_ms > 100) return usage(1); }
        else if (!strcmp(a, "--present") && more) g_present_ms = atoi(argv[++i]);
        else if (!strcmp(a, "--no-sound")) g_no_sound = 1;
        else if (!strcmp(a, "--fast")) g_fast = 1;
        else if (!strcmp(a, "--silent-midi")) g_silent_midi = 1;
        else if (!strcmp(a, "--down") && more) { if (!add_event(EV_DOWN, argv[++i])) return 1; }
        else if (!strcmp(a, "--up") && more) { if (!add_event(EV_UP, argv[++i])) return 1; }
        else if (!strcmp(a, "--key") && more) {
            i++;
            if (!add_event(EV_DOWN, argv[i]) || !add_event(EV_UP, argv[i])) return 1;
            g_ev[g_nev - 1].at += 0.1;
        }
        else if (!strcmp(a, "--command") && more) { if (!add_event(EV_COMMAND, argv[++i])) return 1; }
        else if (!strcmp(a, "--dialogs") && more) { static char full[MAX_PATH]; GetFullPathNameA(argv[++i], MAX_PATH, full, NULL); g_dialogs = full; }
        else if (!strcmp(a, "--click") && more) { if (!add_event(EV_CLICK, argv[++i])) return 1; }
        else if (!strcmp(a, "--shot") && i + 2 < argc && g_nev < 512) {
            char full[MAX_PATH];
            GetFullPathNameA(argv[i + 2], MAX_PATH, full, NULL);
            g_ev[g_nev].kind = EV_SHOT, g_ev[g_nev].at = atof(argv[i + 1]), g_ev[g_nev++].file = _strdup(full);
            i += 2;
        }
        else if (!strcmp(a, "--trace") && more) {
            if (!(g_trace = fopen(argv[++i], "w"))) { fprintf(stderr, "cannot write %s\n", argv[i]); return 1; }
            setvbuf(g_trace, NULL, _IOFBF, 4 << 20);   /* no disk write in a step (some 100,000 of them) */
            fprintf(g_trace, "step,s,x,y,score\n");
        }
        else if (!strcmp(a, "--until") && more) g_until = atoi(argv[++i]);
        else if (!strcmp(a, "--seconds") && more) g_until_s = atof(argv[++i]);
        else if (!strcmp(a, "--native-trace")) native32_trace_native = 1;
        else if (!strcmp(a, "--callbacks")) native32_trace_callbacks = 1;
        else return usage(strcmp(a, "--help") && strcmp(a, "-h"));
    }
    g_scripted = g_nev > 0;
    QueryPerformanceFrequency(&q);
    g_qpf = q.QuadPart;
    QueryPerformanceCounter(&q);
    g_t0 = q.QuadPart;
    GetFullPathNameA(game, MAX_PATH, g_root, NULL);
    GetFullPathNameA(reg, MAX_PATH, g_registry, NULL);
    _snprintf(g_prog_dir, sizeof g_prog_dir - 1, "%s%s", g_root, PROG_DIR);
    _snprintf(exe, sizeof exe - 1, "%s\\" PROG_EXE, g_prog_dir);
    exe[sizeof exe - 1] = 0;
    native32_hold_image(exe, EXE_BASE);

    native32_init();
    present_dpi_aware();
    timeBeginPeriod(1);
    g_main_thread = GetCurrentThreadId();

    static const struct { const char* name; void* fn; } redir[] = {
        { "WinExec", (void*)ft_WinExec }, { "ExitProcess", (void*)ft_ExitProcess },
        { "MessageBoxA", (void*)ft_MessageBoxA }, { "FindWindowA", (void*)ft_FindWindowA },
        { "GetDC", (void*)ft_GetDC }, { "ReleaseDC", (void*)ft_ReleaseDC },
        { "BeginPaint", (void*)ft_BeginPaint }, { "EndPaint", (void*)ft_EndPaint },
#if TABLE
        { "OutputDebugStringA", (void*)ft_OutputDebugStringA },
        { "DirectSoundCreate", (void*)ft_DirectSoundCreate }, { "timeGetTime", (void*)ft_timeGetTime }, { "CreateWindowExA", (void*)ft_CreateWindowExA },
        { "InvalidateRect", (void*)ft_InvalidateRect }, { "StretchDIBits", (void*)ft_StretchDIBits },
        { "MoveWindow", (void*)ft_MoveWindow }, { "SetWindowPos", (void*)ft_SetWindowPos },
        { "GetClientRect", (void*)ft_GetClientRect }, { "GetWindowRect", (void*)ft_GetWindowRect },
        { "GetSystemMetrics", (void*)ft_GetSystemMetrics }, { "SetMenu", (void*)ft_SetMenu },
        { "ChangeDisplaySettingsA", (void*)ft_ChangeDisplaySettingsA },
        { "PeekMessageA", (void*)ft_PeekMessageA }, { "GetMessageA", (void*)ft_GetMessageA },
        { "midiStreamOpen", (void*)ft_midiStreamOpen }, { "midiStreamOut", (void*)ft_midiStreamOut },
#endif
    };
    for (int i = 0; i < (int)(sizeof redir / sizeof redir[0]); i++) native32_redirect(redir[i].name, redir[i].fn);
    native32_palette_device();           /* the game was made for a 256-colour desktop */
    registry_make(g_registry);
    if (!native32_registry(g_registry)) { fprintf(stderr, "cannot read or write %s\n", g_registry); return 1; }
    _snprintf(line, sizeof line - 1, "\"%s\"%s", exe, args);
    line[sizeof line - 1] = 0;
    native32_set_command_line(line);
    if (TABLE) screen_make();
    AddVectoredExceptionHandler(0, crash);
    printf("Full Tilt! recomp host, " PROG_NAME ": %u lifted functions, %s\n", recomp_dispatch_count, line);
    if (native32_modules_map(g_prog_dir, g_prog_dir, g_mods, 1) != 1) { fprintf(stderr, "cannot map %s\n", exe); return 1; }
    if (!engine_ok()) { fprintf(stderr, "not the " PROG_EXE " this was built from\n"); return 1; }
    int missing = native32_modules_bind(NULL, 0);
    if (missing) fprintf(stderr, "warning: %d imports unresolved\n", missing);
    IMAGE_NT_HEADERS32* nt = (IMAGE_NT_HEADERS32*)(uintptr_t)(EXE_BASE + MEM32(EXE_BASE + 0x3C));
    uint32_t entry = EXE_BASE + nt->OptionalHeader.AddressOfEntryPoint;
    if (!run) { printf("(dry run: mapped and bound; --run enters 0x%08X)\n", entry); return missing ? 1 : 0; }
    if (!SetCurrentDirectoryA(g_prog_dir)) { fprintf(stderr, "cannot enter %s\n", g_prog_dir); return 1; }
    if (g_watchdog_s) CloseHandle(CreateThread(NULL, 0, watchdog, NULL, 0, NULL));
    script_sort();
    if (g_dialogs) CloseHandle(CreateThread(NULL, 0, dialog_script, NULL, 0, NULL));
    if (!TABLE && g_nev) CloseHandle(CreateThread(NULL, 0, launcher_script, NULL, 0, NULL));
    if (!native32_attach_imports(EXE_BASE)) return 1;
    native32_call_guest(entry, 0, NULL);
    ft_ExitProcess(g_eax);
    return 0;
}

/* Lifted code runs on the host's C stack and nests deeply, so it gets 16 MB on
 * a thread of its own; the first thread is linked with 256 KB (CMakeLists.txt)
 * so its stack fits below the image (native32_hold_image). */
static int g_argc;
static char** g_argv;
static DWORD WINAPI host_thread(LPVOID unused) { (void)unused; return (DWORD)host_main(g_argc, g_argv); }

int main(int argc, char** argv) {
    DWORD code = 1;
    g_argc = argc;
    g_argv = argv;
    HANDLE t = CreateThread(NULL, 16u << 20, host_thread, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!t) return 1;
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &code);
    return (int)code;
}
