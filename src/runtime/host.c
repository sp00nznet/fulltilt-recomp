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
#include <dwmapi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "native32.h"
#include "recomp_trace.h"
#include "present/present_int.h"

#define EXE_BASE 0x00400000u
#ifdef PROG_LAUNCHER
#define TABLE 0
#else
#define TABLE 1
#endif

static void game_menu(void* m);
static void game_command(int id);
present_hooks present_title = {
    .name = PROG_TITLE, .ini = "FullTilt.ini", .section = "display", .scale = PRESENT_SHARP,
#if TABLE
    .menu = game_menu, .command = game_command,
#endif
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
#define TABLE_FLIPPERS 0x132            /* -> the flippers, the same way */
#define TABLE_PARTS 0x12A               /* -> everything on the table */
#define TABLE_INPLAY 0x192              /* balls in play */
#define TABLE_TILTED 0x1B2
#define BALL_ON 0x05
#define BALL_X  0x9F
#define BALL_Y  0xA3
#define BALL_Z  0xA7
#define BALL_DY 0xBB                    /* where it goes, 1 long; y grows towards the player */
#define FLIPPER_EDGE 0x7A               /* -> what the ball meets: its box (y most, y least, x least, x most) ... */
#define EDGE_YMAX 0xED
#define EDGE_YMIN 0xE9
#define EDGE_XMIN 0xF1
#define EDGE_XMAX 0xF5
#define EDGE_ANGLE 0x49                 /* ... and its angle now */
#define FLIPPER_PICTURE 0x76            /* the one of its pictures that is drawn */
#define PLUNGER_PULL 0x66               /* how far it is pulled, up to ... */
#define PLUNGER_MOST 0x7A
#define PLUNGER_STEP 0x7E               /* what its timer adds each time */
#define PLUNGER_AUTO 0x96               /* not the player's */
/* The keys in use (F8 changes them). */
#define K_LEFT    MEM32(OPERAND(0x412185u))
#define K_RIGHT   MEM32(OPERAND(0x4121A7u))
#define K_PLUNGER MEM32(OPERAND(0x4121EDu))
#define K_BUMP_L  MEM32(OPERAND(0x41220Fu))
#define K_BUMP_R  MEM32(OPERAND(0x41223Fu))
#define K_BUMP_UP MEM32(OPERAND(0x41226Fu))
/* Its routines: thiscall, no arguments. */
#define FN_FLIPPER_DRAW 0x407CD0u
#define FN_RENDER       0x41C820u
#define FN_PLUNGER_MSG  0x418950u
#define FN_NUDGE_ON     0x401160u       /* the mouse nudge (F8) takes the mouse, if it is switched on ... */
#define FN_NUDGE_OFF    0x4010C0u       /* ... and gives it back */
#define V_NUDGING       OPERAND(0x401162u)

static int engine_ok(void) {
    if (!TABLE) return 1;
    return MEM16(0x422492u) == 0x052B && MEM8(0x411AEFu) == 0xA1 && MEM8(0x420FEEu) == 0xA1 &&
           MEM16(0x42102Au) == 0xBF0F && MEM16(0x421023u) == 0xBF0F &&
           MEM32(FN_FLIPPER_DRAW) == 0x418B5756 && MEM32(FN_RENDER) == 0xA11CEC83 && MEM8(FN_PLUNGER_MSG) == 0x83 &&
           MEM16(FN_NUDGE_ON) == 0x3D83 && MEM16(FN_NUDGE_OFF) == 0x3D83 &&
           MEM16(0x412183u) == 0x353B && MEM16(0x4121A5u) == 0x353B && MEM16(0x4121EBu) == 0x353B &&
           MEM16(0x41220Du) == 0x353B && MEM16(0x41223Du) == 0x353B && MEM16(0x41226Du) == 0x353B;
}

static uint32_t table_ptr(void) { return MEM32(V_TABLE); }
static int score_now(void) {
    uint32_t t = table_ptr(), s = t ? MEM32(t + TABLE_SCORE) : 0;
    return s ? (int)MEM32(s) : -1;
}
/* The ith of one of the table's lists (TABLE_*); 0 past its end. */
static uint32_t part(int list, uint32_t i) {
    uint32_t t = table_ptr(), l = t ? MEM32(t + list) : 0;
    return l && i < MEM32(l + 4) ? MEM32(l + 8 + 4 * i) : 0;
}
/* The first ball in play; 0 if there is none. */
static uint32_t ball_now(void) {
    for (uint32_t i = 0, b; (b = part(TABLE_BALLS, i)); i++) if (MEM8(b + BALL_ON)) return b;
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
static void remember(void);
static void screen_present(void);
static void keys_now(void);
static int picture_due(double now);
static int g_classic;                    /* --classic: as it was in 1996, none of our extras */
static double g_due;                     /* when the last step was due (real ms) */

static DWORD WINAPI ft_timeGetTime(void) {
    DWORD last = TABLE && GetCurrentThreadId() == g_main_thread ? MEM32(V_LAST) : 0;
    if (!last) return 1000 + (DWORD)(real_ms() - g_epoch);
    DWORD now = last + g_step_ms;
    if (now == g_asked) return now;      /* asked twice in a pass */
    g_asked = now;
    if (!g_fast) {
        double due = g_epoch + (double)(now - 1000), t;
        while ((t = real_ms()) < due) {
            if (due - t > 1 && picture_due(t)) screen_present();
            else if (due - t > 1.5) Sleep(1);
            else YieldProcessor();
        }
        g_due = due;
        g_late_ms = t - due;
        if (t - due > LATE_MS) {
            if (InterlockedIncrement(&g_dropped) <= 8) printf("[stall] %.0f ms at %.2f s of game time\n", t - due, (now - g_loop0) / 1000.0);
            g_due = t;
            g_epoch += t - due;
            g_lost_ms += t - due;
        }
        if (!g_real0) g_real0 = t;
        g_real1 = t;
        if (!g_classic) keys_now();
    }
    remember();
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
static int g_present_ms;                 /* --present MS: the least time between pictures (0: a refresh, or 8 ms) */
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
    present_ini_set_int(present_title.section, "fullscreen", on);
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

/* ---- smoother motion --------------------------------------------------------
 * The game moves the ball 125 times a second. A picture shows the moment one
 * step before now: the balls and the flippers between where the last two steps
 * left them, at the time the picture is for. They are put there, drawn by the
 * game's own routines, and put back, so the steps never see it (the checks
 * compare the ball's path with and without). The game itself redraws one
 * flipper a step, in turn; here both are up to date in every picture. */
#define ID_SMOOTH 0x7001
static int g_smooth = 1;
static struct { uint32_t it; float x, y; } g_was[32], g_fwas[8];
static LONG g_drawn_step = -1;
static float g_shown_x, g_shown_y;       /* --pictures FILE.csv: where each picture drew the first ball */
static FILE* g_pictures;

static void remember(void) {             /* before each step */
    uint32_t p;
    if (!g_smooth || !g_wnd) return;
    for (uint32_t i = 0; i < 32; i++) {
        p = part(TABLE_BALLS, i);
        g_was[i].it = p && MEM8(p + BALL_ON) ? p : 0;
        if (g_was[i].it) g_was[i].x = MEMF(p + BALL_X), g_was[i].y = MEMF(p + BALL_Y);
    }
    for (uint32_t i = 0; i < 8; i++)
        if ((g_fwas[i].it = part(TABLE_FLIPPERS, i))) g_fwas[i].x = MEMF(MEM32(g_fwas[i].it + FLIPPER_EDGE) + EDGE_ANGLE);
}

static void call_this(uint32_t fn, uint32_t it) {
    mach_enter();                        /* this thread's registers are in the globals only inside it */
    g_ecx = it;
    native32_call_guest(fn, 0, NULL);
    mach_leave();
}

static void between(void) {
    static double shown = 1;
    uint32_t p;
    double a = g_fast ? 1 : (real_ms() - g_due) / g_step_ms;
    a = a < 0 ? 0 : a > 1 ? 1 : a;
    if (!g_smooth || !g_loop0 || (a == 1 && shown == 1 && g_drawn_step == g_steps)) return;
    shown = a;
    g_drawn_step = g_steps;
    for (uint32_t i = 0; i < 32 && (p = part(TABLE_BALLS, i)); i++) {
        if (!MEM8(p + BALL_ON)) continue;
        float x = MEMF(p + BALL_X), y = MEMF(p + BALL_Y), z = MEMF(p + BALL_Z);
        float dx = x - g_was[i].x, dy = y - g_was[i].y;
        if (g_was[i].it == p && dx * dx + dy * dy < 1)      /* further: it was put there (a new ball, a hole) */
            MEMF(p + BALL_X) = (float)(g_was[i].x + dx * a), MEMF(p + BALL_Y) = (float)(g_was[i].y + dy * a);
        if (!i) g_shown_x = MEMF(p + BALL_X), g_shown_y = MEMF(p + BALL_Y);
        call_this(MEM32(MEM32(p) + 0x20), p);
        MEMF(p + BALL_X) = x, MEMF(p + BALL_Y) = y, MEMF(p + BALL_Z) = z;
    }
    for (uint32_t i = 0; i < 8 && (p = part(TABLE_FLIPPERS, i)); i++) {
        uint32_t e = MEM32(p + FLIPPER_EDGE);
        float now = MEMF(e + EDGE_ANGLE);
        if (g_fwas[i].it == p) MEMF(e + EDGE_ANGLE) = (float)(g_fwas[i].x + (now - g_fwas[i].x) * a);
        call_this(FN_FLIPPER_DRAW, p);
        MEMF(e + EDGE_ANGLE) = now;
    }
    call_this(FN_RENDER, 0);
}

/* Smooth: one picture a refresh, handed over just before it (a picture made
 * early only waits, and Present would hold the steps up). */
static double g_next_picture, g_draw_ms = 1;
static int picture_due(double now) {
    return g_wnd && g_loop0 && g_smooth && !g_classic && now >= g_next_picture;
}
static void next_picture(void) {
    DWM_TIMING_INFO ti = { sizeof ti };
    double now = real_ms(), period = g_present_ms ? g_present_ms : 8, vb = g_next_picture, lead = 0;
    if (!g_present_ms && SUCCEEDED(DwmGetCompositionTimingInfo(NULL, &ti)) && ti.qpcRefreshPeriod) {
        period = (double)ti.qpcRefreshPeriod * 1000 / g_qpf;
        vb = (double)((LONGLONG)ti.qpcVBlank - g_t0) * 1000 / g_qpf;
        lead = g_draw_ms + 1.5 < period * 0.75 ? g_draw_ms + 1.5 : period * 0.75;
    }
    g_next_picture = vb - lead + period * ceil((now + period / 2 - (vb - lead)) / period);
}

static void latency_drawn(void), latency_step(void);

static void screen_present(void) {
    static int full = -1;
    double now = real_ms();
    if (!g_wnd || !IsWindowVisible(g_wnd)) return;
    if (g_smooth && g_loop0 ? now < g_next_picture : now - g_presented_at < (g_present_ms ? g_present_ms : 8)) return;
    /* Behind the clock (or --fast): the steps come first, down to 10 pictures a second. */
    if ((g_fast || g_late_ms > g_step_ms) && now - g_presented_at < 100) return;
    screen_palette();
    between();
    if (!InterlockedExchange(&g_dirty, 0)) { next_picture(); return; }
    g_presented_at = now;
    if (g_pictures) {
        uint32_t p = g_loop0 ? part(TABLE_BALLS, 0) : 0;
        if (p && !g_smooth) g_shown_x = MEMF(p + BALL_X), g_shown_y = MEMF(p + BALL_Y);
        fprintf(g_pictures, "%.3f,%.6g,%.6g\n", now - g_epoch + 1000 - g_loop0, p ? g_shown_x : 0, p ? g_shown_y : 0);
    }
    GdiFlush();
    InterlockedIncrement(&g_presents);
    present_frame f = { g_px, frame_w(), frame_h(), 8, MAX_W, g_pal, 0, 0 };
    int first = !g_game_proc;
    present_show(g_wnd, &f);
    latency_drawn();
    double took = real_ms() - now;
    g_draw_ms += ((took < 12 ? took : 12) - g_draw_ms) / 16;
    next_picture();
    if (first) {
        g_game_proc = (WNDPROC)present_swap_game_proc((void*)game_side);
        if (g_classic) {                  /* the window as large as the table, as it was */
            RECT r = { 0, 0, f.w, f.h }, at;
            GetWindowRect(g_wnd, &at);
            AdjustWindowRect(&r, GetWindowLongA(g_wnd, GWL_STYLE), TRUE);
            SetWindowPos(g_wnd, NULL, at.left, at.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOMOVE);
        }
    }
    if (full != g_present.fullscreen) {   /* no menu bar in full screen: it is in the settings menu then */
        full = g_present.fullscreen;
        if (!g_menu) g_menu = GetMenu(g_wnd);
        SetMenu(g_wnd, full ? NULL : g_menu);
        InterlockedExchange(&g_dirty, 1);
    }
}

/* ---- the settings menu's own part: smooth motion, and the game's menu bar --- */
static void menu_copy(HMENU to, HMENU from) {
    for (int i = 0, n = GetMenuItemCount(from); i < n; i++) {
        char text[128] = "";
        HMENU sub = GetSubMenu(from, i);
        UINT st = GetMenuState(from, i, MF_BYPOSITION), id = GetMenuItemID(from, i);
        GetMenuStringA(from, i, text, sizeof text, MF_BYPOSITION);
        if (sub) {
            HMENU mine = CreatePopupMenu();
            menu_copy(mine, sub);
            AppendMenuA(to, MF_POPUP, (UINT_PTR)mine, text);
        } else if (st & MF_SEPARATOR) AppendMenuA(to, MF_SEPARATOR, 0, NULL);
        else AppendMenuA(to, MF_STRING | (st & (MF_CHECKED | MF_GRAYED | MF_DISABLED)), id, text);
    }
}
static void game_menu(void* m) {
    AppendMenuA(m, MF_STRING | (g_smooth ? MF_CHECKED : 0), ID_SMOOTH, "Smooth motion");
    if (!g_menu) g_menu = GetMenu(g_wnd);
    if (!g_menu) return;
    AppendMenuA(m, MF_SEPARATOR, 0, NULL);
    SendMessageA(g_wnd, WM_INITMENU, (WPARAM)g_menu, 0);
    menu_copy(m, g_menu);
}
static void game_command(int id) {
    if (id == ID_SMOOTH) {
        g_smooth ^= 1;
        g_next_picture = 0;
        present_ini_set_int(present_title.section, "smooth", g_smooth);
    } else PostMessageA(g_wnd, WM_COMMAND, id, 0);
}

/* ---- the pad ----------------------------------------------------------------
 * controller.ini (present/pad.c) gives its inputs a key, or JOY1 to JOY6: the
 * game's six controls, whatever keys F8 has given them, straight into the next
 * step. A bump by the pad is a tap: the game counts how long its key is held,
 * and a quarter of a second is a tilt, which a stick is hard not to do. The
 * plunger can also be pulled by a stick, as far as the stick goes: the game
 * keeps how far it is pulled as a number, which its key only counts up. */
static const char k_pad[] =
    "; Full Tilt! - what each input of an Xbox controller does. A key (Z, F3, UPARROW...), NONE, or\n"
    "; JOY1 left flipper, JOY2 right flipper, JOY3 plunger (held, let go),\n"
    "; JOY4, JOY5, JOY6 bump the table from the left, the right, below\n"
    "lt = JOY1\nlb = JOY1\nrt = JOY2\nrb = JOY2\n"
    "a = JOY3            ; the right stick pulls the plunger too (FullTilt.ini, [pad] plunger=right_stick, left_stick or none)\n"
    "stick_left = JOY5\nstick_right = JOY4\nstick_up = JOY6\n"
    "dpad_left = JOY5\ndpad_right = JOY4\ndpad_up = JOY6\n"
    "start = F3          ; pause\nback = F2           ; new game\n"
    "trigger_press = 40  ; of 255: how far a trigger is a press\n";
#define BUMP_MS 100
static int g_plunger_stick;              /* 0 none, 1 left, 2 right */
static volatile LONG g_pull, g_pad_down; /* the stick, 0..1000; the JOYs held, a bit each */
static void key(int vk, int down);

static void pad_sticks(const present_pad* p, unsigned buttons) {   /* on the pad's thread */
    float y = g_plunger_stick == 1 ? p->ly : g_plunger_stick == 2 ? p->ry : 0;
    InterlockedExchange(&g_pull, y < 0.15f ? 0 : (LONG)((y - 0.15f) / 0.85f * 1000));
    InterlockedExchange(&g_pad_down, (LONG)buttons);
}

static void pad_step(int ms) {
    static int held[6], since[6], was;   /* the key it pressed, 0 none */
    int vk[6] = { (int)K_LEFT, (int)K_RIGHT, (int)K_PLUNGER, (int)K_BUMP_L, (int)K_BUMP_R, (int)K_BUMP_UP }, now = g_pad_down;
    for (int k = 0; k < 6; k++) {
        int on = now >> k & 1;
        if (held[k] && (k < 3 ? !on : ms - since[k] >= BUMP_MS)) key(held[k], 0), held[k] = 0;
        else if (!held[k] && on && !(was >> k & 1)) key(held[k] = vk[k], 1), since[k] = ms;
    }
    was = now;
}

static void plunger_step(void) {
    enum { PAST = 10 };                  /* steps: the pull it is let go from; a stick takes some to spring back */
    static LONG past[PAST];
    static int n, pulling;
    LONG now = g_pull, most = now;
    if (!now && !pulling) return;
    uint32_t p;
    for (uint32_t i = 0; ; i++) {
        if (!(p = part(TABLE_PARTS, i))) return;
        if (MEM32(MEM32(p) + 4) == FN_PLUNGER_MSG && !MEM32(p + PLUNGER_AUTO)) break;
    }
    if (!pulling) { pulling = 1; memset(past, 0, sizeof past); key(K_PLUNGER, 1); }
    past[n++ % PAST] = now;
    for (int i = 0; i < PAST; i++) if (past[i] > most) most = past[i];
    float full = MEMF(p + PLUNGER_MOST) * 0.999f;   /* at the end its timer stops, and it would not follow back */
    if (now) {
        float pull = full * now / 1000 - MEMF(p + PLUNGER_STEP);
        MEMF(p + PLUNGER_PULL) = pull > 0 ? pull : 0;
    } else {
        MEMF(p + PLUNGER_PULL) = full * most / 1000;
        printf("[plunger] let go at %ld of 1000\n", most);
        key(K_PLUNGER, 0);
        pulling = 0;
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
/* The mouse nudge keeps the pointer at a point of the table: where the window shows it. */
static BOOL WINAPI ft_ClientToScreen(HWND h, LPPOINT p) {
    if (ours(h) && g_game_proc) {
        present_frame f = { g_px, frame_w(), frame_h(), 8, MAX_W, g_pal, 0, 0 };
        present_rect r;
        int cw, ch;
        present_client(&cw, &ch);
        present_fit(cw, ch, &f, g_present.scale, &r);
        p->x = r.left + (2 * p->x + 1) * (r.right - r.left) / (2 * f.w);
        p->y = r.top + (2 * p->y + 1) * (r.bottom - r.top) / (2 * f.h);
    }
    return ClientToScreen(h, p);
}
static BOOL WINAPI ft_SetMenu(HWND h, HMENU m) { return ours(h) && g_game_proc ? TRUE : SetMenu(h, m); }

static BOOL WINAPI ft_PeekMessageA(LPMSG m, HWND h, UINT lo, UINT hi, UINT flags) {
    for (;;) {
        if (TABLE) latency_step(), screen_present();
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
        if (TABLE && g_wnd) { g_presented_at = g_next_picture = 0; screen_present(); }
        BOOL r = GetMessageA(m, h, lo, hi);
        if (r <= 0 || !TABLE || !present_takes_message(m)) return r;
        TranslateMessage(m);
        DispatchMessageA(m);
    }
}

/* The game empties its queue, waits for the step's time and takes the step: a
 * key pressed in the wait would sit out that step. These go in at once. */
static void keys_now(void) {
    MSG m;
    if (!g_game_proc || GetForegroundWindow() != g_wnd) return;
    while (PeekMessageA(&m, g_wnd, WM_KEYFIRST, WM_KEYLAST, PM_NOREMOVE)) {
        uint32_t k = (uint32_t)m.wParam;
        if ((m.message != WM_KEYDOWN && m.message != WM_KEYUP) ||
            (k != K_LEFT && k != K_RIGHT && k != K_PLUNGER && k != K_BUMP_L && k != K_BUMP_R && k != K_BUMP_UP)) break;
        if (PeekMessageA(&m, g_wnd, WM_KEYFIRST, WM_KEYLAST, PM_REMOVE)) DispatchMessageA(&m);
    }
    while (PeekMessageA(&m, g_wnd, WM_LBUTTONDOWN, WM_RBUTTONUP, PM_REMOVE)) DispatchMessageA(&m);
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
    printf(" [smooth %d, %s, full screen %d, classic %d]", g_smooth, present_scale_name(g_present.scale), g_present.fullscreen, g_classic);
    printf("; %ld pictures, %ld stalls (%.0f ms), paused %.0f ms, %ld music blocks; score %d\n", g_presents, g_dropped, g_lost_ms, g_paused_ms, g_midi_blocks, score_now());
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
enum { EV_DOWN, EV_UP, EV_COMMAND, EV_SHOT, EV_CLICK, EV_MOUSE, EV_PAD, EV_MENU };
typedef struct { int kind, x, y; short pad[7]; double at; const char* file; int done; } event_t;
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

/* --events: what the table says (its texts are read as they are shown), the
 * balls in play, the tilt. */
static int g_events;
static double game_s(void) { return g_loop0 ? (double)(MEM32(V_LAST) - g_loop0) / 1000 : 0; }
static int WINAPI ft_LoadStringA(HINSTANCE hi, UINT id, LPSTR to, int n) {
    int r = LoadStringA(hi, id, to, n);
    if (g_events && r > 0 && g_loop0) {
        char line[256];
        _snprintf(line, sizeof line - 1, "%s", to);
        line[sizeof line - 1] = 0;
        for (char* c = line; *c; c++) if (*c == '\n' || *c == '\r') *c = '/';
        printf("[say] %.2f s, %d: %s\n", game_s(), score_now(), line);
    }
    return r;
}
static void events(void) {
    static int balls = -1, tilt;
    uint32_t t = table_ptr();
    int on = 0;
    for (uint32_t i = 0, b; (b = part(TABLE_BALLS, i)); i++) on += MEM8(b + BALL_ON) != 0;
    if (on != balls) printf("[balls] %.2f s, %d: %d on the table, %u in play\n", game_s(), score_now(), on, MEM32(t + TABLE_INPLAY));
    balls = on;
    if ((int)MEM32(t + TABLE_TILTED) != tilt) printf("[tilt] %.2f s: %d\n", game_s(), tilt = MEM32(t + TABLE_TILTED));
}

/* --auto SEED: it plays by itself, for the checks. A ball in a flipper's reach
 * and coming down gets a flip, somewhere in the reach; the plunger is pulled
 * and let go every few seconds. It sees the balls, and has only the keys. */
static unsigned g_auto;
static int roll(int n) { g_auto = g_auto * 1103515245u + 12345u; return (int)((g_auto >> 16) % (unsigned)n); }
static void autoplay(int ms) {
    static int until[3], down[3], reach[2] = { 50, 50 }, played;
    if ((int)MEM32(table_ptr() + TABLE_INPLAY) > 0) played = ms;
    if (ms - played > 15000) played = ms, PostMessageA(g_wnd, WM_COMMAND, 0x65, 0);   /* the game is over: another */
    int want[2] = { 0, 0 }, vk[3] = { (int)K_LEFT, (int)K_RIGHT, (int)K_PLUNGER };
    for (uint32_t i = 0, p; (p = part(TABLE_FLIPPERS, i)); i++) {
        uint32_t e = MEM32(p + FLIPPER_EDGE);
        float x0 = MEMF(e + EDGE_XMIN), x1 = MEMF(e + EDGE_XMAX), y0 = MEMF(e + EDGE_YMIN), y1 = MEMF(e + EDGE_YMAX);
        int side = x0 + x1 < 0;          /* x grows to the left */
        for (uint32_t j = 0, b; (b = part(TABLE_BALLS, j)); j++) {
            float x = MEMF(b + BALL_X), y = MEMF(b + BALL_Y);
            if (MEM8(b + BALL_ON) && x > x0 && x < x1 && y < y1 && y > y0 + (y1 - y0) * reach[side] / 100 && MEMF(b + BALL_DY) > -0.1f)
                want[side] = 1;
        }
    }
    if (!roll(500)) want[roll(2)] = 1;    /* and one now and then: "Yes [Left] No [Right]" */
    for (int k = 0; k < 3; k++) {
        if (ms < until[k] || (k < 2 && !down[k] && !want[k])) continue;
        down[k] ^= 1;
        key(vk[k], down[k]);
        until[k] = ms + (k == 2 ? down[k] ? 300 + roll(1500) : 1500 + roll(1500) : down[k] ? 100 + roll(200) : 60);
        if (k < 2 && !down[k]) reach[k] = 10 + roll(60);
    }
}

/* --latency N: how long a press of the left flipper's key takes. Another
 * thread presses it N times, any time; seen here are the flipper's first move
 * (a step), its first other picture drawn by the game (what the game itself
 * would have put on the screen) and the first handed to the presenter. */
static int g_latency, g_lat_pad;          /* --latency-pad N: with tools/fakepad.c's left trigger */
static volatile LONG g_lat_at;           /* 0 nothing, 1 pressed, 2 moved, 3 drawn */
static double g_lat_t0, g_lat[3][3];     /* move, drawn, presented: sum, least, most */
static int g_lat_n;
static float g_lat_rest;
static uint32_t g_lat_picture;
static uint32_t left_flipper(void) {
    for (uint32_t i = 0, p; (p = part(TABLE_FLIPPERS, i)); i++) {
        uint32_t e = MEM32(p + FLIPPER_EDGE);
        if (MEMF(e + EDGE_XMIN) + MEMF(e + EDGE_XMAX) > 0) return p;
    }
    return 0;
}
/* Tests on a shared desktop: another program in front takes the keys, pauses
 * this one and spoils its times. So no input is sent, and the run ends (5),
 * unless the window in front is ours. Not in a hidden session or --headless:
 * nothing is in front there. */
static void ours_in_front(void) {
    char name[64] = "";
    DWORD pid = 0;
    HWND w = GetForegroundWindow();
    if (g_headless || g_fast || !w) return;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId()) return;
    GetWindowTextA(w, name, sizeof name);
    printf("[front] step %ld: \"%s\" is in front, not this window: the run is void\n", g_steps, name);
    fflush(NULL);
    TerminateProcess(GetCurrentProcess(), 5);
}
static void lat_note(int k) {
    double ms = real_ms() - g_lat_t0, *l = g_lat[k];
    l[0] += ms;
    if (!g_lat_n || ms < l[1]) l[1] = ms;
    if (ms > l[2]) l[2] = ms;
}
static void pad_set(const short* v);
static DWORD WINAPI latency_thread(LPVOID unused) {
    (void)unused;
    while (!g_loop0) Sleep(50);
    Sleep(3000);
    for (int i = 0; i < g_latency; i++) {
        uint32_t p = left_flipper();
        LARGE_INTEGER q;
        QueryPerformanceCounter(&q);
        for (double t = real_ms() + (q.QuadPart % 8000) / 1000.0; real_ms() < t; ) ;
        g_lat_rest = MEMF(MEM32(p + FLIPPER_EDGE) + EDGE_ANGLE);
        g_lat_picture = MEM32(p + FLIPPER_PICTURE);
        ours_in_front();
        g_lat_t0 = real_ms();
        InterlockedExchange(&g_lat_at, 1);
        if (g_lat_pad) pad_set((const short[7]){ 0, 255 });
        else PostMessageA(g_wnd, WM_KEYDOWN, K_LEFT, 1);
        Sleep(200);
        if (g_lat_pad) pad_set((const short[7]){ 0 });
        else PostMessageA(g_wnd, WM_KEYUP, K_LEFT, 0xC0000001);
        Sleep(400);
    }
    static const char* const what[3] = { "moves", "drawn by the game", "with the presenter" };
    for (int k = 0; k < 3; k++)
        printf("[latency] %-18s %5.1f ms (%.1f to %.1f), %d presses\n", what[k], g_lat[k][0] / (g_lat_n ? g_lat_n : 1), g_lat[k][1], g_lat[k][2], g_lat_n);
    printf("[latency] a picture took %.1f ms to draw and hand over\n", g_draw_ms);
    return 0;
}
static void latency_step(void) {         /* after a step */
    uint32_t p = g_lat_at ? left_flipper() : 0;
    if (!p) return;
    if (g_lat_at == 1 && MEMF(MEM32(p + FLIPPER_EDGE) + EDGE_ANGLE) != g_lat_rest) lat_note(0), g_lat_at = 2;
    if (g_lat_at == 2 && MEM32(p + FLIPPER_PICTURE) != g_lat_picture) lat_note(1), g_lat_at = 3;
}
static void latency_drawn(void) {        /* a picture was handed over */
    latency_step();
    if (g_lat_at == 3) lat_note(2), g_lat_n++, g_lat_at = 0;
}

/* --pad B,LT,RT,LX,LY,RX,RY@S: the controller of tools/fakepad.c, as XInput has it. */
typedef struct { WORD buttons; BYTE lt, rt; SHORT lx, ly, rx, ry; } fake_pad_t;
static void pad_set(const short* v) {
    HMODULE x = LoadLibraryA("xinput1_4.dll");
    volatile fake_pad_t* p = x ? (void*)GetProcAddress(x, "fake_pad") : NULL;
    if (!p) { printf("[pad] no tools/fakepad.c here\n"); return; }
    p->buttons = (WORD)v[0], p->lt = (BYTE)v[1], p->rt = (BYTE)v[2], p->lx = v[3], p->ly = v[4], p->rx = v[5], p->ry = v[6];
}

/* --menu ID@S: the settings menu (F10), as a player gets to it: its items into
 * the log, then the arrow keys down to the one with this ID, and Enter. */
static int menu_find(HMENU m, UINT id, int depth, char* keys) {
    int found = 0;
    for (int i = 0, at = 0, n = GetMenuItemCount(m); i < n; i++) {
        char text[128] = "";
        UINT st = GetMenuState(m, i, MF_BYPOSITION);
        HMENU sub = GetSubMenu(m, i);
        GetMenuStringA(m, i, text, sizeof text, MF_BYPOSITION);
        if (!sub && (st & MF_SEPARATOR)) continue;
        printf("[menu] %*s%s%s%s\n", depth * 4, "", st & MF_CHECKED && !sub ? "* " : "", text, sub ? " >" : "");
        char mine[64] = "";
        int hit = sub ? menu_find(sub, id, depth + 1, mine) : GetMenuItemID(m, i) == id;
        if (hit && !found) {
            found = 1;
            for (int k = 0; k < at + (depth == 0); k++) strcat(keys, "D");
            strcat(keys, sub ? "R" : "E");
            strcat(keys, mine);
        }
        at++;
    }
    return found;
}
static DWORD WINAPI menu_script(LPVOID id) {
    HWND w = NULL;
    HMENU m = NULL;
    char keys[128] = "";
    PostMessageA(g_wnd, WM_SYSKEYDOWN, VK_F10, 1);
    for (int i = 0; i < 40 && !m; i++) {
        Sleep(50);
        DWORD pid = 0;
        w = FindWindowA("#32768", NULL);
        if (w) GetWindowThreadProcessId(w, &pid);
        if (pid == GetCurrentProcessId()) m = (HMENU)SendMessageA(w, 0x01E1 /* MN_GETHMENU */, 0, 0);
    }
    if (!m) { printf("[menu] it did not open\n"); return 0; }
    int hit = menu_find(m, (UINT)(UINT_PTR)id, 0, keys);
    printf("[menu] %u: %s\n", (UINT)(UINT_PTR)id, hit ? keys : "not there");
    if (!hit) strcpy(keys, "X");
    for (char* k = keys; *k; k++) {
        PostMessageA(g_wnd, WM_KEYDOWN, *k == 'D' ? VK_DOWN : *k == 'R' ? VK_RIGHT : *k == 'E' ? VK_RETURN : VK_ESCAPE, 1);
        Sleep(60);
    }
    return 0;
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
static int g_set[16][2], g_nset;         /* --set ID=N: a list's Nth entry picked, a box ticked (once) */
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
            for (int k = 0; k < g_nset; k++) {
                HWND c = GetDlgItem(dlg, g_set[k][0]);
                char kind[16] = "", now[64] = "";
                if (!c || g_set[k][1] < 0) continue;
                GetClassNameA(c, kind, sizeof kind);
                if (!strcmp(kind, "ComboBox")) {
                    SendMessageA(c, CB_SETCURSEL, g_set[k][1], 0);
                    SendMessageA(dlg, WM_COMMAND, MAKEWPARAM(g_set[k][0], CBN_SELCHANGE), (LPARAM)c);
                    SendMessageA(c, WM_GETTEXT, sizeof now, (LPARAM)now);
                } else if ((SendMessageA(c, BM_GETCHECK, 0, 0) == BST_CHECKED) != g_set[k][1]) SendMessageA(c, BM_CLICK, 0, 0);
                printf("[dialog] %d set to %d %s\n", g_set[k][0], g_set[k][1], now);
                g_set[k][1] = -1;
            }
            for (HWND e = NULL; (e = FindWindowExA(dlg, e, "Edit", NULL)); )   /* a name for the high scores */
                if (IsWindowVisible(e) && IsWindowEnabled(e) && !(GetWindowLongA(e, GWL_STYLE) & ES_READONLY)) SetWindowTextA(e, "Tester");
            RECT r;
            CURSORINFO ci = { sizeof ci };
            GetWindowRect(dlg, &r); GetCursorInfo(&ci);
            HWND top = WindowFromPoint((POINT){ (r.left + r.right) / 2, (r.top + r.bottom) / 2 });
            printf("[dialog] %s, pointer %s\n", top == dlg || IsChild(dlg, top) ? "on top" : "COVERED", ci.flags & CURSOR_SHOWING ? "shown" : "hidden");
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
        if (g_ev[i].kind != EV_SHOT) ours_in_front();
        if (g_ev[i].kind == EV_SHOT) shot(g_ev[i].file);
        else if (g_ev[i].kind == EV_MOUSE) mouse_event(MOUSEEVENTF_MOVE, g_ev[i].x, g_ev[i].y, 0, 0);
        else if (g_ev[i].kind == EV_PAD) pad_set(g_ev[i].pad);
        else if (g_ev[i].kind == EV_MENU) CloseHandle(CreateThread(NULL, 0, menu_script, (LPVOID)(UINT_PTR)g_ev[i].x, 0, NULL));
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
    if (g_auto) autoplay((int)(now - g_loop0));
    if (g_events) events();
    pad_step((int)(now - g_loop0));
    if (g_plunger_stick) plunger_step();
    /* The game's mouse nudge is for its own full screen; ours is the presenter's. */
    if (g_present.fullscreen ? !MEM32(V_NUDGING) && GetForegroundWindow() == g_wnd : MEM32(V_NUDGING) != 0)
        call_this(g_present.fullscreen ? FN_NUDGE_ON : FN_NUDGE_OFF, 0);
    uint32_t b = ball_now();
    if (g_nev || g_latency) ours_in_front();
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
           "       [--down VK@S] [--up VK@S] [--key VK@S] [--command ID@S] [--shot S FILE.bmp] [--trace FILE.csv] [--pictures FILE.csv]\n"
           "       [--seconds S] [--until SCORE] [--present MS] [--fast] [--classic] [--smooth 0|1]\n"
           "       [--auto SEED] [--events] [--latency N] [--latency-pad N]\n"
           "       [--pad B,LT,RT,LX,LY,RX,RY@S] [--mouse DX,DY@S] [--menu ID@S] [--dialogs FILE.bmp] [--set ID=N] [--silent-midi] [--native-trace] [--callbacks]\n");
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
    g_smooth = present_ini_int("display", "smooth", 1) != 0;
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
        else if (!strcmp(a, "--classic")) {
            g_classic = 1, g_smooth = 0, present_pad_on = 0;
            g_present.scale = PRESENT_INTEGER, g_present.look = 0, g_present.fullscreen = 0;
            present_title.section = "classic";     /* what is changed here is saved there: the player's settings stay */
            strcat(g_host_args, " --classic");
        }
        else if (!strcmp(a, "--smooth") && more) g_smooth = atoi(argv[++i]) != 0;
        else if (!strcmp(a, "--auto") && more) g_auto = strtoul(argv[++i], NULL, 0) * 2 + 1;
        else if (!strcmp(a, "--events")) g_events = 1;
        else if ((!strcmp(a, "--latency") || !strcmp(a, "--latency-pad")) && more) g_lat_pad = a[9] != 0, g_latency = atoi(argv[++i]);
        else if (!strcmp(a, "--mouse") && more && g_nev < 512) {
            event_t* e = &g_ev[g_nev++];
            e->kind = EV_MOUSE;
            if (sscanf(argv[++i], "%i,%i@%lf", &e->x, &e->y, &e->at) != 3) return usage(1);
        }
        else if (!strcmp(a, "--pad") && more && g_nev < 512) {
            event_t* e = &g_ev[g_nev++];
            short* v = e->pad;
            int b;
            e->kind = EV_PAD;
            if (sscanf(argv[++i], "%i,%hi,%hi,%hi,%hi,%hi,%hi@%lf", &b, v + 1, v + 2, v + 3, v + 4, v + 5, v + 6, &e->at) != 8) return usage(1);
            v[0] = (short)b;
        }
        else if (!strcmp(a, "--menu") && more) { if (!add_event(EV_MENU, argv[++i])) return 1; }
        else if (!strcmp(a, "--set") && more && g_nset < 16) {
            if (sscanf(argv[++i], "%i=%i", &g_set[g_nset][0], &g_set[g_nset][1]) != 2) return usage(1);
            g_nset++;
        }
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
        else if (!strcmp(a, "--pictures") && more) {
            if (!(g_pictures = fopen(argv[++i], "w"))) { fprintf(stderr, "cannot write %s\n", argv[i]); return 1; }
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
    g_scripted = g_nev > 0 || g_auto;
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
        { "GetSystemMetrics", (void*)ft_GetSystemMetrics }, { "ClientToScreen", (void*)ft_ClientToScreen },
        { "LoadStringA", (void*)ft_LoadStringA }, { "SetMenu", (void*)ft_SetMenu },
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
    if (g_latency) CloseHandle(CreateThread(NULL, 0, latency_thread, NULL, 0, NULL));
    if (TABLE) {
        char st[16];
        present_ini_get("pad", "plunger", "right_stick", st, sizeof st);
        g_plunger_stick = !strcmp(st, "right_stick") ? 2 : !strcmp(st, "left_stick") ? 1 : 0;
        present_pad_joystick = pad_sticks;
        present_pad_ms = 2;
        present_pad_keys(k_pad);
    }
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
