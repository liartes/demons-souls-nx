/* nx_screen.c -- the start's "Preparing the shaders" screen, as ds2-nx's (shader_install/ds2_install.cpp), before the
 * game draws anything (2026-12-09, the user's wish):
 *   1. the pass over the game's shader archives (Soulbrandt's des_prework.cpp, rsx_shader_precompile), into the DKSH
 *      cache through rsxc_dk.c's target: every program the game's files hold, at the first start (minutes); later
 *      only when the archives, the executables, fp_variants.txt or the chain changed (its stamp), and then the
 *      programs already built are only looked up;
 *   2. the kept list (<shader cache>/dk/shaders.pak, rsx_dk_prepare_list): the texts of the shaders the game is known to
 *      draw with, made from the player's own files at the first start (assets/shader_list.txt), and every one it has
 *      drawn with since, compiled where the cache lacks them.
 * B skips the rest of a step: what is left compiles as the game meets it, as before. The CPU is boosted while it shows.
 * Its look and its words are ds2-nx's (the user's wish, 2026-12-23), in the console's own font.
 *
 * It all runs before the boot (nx_game_main.c), as the renderer starts with the boot and takes the window: the screen
 * is a software framebuffer on the default window, closed before.
 *
 * On by default since 2026-12-10, step 2 only (DESNX_SHADER_SCREEN=0: no screen, the kept list in the background as
 * before). Step 1 is off (DESNX_SHADER_ARCHIVES=1 turns it on): the archives' texts are mostly not the game's
 * (DESNX_DK_FIRST=count: of 4,179 texts, 42 in the kept list of 131), it would compile thousands of shaders the game
 * never draws with. Until 2026-12-10 the kept list's DKSH keys came out different before the boot: the spv options
 * (rsx_dk_spv_options) were only set when the renderer made its device; they are now set first. Erista, c42: 131 kept
 * texts, all there, 0.9 s; the game files' check, 8.7 GB, 163 s (reads 124 s at ~70 MB/s, SHA-256 12 s). */
#include <switch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "nx_install.h"
#include "nx_log.h"
#include "nx_screen_font.h"

#define STB_TRUETYPE_IMPLEMENTATION
#define STBTT_STATIC
#include "stb_truetype.h"   /* (ps3recomp's libs/font) */

int des_prework_status(float *fraction, char *text, int cap);   /* des_prework.cpp */
void des_prework_skip(void);
int des_prework_shaders_poll(const char *game, const char *eboot, void (*poll)(void));
int nx_game_files_needed(void);   /* nx_game_files.c */
int nx_game_files_verify(int (*poll)(u64 done, u64 total, const char *name), NxProblem *report);
int rsx_dk_prepare_list(int threads, const char *usrdir, const char *eboot,
                        int (*poll)(int making, unsigned done, unsigned total, unsigned built));   /* rsxc_dk.c */
void rsx_dk_first_report(void);
void rsx_dk_spv_options(void);   /* rsxc_dk.c: the spv options the renderer sets, which the DKSH key reads */

#define W 1280
#define H 720

static Framebuffer s_fb;
static int s_open, s_failed, s_boost;
static PadState s_pad;
static u64 s_step_t0;
static int s_step = -1;       /* 0 the game files, 1 the archives, 2 the list */
static int s_skip_asked;
static u32 *s_px;
static u32 s_stride;          /* in pixels */

static u64 now_ns(void) { return armTicksToNs(armGetSystemTick()); }

static void font_close(void);
static int screen_open(int boost)
{
    if (s_open || s_failed) return s_open;
    if (R_FAILED(framebufferCreate(&s_fb, nwindowGetDefault(), W, H, PIXEL_FORMAT_RGBA_8888, 2))) {
        s_failed = 1;
        nx_log("screen: no framebuffer for the shaders' screen\n");
        return 0;
    }
    framebufferMakeLinear(&s_fb);
    nx_log("screen: the shaders' screen open\n");
    padConfigureInput(8, HidNpadStyleSet_NpadStandard);
    padInitializeAny(&s_pad);
    /* The CPU boost (1785 MHz) behind this screen only, as ds2-nx's: the user's wish (2026-12-09); the game itself runs
     * at the console's clock. DESNX_SHADER_BOOST=0: none. */
    const char *b = getenv("DESNX_SHADER_BOOST");
    if (boost && !(b && *b == '0')) {
        s_boost = R_SUCCEEDED(appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad));
        nx_log("screen: CPU boost %s\n", s_boost ? "on" : "refused");
    }
    s_open = 1;
    return 1;
}

/* The CPU's speed as it is, in MHz: additions that each wait for the one before, one a cycle; the best of three goes,
 * each a tenth of a millisecond (another thread can take the core in one). */
static unsigned cpu_mhz(void)
{
    u64 best = ~0ull;
    for (int k = 0; k < 3; k++) {
        u64 x = 0, n = 2000;
        const u64 t0 = armGetSystemTick();
        __asm__ volatile("1:\n.rept 62\nadd %0, %0, #1\n.endr\nsubs %1, %1, #1\nadd %0, %0, #1\nb.ne 1b" : "+r"(x), "+r"(n) : : "cc");
        const u64 ns = armTicksToNs(armGetSystemTick() - t0);
        if (ns < best) best = ns;
    }
    return best ? (unsigned)(63 * 2000 * 1000ull / best) : 0;
}
/* The boost can be lost while the screen shows (on a Lite, 1918 MHz after 25 s and 1029 after a minute, 2026-12-23):
 * looked at every 5 s, asked for again, and logged when the speed changes. */
static void boost_keep(u64 now)
{
    static u64 looked;
    static unsigned said, asked;
    if (!s_boost || now - looked < 5000000000ull) return;
    looked = now;
    const unsigned mhz = cpu_mhz();
    if (mhz + 100 < said || mhz > said + 100) {
        nx_log("screen: the CPU at about %u MHz\n", mhz);
        said = mhz;
    }
    if (mhz >= 1500) return;
    appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
    const Result rc = appletSetCpuBoostMode(ApmCpuBoostMode_FastLoad);
    if (asked++ < 5) nx_log("screen: CPU boost asked for again (%x)\n", rc);
}

static void screen_close(void)
{
    if (!s_open) return;
    /* one black image last, so the window shows no stale screen until the game's first */
    u32 stride;
    u32 *px = (u32 *)framebufferBegin(&s_fb, &stride);
    for (u32 y = 0; y < H; y++) memset(px + y * (stride / 4), 0, W * 4);
    framebufferEnd(&s_fb);
    framebufferClose(&s_fb);
    font_close();
    if (s_boost) {
        appletSetCpuBoostMode(ApmCpuBoostMode_Normal);
        s_boost = 0;
        nx_log("screen: CPU boost off\n");
    }
    s_open = 0;
}

static inline u32 rgb(u32 r, u32 g, u32 b) { return 0xFF000000u | b << 16 | g << 8 | r; }

static void fill(int x, int y, int w, int h, u32 c)
{
    for (int j = y < 0 ? 0 : y; j < y + h && j < H; j++)
        for (int i = x < 0 ? 0 : x; i < x + w && i < W; i++) s_px[j * s_stride + i] = c;
}

/* The console's own font (the pl service's shared memory), as ds2-nx's screen: nothing of it is shipped. Each letter is
 * drawn once per size, then kept until the screen closes. Without it (an emulator with no firmware): the built-in one. */
typedef struct { u8 *a; int w, h, x, y; float adv; } Glyph;
#define FONT_SIZES 10
static struct { int size; float scale, ascent; Glyph g[95]; } s_glyphs[FONT_SIZES];
static stbtt_fontinfo s_font;
static int s_font_state;   /* 0 not asked for yet, 1 there, -1 none */

static int font_open(void)
{
    if (s_font_state) return s_font_state > 0;
    s_font_state = -1;
    {   /* DESNX_SCREEN_FONT=0: the built-in letters; an emulator without the console's fonts stops at the call below */
        const char *e = getenv("DESNX_SCREEN_FONT");
        if (e && *e == '0') return 0;
    }
    PlFontData f;
    if (R_FAILED(plInitialize(PlServiceType_User))) return 0;
    if (R_SUCCEEDED(plGetSharedFontByType(&f, PlSharedFontType_Standard)) && f.address &&
        stbtt_InitFont(&s_font, (const unsigned char *)f.address, 0))
        s_font_state = 1;
    else
        plExit();
    nx_log("screen: %s font\n", s_font_state > 0 ? "the console's" : "the built-in");
    return s_font_state > 0;
}
static void font_close(void)
{
    for (int i = 0; i < FONT_SIZES; i++) {
        for (int k = 0; k < 95; k++) stbtt_FreeBitmap(s_glyphs[i].g[k].a, NULL);
        memset(&s_glyphs[i], 0, sizeof s_glyphs[i]);
    }
    if (s_font_state > 0) plExit();
    s_font_state = 0;
}
static int font_size(int size)   /* its slot; -1: no room */
{
    for (int i = 0; i < FONT_SIZES; i++) {
        if (s_glyphs[i].size == size) return i;
        if (s_glyphs[i].size) continue;
        int up, down, gap;
        stbtt_GetFontVMetrics(&s_font, &up, &down, &gap);
        s_glyphs[i].size = size;
        s_glyphs[i].scale = stbtt_ScaleForPixelHeight(&s_font, (float)size);
        s_glyphs[i].ascent = (float)up * s_glyphs[i].scale;
        for (int k = 0; k < 95; k++) {
            int adv, left;
            stbtt_GetCodepointHMetrics(&s_font, 32 + k, &adv, &left);
            s_glyphs[i].g[k].adv = (float)adv * s_glyphs[i].scale;
        }
        return i;
    }
    return -1;
}

static void blend(int x, int y, const u8 *a, int w, int h, u32 c)
{
    const u32 cr = c & 255, cg = c >> 8 & 255, cb = c >> 16 & 255;
    for (int j = 0; j < h; j++) {
        if (y + j < 0 || y + j >= H) continue;
        for (int i = 0; i < w; i++) {
            const u32 k = a[j * w + i];
            if (!k || x + i < 0 || x + i >= W) continue;
            u32 *d = &s_px[(y + j) * s_stride + x + i];
            const u32 o = *d, r = o & 255, g = o >> 8 & 255, b = o >> 16 & 255;
            *d = rgb((cr * k + r * (255 - k)) / 255, (cg * k + g * (255 - k)) / 255, (cb * k + b * (255 - k)) / 255);
        }
    }
}

static float text_width(int size, const char *s)
{
    if (!font_open()) return (float)strlen(s) * (size >= 40 ? NX_FONT_BIG_W : NX_FONT_SMALL_W);
    const int f = font_size(size);
    float w = 0;
    for (; f >= 0 && *s; s++)
        if (*s >= 32 && *s < 127) w += s_glyphs[f].g[*s - 32].adv;
    return w;
}
/* One line of ASCII text, `size` high (as ImGui counts it: from the ascent to the descent), its top left at x, y. */
static void text_at(float x, int y, int size, u32 c, const char *s)
{
    if (!font_open()) {
        const int big = size >= 40, gw = big ? NX_FONT_BIG_W : NX_FONT_SMALL_W, gh = big ? NX_FONT_BIG_H : NX_FONT_SMALL_H;
        const uint8_t *font = big ? k_font_big : k_font_small;
        for (; *s; s++, x += (float)gw)
            if (*s > 32 && *s < 127) blend((int)x, y, font + (size_t)(*s - 32) * gw * gh, gw, gh, c);
        return;
    }
    const int f = font_size(size);
    for (; f >= 0 && *s; s++) {
        if (*s < 32 || *s > 126) continue;
        Glyph *g = &s_glyphs[f].g[*s - 32];
        if (!g->a && *s != ' ')
            g->a = stbtt_GetCodepointBitmap(&s_font, 0, s_glyphs[f].scale, *s, &g->w, &g->h, &g->x, &g->y);
        if (g->a) blend((int)(x + 0.5f) + g->x, y + (int)(s_glyphs[f].ascent + 0.5f) + g->y, g->a, g->w, g->h, c);
        x += g->adv;
    }
}
/* A centred line, smaller when it is wider than 1180. */
static void centred(int y, int size, u32 c, const char *s)
{
    float w = text_width(size, s);
    if (w > 1180.0f) {
        size = (int)((float)size * 1180.0f / w);
        w = text_width(size, s);
    }
    text_at(((float)W - w) * 0.5f, y, size, c, s);
}

/* "Compiling shaders (N)" over the game (gpu_dk.c, compile_notice): its letters, made while the font is open, for 720p and
 * 1080p. ds2-nx's words, place and size. */
static const char k_notice[] = "Compiling shaders (0123456789)";
static struct { Glyph g[95]; float ascent; int size; } s_notice[2];
static void notice_make(void)
{
    for (int k = 0; k < 2; k++) {
        const int size = k ? 30 : 20;
        s_notice[k].size = size;
        if (!font_open()) {
            s_notice[k].size = NX_FONT_SMALL_H;
            for (const char *s = k_notice; *s; s++) {
                Glyph *g = &s_notice[k].g[*s - 32];
                g->a = *s == ' ' ? NULL : (u8 *)k_font_small + (size_t)(*s - 32) * NX_FONT_SMALL_W * NX_FONT_SMALL_H;
                g->w = NX_FONT_SMALL_W; g->h = NX_FONT_SMALL_H; g->adv = NX_FONT_SMALL_W;
            }
            continue;
        }
        const float scale = stbtt_ScaleForPixelHeight(&s_font, (float)size);
        int up, down, gap;
        stbtt_GetFontVMetrics(&s_font, &up, &down, &gap);
        s_notice[k].ascent = (float)up * scale;
        for (const char *s = k_notice; *s; s++) {
            Glyph *g = &s_notice[k].g[*s - 32];
            int adv, left;
            stbtt_GetCodepointHMetrics(&s_font, *s, &adv, &left);
            g->adv = (float)adv * scale;
            if (!g->a && *s != ' ') g->a = stbtt_GetCodepointBitmap(&s_font, 0, scale, *s, &g->w, &g->h, &g->x, &g->y);
        }
    }
}
/* Into px, RGBA, `pitch` pixels a line, `cap` lines, for a screen `screen_h` high: 1 and its size, or 0. */
int nx_notice_draw(uint32_t *px, uint32_t pitch, uint32_t cap, uint32_t screen_h, unsigned n, uint32_t *w, uint32_t *h)
{
    const int k = screen_h > 900;
    const int pad = k ? 12 : 8, size = s_notice[k].size;
    if (!size) return 0;
    char text[48];
    if (n) snprintf(text, sizeof text, "Compiling shaders (%u)", n > 9999 ? 9999 : n);
    else snprintf(text, sizeof text, "Compiling shaders");
    float x = (float)pad;
    for (const char *s = text; *s; s++) x += s_notice[k].g[*s - 32].adv;
    *w = (uint32_t)(x + 0.5f) + pad;
    *h = (uint32_t)(size + pad);
    if (*w > pitch || *h > cap) return 0;
    for (uint32_t i = 0; i < *h; i++)
        for (uint32_t j = 0; j < *w; j++) px[i * pitch + j] = 0xFF101010u;
    x = (float)pad;
    for (const char *s = text; *s; s++) {
        const Glyph *g = &s_notice[k].g[*s - 32];
        const int gx = (int)(x + 0.5f) + g->x, gy = pad / 2 + (int)(s_notice[k].ascent + 0.5f) + g->y;
        for (int j = 0; g->a && j < g->h; j++)
            for (int i = 0; i < g->w; i++) {
                const int px_x = gx + i, px_y = gy + j;
                if (px_x < 0 || px_y < 0 || px_x >= (int)*w || px_y >= (int)*h) continue;
                const u32 a = g->a[j * g->w + i], v = 16 + (238 - 16) * a / 255;
                if (a) px[(uint32_t)px_y * pitch + (uint32_t)px_x] = rgb(v, v, v);
            }
        x += g->adv;
    }
    return 1;
}

/* The time left, from the progress of the last 10 s (the start's pace says nothing: what is in the cache goes by at
 * once). -1 while it is not known. */
static struct { double t, p; } s_pace[11];
static int s_npace;
static int seconds_left(double t, double p)
{
    if (!s_npace || t - s_pace[s_npace - 1].t >= 1.0) {
        if (s_npace == 11) { memmove(s_pace, s_pace + 1, sizeof s_pace[0] * 10); s_npace = 10; }
        s_pace[s_npace].t = t;
        s_pace[s_npace++].p = p;
    }
    const double dt = t - s_pace[0].t, dp = p - s_pace[0].p;
    return dt < 4.0 || dp <= 0.0005 ? -1 : (int)((1.0 - p) * dt / dp);
}

/* One image, as ds2-nx's screen (the user's wish, 2026-12-23; its Ecran, ds2_install.cpp): the game, what is being done,
 * a bar at `permille`, the step under it, the time, the credits. */
static const char k_shaders[] = "Preparing the shaders";
static const char k_shaders_detail[] = "Done once after an update, then a few seconds. Please do not turn the console off.";
static const char k_footer[] = "demons-souls-nx " DESNX_VERSION " by Liartes";
static const char *s_title = k_shaders, *s_detail = k_shaders_detail;
static void draw(int permille, const char *step)
{
    static u64 drawn;
    const u64 now = now_ns();
    if (s_open && permille < 1000 && now - drawn < 90000000ull) return;   /* (the files' check polls at each block read) */
    if (!screen_open(1)) return;
    drawn = now;
    boost_keep(now);
    u32 stride;
    s_px = (u32 *)framebufferBegin(&s_fb, &stride);
    s_stride = stride / 4;
    const u32 red = rgb(217, 46, 31), light = rgb(217, 217, 217), grey = rgb(153, 153, 153), dark = rgb(107, 107, 107);
    fill(0, 0, W, H, rgb(10, 10, 13));

    centred(110, 56, red, "Demon's Souls");
    centred(180, 24, grey, "PlayStation 3, 2009");

    centred(264, 28, light, s_title);
    centred(304, 23, light, s_detail);

    if (permille < 0) permille = 0;
    if (permille > 1000) permille = 1000;
    const int bw = 860, bh = 36, bx = (W - bw) / 2, by = 350, done = bw * permille / 1000;
    char t[160];
    fill(bx, by, bw, bh, rgb(36, 36, 38));
    fill(bx, by, done, bh, rgb(191, 41, 26));
    snprintf(t, sizeof t, "%d%%", permille / 10);
    {
        const float tw = text_width(22, t), most = (float)(bx + bw) - tw - 4.0f, at = (float)(bx + done) + 8.0f;
        text_at(at < most ? at : most, by + (bh - 22) / 2, 22, light, t);
    }
    centred(398, 23, grey, step ? step : "");

    const double in_step = (double)(now - s_step_t0) / 1e9;
    const unsigned s = (unsigned)in_step;
    const int left = permille < 1000 ? seconds_left(in_step, permille / 1000.0) : -1;
    int n = snprintf(t, sizeof t, "%u:%02u elapsed", s / 60, s % 60);
    if (left >= 90)
        snprintf(t + n, sizeof t - n, ", about %d minutes left", (left + 30) / 60);
    else if (left >= 0)
        snprintf(t + n, sizeof t - n, "%s", left > 45 ? ", about a minute left" : ", less than a minute left");
    centred(430, 22, grey, t);
    centred(470, 19, dark, s_skip_asked ? "Skipping the rest"
                           : s_step == 0 ? "B: skip (the rest is checked at the next start)"
                                         : "B: skip (the rest compiles during the game)");

    centred(530, 20, grey, "Based on DemonSoulsNX by hazevauks, Soulbrandt by JonathanDC64, and ps3recomp by sp00nznet and others.");
    centred(556, 20, grey, "Built on libnx, deko3D, uam and Mesa, glslang, SPIRV-Tools and SPIRV-Cross, and on the port ds2-nx.");
    centred(582, 20, grey, "Thank you to their authors.");
    centred(614, 22, light, "This port is free. It is not affiliated with FromSoftware or the game's rights holders,");
    centred(641, 22, light, "and it contains none of their game files.");
    centred(672, 19, dark, k_footer);
    framebufferEnd(&s_fb);
}

/* Something the player must know: a title, lines (an empty one is a space), and + to exit, or A to play anyway when the
 * game can start. One look for every message of the start (the user's wish, 2026-12-24), where the text screen and the
 * system's error window each had theirs. 1: play; 0: exit. */
int nx_screen_message(const char *title, const char *text, int can_play)
{
    nx_log("message: %s\n", title);
    char line[256];
    for (const char *p = text; *p;) {
        const size_t n = strcspn(p, "\n");
        if (n) nx_log("    %.*s\n", (int)n, p);
        p += n + (p[n] != 0);
    }
    if (!screen_open(0)) {      /* no window: the system's */
        ErrorApplicationConfig c;
        if (R_SUCCEEDED(errorApplicationCreate(&c, title, text))) errorApplicationShow(&c);
        return can_play;
    }
    padUpdate(&s_pad);          /* (a button still held from before is not an answer) */
    int go = -1;
    while (go < 0 && appletMainLoop()) {
        u32 stride;
        s_px = (u32 *)framebufferBegin(&s_fb, &stride);
        s_stride = stride / 4;
        const u32 red = rgb(217, 46, 31), light = rgb(217, 217, 217), grey = rgb(153, 153, 153), dark = rgb(107, 107, 107);
        fill(0, 0, W, H, rgb(10, 10, 13));
        centred(56, 52, red, "Demon's Souls");
        centred(134, 32, light, title);
        int y = 196;
        for (const char *p = text; *p;) {
            const size_t n = strcspn(p, "\n");
            snprintf(line, sizeof line, "%.*s", (int)n, p);
            if (n) centred(y, 23, light, line);
            y += n ? 31 : 16;
            p += n + (p[n] != 0);
        }
        centred(592, 26, light, can_play ? "+ : exit          A : play anyway" : "+ : exit");
        centred(636, 20, grey, "How to install the game: github.com/liartes/demons-souls-nx");
        centred(672, 19, dark, k_footer);
        framebufferEnd(&s_fb);
        padUpdate(&s_pad);
        const u64 down = padGetButtonsDown(&s_pad);
        if (down & HidNpadButton_Plus) go = 0;
        else if (can_play && (down & HidNpadButton_A)) go = 1;
        svcSleepThread(16000000);
    }
    screen_close();
    nx_log("message: %s\n", go > 0 ? "A, played anyway" : "exit");
    return go > 0;
}

static void step_begin(int step)
{
    if (s_step == step) return;
    s_step = step;
    s_step_t0 = now_ns();
    s_skip_asked = 0;
    s_npace = 0;
}

static int skip_pressed(void)
{
    if (!s_open) return 0;
    padUpdate(&s_pad);
    return (padGetButtonsDown(&s_pad) & HidNpadButton_B) != 0;
}

/* The game files' check (nx_game_files.c): its poll. */
static int poll_files(u64 done, u64 total, const char *name)
{
    step_begin(0);
    if (!s_skip_asked && skip_pressed()) {
        s_skip_asked = 1;
        nx_log("screen: B, the rest of the game files' check skipped\n");
    }
    const char *base = strrchr(name, '/');
    char line[80];
    snprintf(line, sizeof line, "%.70s", base ? base + 1 : name);
    draw(total ? (int)(1000ull * (done / 1024) / (total / 1024 + 1)) : 1000, line);
    return s_skip_asked;
}

/* Step 1: des_prework.cpp's poll, every 100 ms while the archives' shaders compile. */
static void poll_pass(void)
{
    step_begin(1);
    float f = 0;
    char line[128] = "";
    if (!des_prework_status(&f, line, sizeof line)) snprintf(line, sizeof line, "Reading the game's shaders");
    if (!s_skip_asked && skip_pressed()) {
        s_skip_asked = 1;
        nx_log("screen: B, the rest of the archives' shaders skipped\n");
        des_prework_skip();
    }
    draw((int)(f * 1000.0f), line);
}

/* Step 2: rsx_dk_prepare_list's poll. */
static int poll_list(int making, unsigned done, unsigned total, unsigned built)
{
    step_begin(making ? 3 : 2);   /* 3: the known shaders' texts, from the game's files (a few seconds, once) */
    if (!s_skip_asked && skip_pressed()) {
        s_skip_asked = 1;
        nx_log("screen: B, the rest of the kept list skipped\n");
    }
    /* only after a quarter of a second: a start with everything in the cache shows nothing */
    if (!s_open && built == 0 && now_ns() - s_step_t0 < 250000000ull) return s_skip_asked;
    char line[64];
    if (making) snprintf(line, sizeof line, "Reading the game's shaders");
    else snprintf(line, sizeof line, "%u of %u", done, total);
    draw(total ? (int)(1000ull * done / total) : 1000, line);
    return s_skip_asked;
}

/* 0: the player chose to exit. */
int nx_screen_shaders_run(const char *game, const char *eboot)
{
    /* first: the game files, at the first start (and those found wrong, at each) */
    NxProblem report;
    if (nx_game_files_needed()) {
        s_title = "Checking the game files (first launch only)";
        s_detail = "This can take a few minutes. Please do not turn the console off.";
        const u64 tf = now_ns();
        nx_game_files_verify(poll_files, &report);
        nx_log("screen: the game files' check in %.1f s\n", (double)(now_ns() - tf) / 1e9);
        if (report.title[0]) {
            screen_close();
            if (!nx_screen_message(report.title, report.text, 1)) return 0;
        }
        s_title = k_shaders;
        s_detail = k_shaders_detail;
    }
    const char *e = getenv("DESNX_SHADER_SCREEN");
    if (e && *e == '0') {
        screen_close();
        return 1;
    }
    rsx_dk_spv_options();
    const u64 t0 = now_ns();
    /* step 1: the archives (DESNX_SHADER_ARCHIVES=1; off by default, see the top) */
    const char *k = getenv("DESNX_SHADER_ARCHIVES");
    if (k && *k == '1') {
        if (!getenv("DES_PRECOMPILE_THREADS")) setenv("DES_PRECOMPILE_THREADS", "3", 1);
        poll_pass();
        const int rc = des_prework_shaders_poll(game, eboot, poll_pass);
        rsx_dk_first_report();
        nx_log("screen: the archives' pass %s in %.1f s\n", rc ? "stopped or failed" : "done", (double)(now_ns() - t0) / 1e9);
    }
    /* step 2: the kept list (DESNX_DK_PREPARE=0: not this step, nor in the background) */
    e = getenv("DESNX_DK_PREPARE");
    const int threads = e && *e ? atoi(e) : 3;
    if (threads > 0) {
        const u64 t1 = now_ns();
        char usrdir[512];
        snprintf(usrdir, sizeof usrdir, "%s/PS3_GAME/USRDIR", game);
        const int n = rsx_dk_prepare_list(threads, usrdir, eboot, poll_list);
        nx_log("screen: the kept list, %d texts, in %.1f s\n", n, (double)(now_ns() - t1) / 1e9);
    }
    notice_make();
    font_close();   /* (also when the screen never opened) */
    screen_close();
    return 1;
}
