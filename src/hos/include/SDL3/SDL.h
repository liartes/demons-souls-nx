/* SDL3/SDL.h -- the part of SDL 3 ps3recomp's runtime calls, on libnx (src/platform/nx_sdl3.c).
 *
 * Off Windows the runtime reads its pads (cellPad.c) and plays its sound (cellAudio.c) through
 * SDL 3, which has no Switch backend. These are the functions those two files use, with SDL's
 * names and meanings: one controller (player 1 or the console in hand), one sound stream, and a
 * keyboard and a mouse nobody touches. A call the runtime adds later fails the build, not the game.
 */
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef uint8_t Uint8;
typedef uint16_t Uint16;
typedef int16_t Sint16;
typedef uint32_t Uint32;
typedef int64_t Sint64;
typedef uint32_t SDL_InitFlags;
typedef uint32_t SDL_JoystickID;
typedef uint32_t SDL_AudioDeviceID;
typedef uint32_t SDL_Keycode;
typedef struct SDL_Gamepad SDL_Gamepad;
typedef struct SDL_Joystick SDL_Joystick;
typedef struct SDL_AudioStream SDL_AudioStream;
typedef struct SDL_Window SDL_Window;
typedef struct SDL_GUID { Uint8 data[16]; } SDL_GUID;

#define SDL_INIT_AUDIO   0x00000010u
#define SDL_INIT_GAMEPAD 0x00002000u
SDL_InitFlags SDL_WasInit(SDL_InitFlags flags);
bool SDL_InitSubSystem(SDL_InitFlags flags);
const char *SDL_GetError(void);
int SDL_GetVersion(void);
#define SDL_VERSIONNUM_MAJOR(v) ((v) / 1000000)
#define SDL_VERSIONNUM_MINOR(v) (((v) / 1000) % 1000)
#define SDL_VERSIONNUM_MICRO(v) ((v) % 1000)
#define SDL_free free

typedef enum SDL_HintPriority { SDL_HINT_DEFAULT, SDL_HINT_NORMAL, SDL_HINT_OVERRIDE } SDL_HintPriority;
#define SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES        "SDL_AUDIO_DEVICE_SAMPLE_FRAMES"
#define SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS  "SDL_JOYSTICK_ALLOW_BACKGROUND_EVENTS"
bool SDL_SetHint(const char *name, const char *value);

/* ---- sound ------------------------------------------------------------------------------- */
typedef enum SDL_AudioFormat { SDL_AUDIO_F32 = 0x8120 } SDL_AudioFormat;
typedef struct SDL_AudioSpec { SDL_AudioFormat format; int channels; int freq; } SDL_AudioSpec;
typedef void (*SDL_AudioStreamCallback)(void *userdata, SDL_AudioStream *stream, int additional, int total);
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK ((SDL_AudioDeviceID)0xFFFFFFFFu)
SDL_AudioStream *SDL_OpenAudioDeviceStream(SDL_AudioDeviceID dev, const SDL_AudioSpec *spec,
                                           SDL_AudioStreamCallback callback, void *userdata);
SDL_AudioDeviceID SDL_GetAudioStreamDevice(SDL_AudioStream *stream);
bool SDL_GetAudioDeviceFormat(SDL_AudioDeviceID dev, SDL_AudioSpec *spec, int *sample_frames);
const char *SDL_GetCurrentAudioDriver(void);
bool SDL_ResumeAudioStreamDevice(SDL_AudioStream *stream);
bool SDL_PutAudioStreamData(SDL_AudioStream *stream, const void *buf, int len);
int SDL_GetAudioStreamQueued(SDL_AudioStream *stream);
void SDL_DestroyAudioStream(SDL_AudioStream *stream);

typedef enum SDL_ThreadPriority {
    SDL_THREAD_PRIORITY_LOW, SDL_THREAD_PRIORITY_NORMAL, SDL_THREAD_PRIORITY_HIGH, SDL_THREAD_PRIORITY_TIME_CRITICAL
} SDL_ThreadPriority;
bool SDL_SetCurrentThreadPriority(SDL_ThreadPriority priority);

/* ---- controllers ------------------------------------------------------------------------- */
typedef enum SDL_GamepadButton {
    SDL_GAMEPAD_BUTTON_INVALID = -1,
    SDL_GAMEPAD_BUTTON_SOUTH, SDL_GAMEPAD_BUTTON_EAST, SDL_GAMEPAD_BUTTON_WEST, SDL_GAMEPAD_BUTTON_NORTH,
    SDL_GAMEPAD_BUTTON_BACK, SDL_GAMEPAD_BUTTON_GUIDE, SDL_GAMEPAD_BUTTON_START,
    SDL_GAMEPAD_BUTTON_LEFT_STICK, SDL_GAMEPAD_BUTTON_RIGHT_STICK,
    SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER,
    SDL_GAMEPAD_BUTTON_DPAD_UP, SDL_GAMEPAD_BUTTON_DPAD_DOWN, SDL_GAMEPAD_BUTTON_DPAD_LEFT,
    SDL_GAMEPAD_BUTTON_DPAD_RIGHT, SDL_GAMEPAD_BUTTON_MISC1,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE1, SDL_GAMEPAD_BUTTON_LEFT_PADDLE1,
    SDL_GAMEPAD_BUTTON_RIGHT_PADDLE2, SDL_GAMEPAD_BUTTON_LEFT_PADDLE2, SDL_GAMEPAD_BUTTON_TOUCHPAD,
    SDL_GAMEPAD_BUTTON_COUNT
} SDL_GamepadButton;
typedef enum SDL_GamepadAxis {
    SDL_GAMEPAD_AXIS_LEFTX, SDL_GAMEPAD_AXIS_LEFTY, SDL_GAMEPAD_AXIS_RIGHTX, SDL_GAMEPAD_AXIS_RIGHTY,
    SDL_GAMEPAD_AXIS_LEFT_TRIGGER, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER
} SDL_GamepadAxis;
typedef enum SDL_GamepadType {
    SDL_GAMEPAD_TYPE_UNKNOWN, SDL_GAMEPAD_TYPE_STANDARD, SDL_GAMEPAD_TYPE_XBOX360, SDL_GAMEPAD_TYPE_XBOXONE,
    SDL_GAMEPAD_TYPE_PS3, SDL_GAMEPAD_TYPE_PS4, SDL_GAMEPAD_TYPE_PS5, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_PRO,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_LEFT, SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT,
    SDL_GAMEPAD_TYPE_NINTENDO_SWITCH_JOYCON_PAIR, SDL_GAMEPAD_TYPE_GAMECUBE
} SDL_GamepadType;
#define SDL_EVENT_JOYSTICK_AXIS_MOTION 0x600u
#define SDL_EVENT_GAMEPAD_STEAM_HANDLE_UPDATED 0x65Bu
void SDL_LockJoysticks(void);
void SDL_UnlockJoysticks(void);
void SDL_UpdateGamepads(void);
void SDL_FlushEvents(Uint32 first, Uint32 last);
SDL_JoystickID *SDL_GetGamepads(int *count);
SDL_JoystickID *SDL_GetJoysticks(int *count);
bool SDL_IsGamepad(SDL_JoystickID id);
const char *SDL_GetJoystickNameForID(SDL_JoystickID id);
Uint16 SDL_GetJoystickVendorForID(SDL_JoystickID id);
Uint16 SDL_GetJoystickProductForID(SDL_JoystickID id);
SDL_Gamepad *SDL_OpenGamepad(SDL_JoystickID id);
void SDL_CloseGamepad(SDL_Gamepad *pad);
bool SDL_GamepadConnected(SDL_Gamepad *pad);
SDL_JoystickID SDL_GetGamepadID(SDL_Gamepad *pad);
SDL_Joystick *SDL_GetGamepadJoystick(SDL_Gamepad *pad);
SDL_GUID SDL_GetJoystickGUID(SDL_Joystick *joystick);
void SDL_GUIDToString(SDL_GUID guid, char *out, int size);
const char *SDL_GetGamepadName(SDL_Gamepad *pad);
const char *SDL_GetGamepadPath(SDL_Gamepad *pad);
char *SDL_GetGamepadMapping(SDL_Gamepad *pad);
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad *pad);
const char *SDL_GetGamepadStringForType(SDL_GamepadType type);
Uint16 SDL_GetGamepadVendor(SDL_Gamepad *pad);
Uint16 SDL_GetGamepadProduct(SDL_Gamepad *pad);
bool SDL_GetGamepadButton(SDL_Gamepad *pad, SDL_GamepadButton button);
Sint16 SDL_GetGamepadAxis(SDL_Gamepad *pad, SDL_GamepadAxis axis);
bool SDL_RumbleGamepad(SDL_Gamepad *pad, Uint16 low, Uint16 high, Uint32 ms);

/* ---- the keyboard and the mouse nobody touches -------------------------------------------- */
typedef enum SDL_Scancode {
    SDL_SCANCODE_UNKNOWN = 0, SDL_SCANCODE_RETURN = 40, SDL_SCANCODE_ESCAPE = 41, SDL_SCANCODE_BACKSPACE = 42,
    SDL_SCANCODE_TAB = 43, SDL_SCANCODE_SPACE = 44, SDL_SCANCODE_MINUS = 45, SDL_SCANCODE_EQUALS = 46,
    SDL_SCANCODE_LEFTBRACKET = 47, SDL_SCANCODE_RIGHTBRACKET = 48, SDL_SCANCODE_BACKSLASH = 49,
    SDL_SCANCODE_SEMICOLON = 51, SDL_SCANCODE_APOSTROPHE = 52, SDL_SCANCODE_GRAVE = 53, SDL_SCANCODE_COMMA = 54,
    SDL_SCANCODE_PERIOD = 55, SDL_SCANCODE_SLASH = 56, SDL_SCANCODE_CAPSLOCK = 57, SDL_SCANCODE_F1 = 58,
    SDL_SCANCODE_PRINTSCREEN = 70, SDL_SCANCODE_SCROLLLOCK = 71, SDL_SCANCODE_PAUSE = 72, SDL_SCANCODE_INSERT = 73,
    SDL_SCANCODE_HOME = 74, SDL_SCANCODE_PAGEUP = 75, SDL_SCANCODE_DELETE = 76, SDL_SCANCODE_END = 77,
    SDL_SCANCODE_PAGEDOWN = 78, SDL_SCANCODE_RIGHT = 79, SDL_SCANCODE_LEFT = 80, SDL_SCANCODE_DOWN = 81,
    SDL_SCANCODE_UP = 82, SDL_SCANCODE_NUMLOCKCLEAR = 83, SDL_SCANCODE_KP_DIVIDE = 84, SDL_SCANCODE_KP_MULTIPLY = 85,
    SDL_SCANCODE_KP_MINUS = 86, SDL_SCANCODE_KP_PLUS = 87, SDL_SCANCODE_KP_ENTER = 88, SDL_SCANCODE_KP_1 = 89,
    SDL_SCANCODE_KP_0 = 98, SDL_SCANCODE_KP_PERIOD = 99, SDL_SCANCODE_NONUSBACKSLASH = 100,
    SDL_SCANCODE_APPLICATION = 101, SDL_SCANCODE_F13 = 104,
    SDL_SCANCODE_LCTRL = 224, SDL_SCANCODE_LSHIFT = 225, SDL_SCANCODE_LALT = 226, SDL_SCANCODE_LGUI = 227,
    SDL_SCANCODE_RCTRL = 228, SDL_SCANCODE_RSHIFT = 229, SDL_SCANCODE_RALT = 230, SDL_SCANCODE_RGUI = 231,
    SDL_SCANCODE_COUNT = 512
} SDL_Scancode;
typedef Uint32 SDL_MouseButtonFlags;
#define SDL_BUTTON_LMASK  1u
#define SDL_BUTTON_MMASK  2u
#define SDL_BUTTON_RMASK  4u
#define SDL_BUTTON_X1MASK 8u
#define SDL_BUTTON_X2MASK 16u
SDL_Window *SDL_GetKeyboardFocus(void);
const bool *SDL_GetKeyboardState(int *numkeys);
SDL_Scancode SDL_GetScancodeFromKey(SDL_Keycode key, Uint16 *modstate);
SDL_MouseButtonFlags SDL_GetMouseState(float *x, float *y);

#ifdef __cplusplus
}
#endif
