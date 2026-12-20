// Input devices with a Linux evdev compatible interface (/dev/input/eventN).
#pragma once
#include <nstd/types.h>

namespace input {

constexpr u16 EV_SYN = 0, EV_KEY = 1, EV_REL = 2, EV_ABS = 3, EV_MSC = 4, EV_LED = 0x11, EV_REP = 0x14;
constexpr u16 SYN_REPORT = 0, SYN_DROPPED = 3;
constexpr u16 REL_X = 0, REL_Y = 1, REL_HWHEEL = 6, REL_WHEEL = 8;
constexpr u16 ABS_X = 0, ABS_Y = 1;
constexpr u16 BTN_LEFT = 0x110, BTN_RIGHT = 0x111, BTN_MIDDLE = 0x112, BTN_SIDE = 0x113, BTN_EXTRA = 0x114;
constexpr u16 KEY_MAX = 0x2ff;
constexpr u16 BUS_I8042 = 0x11, BUS_VIRTUAL = 0x06;

// Linux key codes used by the kernel itself.
enum Key : u16 {
    KEY_ESC = 1, KEY_1 = 2, KEY_2 = 3, KEY_6 = 7, KEY_0 = 11, KEY_MINUS = 12, KEY_EQUAL = 13, KEY_BACKSPACE = 14,
    KEY_TAB = 15, KEY_Q = 16, KEY_P = 25, KEY_LEFTBRACE = 26, KEY_RIGHTBRACE = 27, KEY_ENTER = 28,
    KEY_LEFTCTRL = 29, KEY_A = 30, KEY_SEMICOLON = 39, KEY_APOSTROPHE = 40, KEY_GRAVE = 41, KEY_LEFTSHIFT = 42,
    KEY_BACKSLASH = 43, KEY_Z = 44, KEY_SLASH = 53, KEY_RIGHTSHIFT = 54, KEY_KPASTERISK = 55, KEY_LEFTALT = 56,
    KEY_SPACE = 57, KEY_CAPSLOCK = 58, KEY_F1 = 59, KEY_F10 = 68, KEY_NUMLOCK = 69, KEY_SCROLLLOCK = 70,
    KEY_KP7 = 71, KEY_KP8 = 72, KEY_KP9 = 73, KEY_KPMINUS = 74, KEY_KP4 = 75, KEY_KP5 = 76, KEY_KP6 = 77,
    KEY_KPPLUS = 78, KEY_KP1 = 79, KEY_KP2 = 80, KEY_KP3 = 81, KEY_KP0 = 82, KEY_KPDOT = 83, KEY_102ND = 86,
    KEY_F11 = 87, KEY_F12 = 88, KEY_KPENTER = 96, KEY_RIGHTCTRL = 97, KEY_KPSLASH = 98, KEY_SYSRQ = 99,
    KEY_RIGHTALT = 100, KEY_HOME = 102, KEY_UP = 103, KEY_PAGEUP = 104, KEY_LEFT = 105, KEY_RIGHT = 106,
    KEY_END = 107, KEY_DOWN = 108, KEY_PAGEDOWN = 109, KEY_INSERT = 110, KEY_DELETE = 111, KEY_PAUSE = 119,
    KEY_LEFTMETA = 125, KEY_RIGHTMETA = 126, KEY_COMPOSE = 127,
};

struct Device;

struct DeviceInfo {
    const char* name;
    u16 bustype, vendor, product, version;
    u32 minor;          // /dev/input/event<minor-64>
    u64 evbits;         // bit per EV_* type
    u64 relbits;
    u64 absbits;
    bool all_keys;      // keyboard: every key code 1..255
    bool mouse_buttons; // BTN_LEFT..BTN_EXTRA
    i32 abs_max_x, abs_max_y;
};

void init();
Device* register_device(const DeviceInfo& info);
// Queues an event; sync() publishes the queued events plus SYN_REPORT.
// Callable from interrupt context.
void report(Device* d, u16 type, u16 code, i32 value);
void sync(Device* d);
// True while a client holds EVIOCGRAB on the device.
bool grabbed(Device* d);

// Console keyboard translation (keymap.cpp).
void console_key(u16 code, bool pressed, bool repeat);
bool set_keymap(const char* name);
const char* keymap_name();

}  // namespace input

namespace ps2 {
void init();
}
