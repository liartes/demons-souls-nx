/* nx_sdl3.c -- the part of SDL 3 the runtime uses, on libnx (src/hos/include/SDL3/SDL.h).
 *
 * Sound: the mixer puts 48 kHz stereo floats in a ring, and a thread above the game's own feeds
 * them to audout as 16-bit, in two buffers of 1024 frames (21 ms each). A ring that runs dry plays
 * silence for the part it lacks, and is counted.
 *
 * Controller: one, player 1 or the console in hand. The game asks for its pad once a frame, which
 * can be 80 ms apart, so a short tap could fall between two reads. The system keeps each pad's last
 * 16 states: a button down in any of those newer than the last read counts as pressed, and then
 * stays down TAP_MS at least, as the game's menus want a press seen on two of their frames.
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include <switch.h>

#include <SDL3/SDL.h>

#include "nx_game_sdl.h"
#include "nx_log.h"
#include "nx_paths.h"

#define AUDIO_PRIO 40      /* above the game's threads, which run at 59 or just under */
#define TAP_MS     100

static char s_error[96];
static SDL_InitFlags s_init;

SDL_InitFlags SDL_WasInit(SDL_InitFlags flags) { return flags ? s_init & flags : s_init; }
const char *SDL_GetError(void) { return s_error; }
int SDL_GetVersion(void) { return 3004000; }

static bool fail(const char *what, Result rc)
{
    snprintf(s_error, sizeof s_error, "%s: 0x%x", what, (unsigned)rc);
    return false;
}

/* ---- sound ------------------------------------------------------------------------------- */

#define RATE        48000
#define CHUNK       1024u                     /* frames a buffer: 4096 bytes, audout's alignment */
#define BUFFERS     2u
#define RING        16384u                    /* frames, a power of two */

struct SDL_AudioStream { int unused; };
static SDL_AudioStream s_stream;
static float s_ring[RING * 2];
static u32 s_put, s_taken;                    /* frames, ever */
static bool s_playing;
static Thread s_audio_thread;
static s16 s_pcm[BUFFERS][CHUNK * 2] __attribute__((aligned(0x1000)));
static u32 s_dry, s_queued_frames;
static float s_loudest;

/* DESNX_AUDIO_DUMP=<start>:<seconds> (settings.txt): what the speaker gets, from <start> seconds after the
 * first sound, kept in memory and then written to SD_LOG/son.pcm (16-bit stereo, 48 kHz), so that a fault
 * heard can be looked at. Written once, by the watch thread, as the SD card is far too slow for this one. */
static s16 *s_dump;
static u32 s_dump_from, s_dump_frames, s_dump_at, s_dump_seen;
static bool s_dump_done;

static void dump_open(void)
{
    const char *e = getenv("DESNX_AUDIO_DUMP");
    unsigned from = 0, secs = 0;
    if (!e || sscanf(e, "%u:%u", &from, &secs) != 2 || !secs || secs > 120)
        return;
    s_dump_frames = secs * RATE;
    s_dump_from = from * RATE;
    s_dump = malloc((size_t)s_dump_frames * 4);
}

static void dump(const s16 *pcm)
{
    if (!s_dump || s_dump_at >= s_dump_frames)
        return;
    s_dump_seen += CHUNK;
    if (s_dump_seen <= s_dump_from)
        return;
    const u32 n = s_dump_frames - s_dump_at < CHUNK ? s_dump_frames - s_dump_at : CHUNK;
    memcpy(s_dump + (size_t)s_dump_at * 2, pcm, (size_t)n * 4);
    __atomic_store_n(&s_dump_at, s_dump_at + n, __ATOMIC_RELEASE);
}

static void dump_write(void)
{
    if (!s_dump || s_dump_done || __atomic_load_n(&s_dump_at, __ATOMIC_ACQUIRE) < s_dump_frames)
        return;
    s_dump_done = true;
    FILE *f = fopen(NX_LOG_DIR "/son.pcm", "wb");
    if (f) {
        fwrite(s_dump, 4, s_dump_frames, f);
        fclose(f);
    }
    nx_log("sound: %u s kept in SD_LOG/son.pcm%s\n", s_dump_frames / RATE, f ? "" : ": not written");
}

static void fill(s16 *out)
{
    const u32 have = __atomic_load_n(&s_put, __ATOMIC_ACQUIRE) - s_taken;
    const u32 n = have < CHUNK ? have : CHUNK;
    for (u32 i = 0; i < n * 2; i++) {
        const float v = s_ring[(s_taken * 2 + i) % (RING * 2)] * 32767.0f;
        out[i] = (s16)(v > 32767.0f ? 32767.0f : v < -32768.0f ? -32768.0f : v);
    }
    if (n < CHUNK) {
        memset(out + n * 2, 0, (CHUNK - n) * 4);
        if (s_put) __atomic_fetch_add(&s_dry, 1, __ATOMIC_RELAXED);
    }
    dump(out);
    armDCacheFlush(out, CHUNK * 4);
    __atomic_store_n(&s_taken, s_taken + n, __ATOMIC_RELEASE);
}

static void audio_thread(void *arg)
{
    (void)arg;
    static AudioOutBuffer buf[BUFFERS];
    for (u32 i = 0; i < BUFFERS; i++) {
        buf[i].buffer = s_pcm[i];
        buf[i].buffer_size = buf[i].data_size = CHUNK * 4;
        fill(s_pcm[i]);
        audoutAppendAudioOutBuffer(&buf[i]);
    }
    while (__atomic_load_n(&s_playing, __ATOMIC_ACQUIRE)) {
        AudioOutBuffer *done = NULL;
        u32 count = 0;
        if (R_FAILED(audoutWaitPlayFinish(&done, &count, 200000000ull)))
            continue;
        while (count && done) {                /* one a call: ask again until none is left */
            fill((s16 *)done->buffer);
            audoutAppendAudioOutBuffer(done);
            if (R_FAILED(audoutGetReleasedAudioOutBuffer(&done, &count)))
                break;
        }
    }
}

SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID dev, const SDL_AudioSpec *spec,
                                           SDL_AudioStreamCallback callback, void *userdata)
{
    (void)dev; (void)userdata;
    if (callback || spec->format != SDL_AUDIO_F32 || spec->channels != 2 || spec->freq != RATE) {
        snprintf(s_error, sizeof s_error, "only 48 kHz stereo floats, pushed");
        return NULL;
    }
    Result rc = audoutInitialize();
    if (R_FAILED(rc)) { fail("audoutInitialize", rc); return NULL; }
    rc = audoutStartAudioOut();
    if (R_FAILED(rc)) { fail("audoutStartAudioOut", rc); audoutExit(); return NULL; }
    s_put = s_taken = 0;
    dump_open();
    return &s_stream;
}

SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream) { (void)stream; return 1; }

bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID dev, SDL_AudioSpec *spec, int *sample_frames)
{
    (void)dev;
    *spec = (SDL_AudioSpec){SDL_AUDIO_F32, 2, RATE};
    if (sample_frames) *sample_frames = CHUNK;
    return true;
}

const char *SDL_GetCurrentAudioDriver(void) { return "audout"; }

bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream)
{
    (void)stream;
    if (s_playing) return true;
    s_playing = true;
    Result rc = threadCreate(&s_audio_thread, audio_thread, NULL, NULL, 0x8000, AUDIO_PRIO, -2);
    if (R_SUCCEEDED(rc)) rc = threadStart(&s_audio_thread);
    if (R_FAILED(rc)) {
        s_playing = false;
        nx_log("sound: the thread did not start (0x%x)\n", (unsigned)rc);
        return fail("threadCreate", rc);
    }
    return true;
}

bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *data, int len)
{
    (void)stream;
    const float *in = data;
    u32 n = (u32)len / 8;
    const u32 room = RING - (s_put - __atomic_load_n(&s_taken, __ATOMIC_ACQUIRE));
    if (n > room) n = room;                    /* (cellAudio keeps the queue far under this) */
    float loudest = s_loudest;
    for (u32 i = 0; i < n * 2; i++) {
        const float v = in[i];
        s_ring[(s_put * 2 + i) % (RING * 2)] = v;
        if (fabsf(v) > loudest) loudest = fabsf(v);
    }
    s_loudest = loudest;
    __atomic_fetch_add(&s_queued_frames, n, __ATOMIC_RELAXED);
    __atomic_store_n(&s_put, s_put + n, __ATOMIC_RELEASE);
    return true;
}

int SDL_GetAudioStreamQueued(SDL_AudioStream *stream)
{
    (void)stream;
    return (int)((__atomic_load_n(&s_put, __ATOMIC_ACQUIRE) - __atomic_load_n(&s_taken, __ATOMIC_ACQUIRE)) * 8);
}

void SDL_DestroyAudioStream(SDL_AudioStream *stream)
{
    (void)stream;
    if (s_playing) {
        __atomic_store_n(&s_playing, false, __ATOMIC_RELEASE);
        threadWaitForExit(&s_audio_thread);
        threadClose(&s_audio_thread);
    }
    audoutStopAudioOut();
    audoutExit();
}

/* Every 10 seconds, from the watch thread (nx_game_main.c). */
void nx_game_sdl_report(void)
{
    if (!s_playing) return;
    dump_write();
    const u32 frames = __atomic_exchange_n(&s_queued_frames, 0, __ATOMIC_RELAXED);
    const u32 dry = __atomic_exchange_n(&s_dry, 0, __ATOMIC_RELAXED);
    nx_log("sound: %u frames a second mixed, %u buffers short of sound, loudest sample %.3f\n", frames / 10, dry,
           (double)s_loudest);
    s_loudest = 0.0f;
}

bool SDL_SetCurrentThreadPriority(SDL_ThreadPriority priority)
{
    const int prio = priority >= SDL_THREAD_PRIORITY_HIGH ? AUDIO_PRIO + 2 : 59;
    const Result rc = svcSetThreadPriority(CUR_THREAD_HANDLE, prio);
    return R_SUCCEEDED(rc) ? true : fail("svcSetThreadPriority", rc);
}

/* ---- the controller ---------------------------------------------------------------------- */

struct SDL_Gamepad { int open; };
static SDL_Gamepad s_pad;
static RMutex s_pad_lock;
static bool s_pad_connected;
static u64 s_down;                             /* HidNpadButton bits as the game sees them */
static u64 s_until[64];                        /* ticks: a tapped button stays down until then */
static HidAnalogStickState s_left, s_right;

void SDL_LockJoysticks(void) { rmutexLock(&s_pad_lock); }
void SDL_UnlockJoysticks(void) { rmutexUnlock(&s_pad_lock); }

bool SDL_InitSubSystem(SDL_InitFlags flags)
{
    if ((flags & SDL_INIT_GAMEPAD) && !(s_init & SDL_INIT_GAMEPAD)) {
        padConfigureInput(8, HidNpadStyleSet_NpadStandard);   /* (8: a controller the system calls player 2 plays too) */
        hidInitializeNpad();
    }
    s_init |= flags;
    return true;
}

/* The states newer than the last read, newest first; a style's reader for each. */
static int states(HidNpadIdType id, HidNpadCommonState *out, int max)
{
    const u32 style = hidGetNpadStyleSet(id);
    if (style & HidNpadStyleTag_NpadHandheld) return (int)hidGetNpadStatesHandheld(id, out, max);
    if (style & HidNpadStyleTag_NpadFullKey) return (int)hidGetNpadStatesFullKey(id, out, max);
    if (style & HidNpadStyleTag_NpadJoyDual) return (int)hidGetNpadStatesJoyDual(id, out, max);
    if (style & HidNpadStyleTag_NpadJoyLeft) return (int)hidGetNpadStatesJoyLeft(id, out, max);
    if (style & HidNpadStyleTag_NpadJoyRight) return (int)hidGetNpadStatesJoyRight(id, out, max);
    return 0;
}

static void further(HidAnalogStickState *best, HidAnalogStickState s)
{
    if ((s64)s.x * s.x + (s64)s.y * s.y > (s64)best->x * best->x + (s64)best->y * best->y) *best = s;
}

/* Every controller is player 1's (2026-12-24): the game has one player, and a console often has two controllers, the Joy-Cons
 * on it (or the Switch Lite's own buttons) and one by Bluetooth. The buttons held on any of them, and for each stick the one
 * pushed furthest. Until then the first wireless one hid the console's own, and a second wireless one did nothing. */
void SDL_UpdateGamepads(void)
{
    static const HidNpadIdType k_ids[] = {HidNpadIdType_Handheld, HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3,
                                          HidNpadIdType_No4, HidNpadIdType_No5, HidNpadIdType_No6, HidNpadIdType_No7,
                                          HidNpadIdType_No8};
    static u64 s_sampled[sizeof k_ids / sizeof *k_ids];   /* the newest state read, of each */
    static u32 s_there;                                   /* the ones connected at the last read, a bit each */
    HidNpadCommonState st[16];
    u64 held = 0, seen = 0;
    HidAnalogStickState left = {0, 0}, right = {0, 0};
    u32 there = 0;
    SDL_LockJoysticks();
    for (unsigned p = 0; p < sizeof k_ids / sizeof *k_ids; p++) {
        const int n = states(k_ids[p], st, 16);
        if (n <= 0 || !(st[0].attributes & HidNpadAttribute_IsConnected)) continue;
        there |= 1u << p;
        held |= st[0].buttons;
        if (s_there >> p & 1)                  /* (one that just came: its older states are another time's) */
            for (int i = 1; i < n && st[i].sampling_number > s_sampled[p]; i++) seen |= st[i].buttons;
        s_sampled[p] = st[0].sampling_number;
        further(&left, st[0].analog_stick_l);
        further(&right, st[0].analog_stick_r);
    }
    seen |= held;
    if (there != s_there) {
        char who[64] = "";
        for (unsigned p = 0; p < sizeof k_ids / sizeof *k_ids; p++)
            if (there >> p & 1) snprintf(who + strlen(who), sizeof who - strlen(who), p ? " %u" : " the console's own", p);
        nx_log("controllers, all of them player 1's:%s\n", there ? who : " none");
        s_there = there;
    }
    s_pad_connected = there != 0;
    const u64 now = armGetSystemTick(), hold = armNsToTicks(TAP_MS * 1000000ull);
    u64 down = held;
    for (int b = 0; b < 64; b++) {
        const u64 bit = 1ull << b;
        if ((seen & bit) && !(s_down & bit)) s_until[b] = now + hold;      /* a new press */
        if ((seen & bit) || (s_until[b] > now && (s_down & bit))) down |= bit;
    }
    s_down = there ? down : 0;
    s_left = left;
    s_right = right;
    SDL_UnlockJoysticks();
}

void SDL_FlushEvents(Uint32 first, Uint32 last) { (void)first; (void)last; }

static SDL_JoystickID *list(int *count)
{
    SDL_JoystickID *ids = calloc(2, sizeof *ids);
    const int n = ids && s_pad_connected;
    if (n) ids[0] = 1;
    if (count) *count = n;
    return ids;
}
SDL_JoystickID *SDL_GetGamepads(int *count) { return list(count); }
SDL_JoystickID *SDL_GetJoysticks(int *count) { return list(count); }
bool SDL_IsGamepad(SDL_JoystickID id) { return id == 1; }
const char *SDL_GetJoystickNameForID(SDL_JoystickID id) { (void)id; return "Nintendo Switch"; }
Uint16 SDL_GetJoystickVendorForID(SDL_JoystickID id) { (void)id; return 0x057E; }
Uint16 SDL_GetJoystickProductForID(SDL_JoystickID id) { (void)id; return 0x2009; }
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id) { if (id != 1) return NULL; s_pad.open = 1; return &s_pad; }
void SDL_CloseGamepad(SDL_Gamepad *pad) { pad->open = 0; }
bool SDL_GamepadConnected(SDL_Gamepad *pad) { (void)pad; return s_pad_connected; }
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *pad) { (void)pad; return 1; }
SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *pad) { (void)pad; return NULL; }
SDL_GUID SDL_GetJoystickGUID(SDL_Joystick *joystick) { (void)joystick; return (SDL_GUID){{0}}; }
void SDL_GUIDToString(SDL_GUID guid, char *out, int size) { (void)guid; if (size > 0) snprintf(out, (size_t)size, "none"); }
const char *SDL_GetGamepadName(SDL_Gamepad *pad) { (void)pad; return "Nintendo Switch"; }
const char *SDL_GetGamepadPath(SDL_Gamepad *pad) { (void)pad; return "hid"; }
char *SDL_GetGamepadMapping(SDL_Gamepad *pad) { (void)pad; return NULL; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *pad) { (void)pad; return SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO; }
const char *SDL_GetGamepadStringForType(SDL_GamepadType type) { (void)type; return "switchpro"; }
Uint16 SDL_GetGamepadVendor(SDL_Gamepad *pad) { (void)pad; return 0x057E; }
Uint16 SDL_GetGamepadProduct(SDL_Gamepad *pad) { (void)pad; return 0x2009; }

/* By position, as SDL 3 names them and the PS3's are laid out: the bottom button, B here, is Cross. */
bool SDL_GetGamepadButton(SDL_Gamepad *pad, SDL_GamepadButton button)
{
    static const u64 bits[SDL_GAMEPAD_BUTTON_COUNT] = {
        [SDL_GAMEPAD_BUTTON_SOUTH] = HidNpadButton_B, [SDL_GAMEPAD_BUTTON_EAST] = HidNpadButton_A,
        [SDL_GAMEPAD_BUTTON_WEST] = HidNpadButton_Y, [SDL_GAMEPAD_BUTTON_NORTH] = HidNpadButton_X,
        [SDL_GAMEPAD_BUTTON_BACK] = HidNpadButton_Minus, [SDL_GAMEPAD_BUTTON_START] = HidNpadButton_Plus,
        [SDL_GAMEPAD_BUTTON_LEFT_STICK] = HidNpadButton_StickL, [SDL_GAMEPAD_BUTTON_RIGHT_STICK] = HidNpadButton_StickR,
        [SDL_GAMEPAD_BUTTON_LEFT_SHOULDER] = HidNpadButton_L, [SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER] = HidNpadButton_R,
        [SDL_GAMEPAD_BUTTON_DPAD_UP] = HidNpadButton_Up, [SDL_GAMEPAD_BUTTON_DPAD_DOWN] = HidNpadButton_Down,
        [SDL_GAMEPAD_BUTTON_DPAD_LEFT] = HidNpadButton_Left, [SDL_GAMEPAD_BUTTON_DPAD_RIGHT] = HidNpadButton_Right,
    };
    (void)pad;
    return button >= 0 && button < SDL_GAMEPAD_BUTTON_COUNT && (s_down & bits[button]) != 0;
}

Sint16 SDL_GetGamepadAxis(SDL_Gamepad *pad, SDL_GamepadAxis axis)
{
    (void)pad;
    switch (axis) {
    case SDL_GAMEPAD_AXIS_LEFTX:  return (Sint16)s_left.x;
    case SDL_GAMEPAD_AXIS_LEFTY:  return (Sint16)-s_left.y;     /* SDL's down is positive; libnx's is up */
    case SDL_GAMEPAD_AXIS_RIGHTX: return (Sint16)s_right.x;
    case SDL_GAMEPAD_AXIS_RIGHTY: return (Sint16)-s_right.y;
    case SDL_GAMEPAD_AXIS_LEFT_TRIGGER:  return s_down & HidNpadButton_ZL ? 32767 : 0;
    case SDL_GAMEPAD_AXIS_RIGHT_TRIGGER: return s_down & HidNpadButton_ZR ? 32767 : 0;
    }
    return 0;
}

/* (Not yet: the Switch Lite has no rumble.) */
bool SDL_RumbleGamepad(SDL_Gamepad *pad, Uint16 low, Uint16 high, Uint32 ms)
{
    (void)pad; (void)low; (void)high; (void)ms;
    return true;
}

bool SDL_SetHint(const char *name, const char *value) { (void)name; (void)value; return true; }

/* ---- no keyboard, no mouse ---------------------------------------------------------------- */

SDL_Window *SDL_GetKeyboardFocus(void) { return NULL; }
const bool *SDL_GetKeyboardState(int *numkeys)
{
    static const bool none[SDL_SCANCODE_COUNT];
    if (numkeys) *numkeys = SDL_SCANCODE_COUNT;
    return none;
}
SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode key, Uint16 *mod) { (void)key; (void)mod; return SDL_SCANCODE_UNKNOWN; }
SDL_MouseButtonFlags SDL_GetMouseState(float *x, float *y) { if (x) *x = 0; if (y) *y = 0; return 0; }
