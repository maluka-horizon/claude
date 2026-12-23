// i8042 PS/2 controller: keyboard (scan code set 2 translated to set 1) and
// mouse (IntelliMouse wheel protocol when available).
#include <kernel/arch.h>
#include <kernel/input.h>
#include <kernel/interrupts.h>
#include <kernel/log.h>
#include <kernel/time.h>

namespace ps2 {

namespace {

constexpr u16 DATA = 0x60, STATUS = 0x64, CMD = 0x64;

input::Device* g_kbd = nullptr;
input::Device* g_mouse = nullptr;
bool g_wheel = false;
u8 g_packet[4];
int g_packet_len = 0;
u8 g_prev_buttons = 0;
bool g_e0 = false;
int g_e1 = 0;
u64 g_key_down[2];  // keys currently down (for repeat detection), codes < 128

bool wait_input_clear() {
    for (int i = 0; i < 100000; i++) {
        if (!(arch::inb(STATUS) & 2)) return true;
        arch::pause();
    }
    return false;
}

bool wait_output_full() {
    for (int i = 0; i < 200000; i++) {
        if (arch::inb(STATUS) & 1) return true;
        time::busy_wait_us(1);
    }
    return false;
}

void cmd(u8 c) {
    wait_input_clear();
    arch::outb(CMD, c);
}

void data_out(u8 v) {
    wait_input_clear();
    arch::outb(DATA, v);
}

int data_in() {
    if (!wait_output_full()) return -1;
    return arch::inb(DATA);
}

void flush() {
    for (int i = 0; i < 64 && (arch::inb(STATUS) & 1); i++) arch::inb(DATA);
}

// Sends a byte to a device and waits for ACK (0xFA). aux = mouse port.
bool dev_send(bool aux, u8 v) {
    for (int tries = 0; tries < 3; tries++) {
        if (aux) cmd(0xD4);
        data_out(v);
        int r = data_in();
        if (r == 0xFA) return true;
        if (r != 0xFE) return false;  // not "resend"
    }
    return false;
}

void key_event(u16 code, bool pressed) {
    bool repeat = false;
    if (code < 128) {
        u64 bit = 1ull << (code % 64);
        repeat = pressed && (g_key_down[code / 64] & bit);
        if (pressed) g_key_down[code / 64] |= bit;
        else g_key_down[code / 64] &= ~bit;
    }
    if (g_kbd) {
        input::report(g_kbd, input::EV_KEY, code, pressed ? (repeat ? 2 : 1) : 0);
        input::sync(g_kbd);
        if (input::grabbed(g_kbd)) return;
    }
    input::console_key(code, pressed, repeat);
}

u16 extended_code(u8 sc) {
    switch (sc) {
        case 0x1C: return input::KEY_KPENTER;
        case 0x1D: return input::KEY_RIGHTCTRL;
        case 0x35: return input::KEY_KPSLASH;
        case 0x37: return input::KEY_SYSRQ;
        case 0x38: return input::KEY_RIGHTALT;
        case 0x47: return input::KEY_HOME;
        case 0x48: return input::KEY_UP;
        case 0x49: return input::KEY_PAGEUP;
        case 0x4B: return input::KEY_LEFT;
        case 0x4D: return input::KEY_RIGHT;
        case 0x4F: return input::KEY_END;
        case 0x50: return input::KEY_DOWN;
        case 0x51: return input::KEY_PAGEDOWN;
        case 0x52: return input::KEY_INSERT;
        case 0x53: return input::KEY_DELETE;
        case 0x5B: return input::KEY_LEFTMETA;
        case 0x5C: return input::KEY_RIGHTMETA;
        case 0x5D: return input::KEY_COMPOSE;
    }
    return 0;
}

void kbd_byte(u8 b) {
    if (b == 0xE0) {
        g_e0 = true;
        return;
    }
    if (b == 0xE1) {
        g_e1 = 2;
        return;
    }
    if (g_e1) {
        // Pause: E1 1D 45 E1 9D C5 (press only).
        if (--g_e1 == 0 && b == 0x45) {
            key_event(input::KEY_PAUSE, true);
            key_event(input::KEY_PAUSE, false);
        }
        return;
    }
    if (b == 0xFA || b == 0xFE || b == 0x00 || b == 0xFF) return;  // ACK/resend/errors
    bool pressed = !(b & 0x80);
    u8 sc = b & 0x7F;
    u16 code;
    if (g_e0) {
        g_e0 = false;
        if (sc == 0x2A || sc == 0x36) return;  // fake shifts
        code = extended_code(sc);
        if (!code) return;
    } else {
        code = sc;  // set 1 make codes 1..88 equal Linux key codes
        if (sc > 88) return;
    }
    key_event(code, pressed);
}

void mouse_byte(u8 b) {
    if (g_packet_len == 0 && !(b & 0x08)) return;  // resynchronize
    g_packet[g_packet_len++] = b;
    int need = g_wheel ? 4 : 3;
    if (g_packet_len < need) return;
    g_packet_len = 0;
    u8 b0 = g_packet[0];
    if (b0 & 0xC0) return;  // overflow
    i32 dx = (i32)g_packet[1] - ((b0 << 4) & 0x100);
    i32 dy = (i32)g_packet[2] - ((b0 << 3) & 0x100);
    if (!g_mouse) return;
    if (dx) input::report(g_mouse, input::EV_REL, input::REL_X, dx);
    if (dy) input::report(g_mouse, input::EV_REL, input::REL_Y, -dy);
    if (g_wheel) {
        i32 dz = (i32)(i8)(g_packet[3] << 4) >> 4;
        if (dz) input::report(g_mouse, input::EV_REL, input::REL_WHEEL, -dz);
    }
    u8 buttons = b0 & 7;
    u8 changed = buttons ^ g_prev_buttons;
    if (changed & 1) input::report(g_mouse, input::EV_KEY, input::BTN_LEFT, buttons & 1);
    if (changed & 2) input::report(g_mouse, input::EV_KEY, input::BTN_RIGHT, (buttons >> 1) & 1);
    if (changed & 4) input::report(g_mouse, input::EV_KEY, input::BTN_MIDDLE, (buttons >> 2) & 1);
    g_prev_buttons = buttons;
    input::sync(g_mouse);
}

void irq_handler(TrapFrame*, void*) {
    for (int i = 0; i < 16; i++) {
        u8 st = arch::inb(STATUS);
        if (!(st & 1)) break;
        u8 b = arch::inb(DATA);
        if (st & 0x20) mouse_byte(b);
        else kbd_byte(b);
    }
}

bool set_sample_rate(u8 r) { return dev_send(true, 0xF3) && dev_send(true, r); }

}  // namespace

void init() {
    // Probe: a missing controller reads as 0xFF.
    if (arch::inb(STATUS) == 0xFF) {
        LOGI("ps2", "no i8042 controller");
        return;
    }
    cmd(0xAD);  // disable keyboard port
    cmd(0xA7);  // disable aux port
    flush();
    cmd(0x20);
    int cfg = data_in();
    if (cfg < 0) {
        LOGW("ps2", "controller does not respond");
        return;
    }
    cfg &= ~0x03;  // no interrupts during setup
    cfg |= 0x40;   // scan code translation (set 2 -> set 1)
    cmd(0x60);
    data_out((u8)cfg);
    bool dual = cfg & 0x20;
    cmd(0xAB);  // test port 1
    bool kbd_ok = data_in() == 0x00;
    bool aux_ok = false;
    if (dual) {
        cmd(0xA9);
        aux_ok = data_in() == 0x00;
    }
    if (kbd_ok) cmd(0xAE);
    if (aux_ok) cmd(0xA8);
    flush();

    if (kbd_ok) {
        // Defaults + enable scanning; a full reset is slow and unnecessary.
        dev_send(false, 0xF6);
        dev_send(false, 0xF4);
        input::DeviceInfo ki{};
        ki.name = "AT Translated Set 2 keyboard";
        ki.bustype = input::BUS_I8042;
        ki.vendor = 1;
        ki.product = 1;
        ki.version = 0xab41;
        ki.minor = 64;
        ki.evbits = (1ull << input::EV_SYN) | (1ull << input::EV_KEY) | (1ull << input::EV_REP);
        ki.all_keys = true;
        g_kbd = input::register_device(ki);
    }
    if (aux_ok) {
        if (dev_send(true, 0xF6)) {
            // IntelliMouse: sample rates 200, 100, 80 then read the device ID.
            if (set_sample_rate(200) && set_sample_rate(100) && set_sample_rate(80) && dev_send(true, 0xF2)) {
                int id = data_in();
                g_wheel = id == 3;
            }
            set_sample_rate(100);
            dev_send(true, 0xF4);
            input::DeviceInfo mi{};
            mi.name = g_wheel ? "ImExPS/2 Generic Explorer Mouse" : "PS/2 Generic Mouse";
            mi.bustype = input::BUS_I8042;
            mi.vendor = 2;
            mi.product = g_wheel ? 3 : 1;
            mi.minor = 65;
            mi.evbits = (1ull << input::EV_SYN) | (1ull << input::EV_KEY) | (1ull << input::EV_REL);
            mi.relbits = (1ull << input::REL_X) | (1ull << input::REL_Y) | (g_wheel ? (1ull << input::REL_WHEEL) : 0);
            mi.mouse_buttons = true;
            g_mouse = input::register_device(mi);
        } else {
            aux_ok = false;
        }
    }
    flush();
    u8 v = irq::alloc_vector();
    irq::set_handler(v, irq_handler);
    if (kbd_ok) irq::route_isa_irq(1, v);
    if (aux_ok) irq::route_isa_irq(12, v);
    cmd(0x20);
    cfg = data_in();
    if (cfg >= 0) {
        cfg |= (kbd_ok ? 0x01 : 0) | (aux_ok ? 0x02 : 0);
        cmd(0x60);
        data_out((u8)cfg);
    }
    LOGI("ps2", "keyboard %s, mouse %s%s, keymap %s", kbd_ok ? "ok" : "absent", aux_ok ? "ok" : "absent",
         g_wheel ? " (wheel)" : "", input::keymap_name());
}

}  // namespace ps2
