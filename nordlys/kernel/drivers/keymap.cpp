// Console keyboard translation: Linux key codes -> bytes for the console TTY.
// Layouts: "no" (Norwegian, default) and "us". Dead keys produce their
// literal character.
#include <kernel/input.h>
#include <kernel/tty.h>

namespace input {

namespace {

struct Layout {
    const char* name;
    // Unicode code points for key codes 0..127: plain, shift, altgr.
    u16 plain[128], shift[128], altgr[128];
};

// Builds the US table at compile time.
constexpr Layout make_us() {
    Layout l{};
    l.name = "us";
    const char* row1 = "1234567890-=";
    const char* row1s = "!@#$%^&*()_+";
    for (int i = 0; i < 12; i++) {
        l.plain[2 + i] = (u16)row1[i];
        l.shift[2 + i] = (u16)row1s[i];
    }
    const char* rq = "qwertyuiop[]";
    const char* rqs = "QWERTYUIOP{}";
    for (int i = 0; i < 12; i++) {
        l.plain[16 + i] = (u16)rq[i];
        l.shift[16 + i] = (u16)rqs[i];
    }
    const char* ra = "asdfghjkl;'`";
    const char* ras = "ASDFGHJKL:\"~";
    for (int i = 0; i < 12; i++) {
        l.plain[30 + i] = (u16)ra[i];
        l.shift[30 + i] = (u16)ras[i];
    }
    l.plain[43] = '\\';
    l.shift[43] = '|';
    const char* rz = "zxcvbnm,./";
    const char* rzs = "ZXCVBNM<>?";
    for (int i = 0; i < 10; i++) {
        l.plain[44 + i] = (u16)rz[i];
        l.shift[44 + i] = (u16)rzs[i];
    }
    l.plain[86] = '\\';
    l.shift[86] = '|';
    return l;
}

constexpr Layout make_no() {
    Layout l = make_us();
    l.name = "no";
    // Number row: | 1 2 3 4 5 6 7 8 9 0 + backslash
    const char* row1s = "!\"#";
    l.shift[2] = (u16)row1s[0];
    l.shift[3] = (u16)row1s[1];
    l.shift[4] = (u16)row1s[2];
    l.shift[5] = 0xA4;  // ¤
    l.shift[6] = '%';
    l.shift[7] = '&';
    l.shift[8] = '/';
    l.shift[9] = '(';
    l.shift[10] = ')';
    l.shift[11] = '=';
    l.plain[12] = '+';
    l.shift[12] = '?';
    l.plain[13] = '\\';
    l.shift[13] = '`';
    l.altgr[13] = 0xB4;  // ´
    l.altgr[3] = '@';
    l.altgr[4] = 0xA3;    // £
    l.altgr[5] = '$';
    l.altgr[6] = 0x20AC;  // €
    l.altgr[8] = '{';
    l.altgr[9] = '[';
    l.altgr[10] = ']';
    l.altgr[11] = '}';
    l.altgr[18] = 0x20AC;  // AltGr+e
    l.plain[26] = 0xE5;    // å
    l.shift[26] = 0xC5;
    l.plain[27] = 0xA8;    // ¨
    l.shift[27] = '^';
    l.altgr[27] = '~';
    l.plain[39] = 0xF8;  // ø
    l.shift[39] = 0xD8;
    l.plain[40] = 0xE6;  // æ
    l.shift[40] = 0xC6;
    l.plain[41] = '|';
    l.shift[41] = 0xA7;  // §
    l.plain[43] = '\'';
    l.shift[43] = '*';
    l.plain[51] = ',';
    l.shift[51] = ';';
    l.plain[52] = '.';
    l.shift[52] = ':';
    l.plain[53] = '-';
    l.shift[53] = '_';
    l.plain[86] = '<';
    l.shift[86] = '>';
    l.altgr[50] = 0xB5;  // µ
    return l;
}

constinit Layout g_us = make_us();
constinit Layout g_no = make_no();
Layout* g_layout = &g_no;

bool g_shift_l, g_shift_r, g_ctrl_l, g_ctrl_r, g_alt, g_altgr, g_caps, g_num = true;

void emit(const char* s, usize n) {
    Tty* t = tty::console();
    if (t) tty::receive(t, reinterpret_cast<const u8*>(s), n);
}

void emit_cp(u32 cp, bool meta) {
    char b[5];
    usize n = 0;
    if (meta) b[n++] = 0x1b;
    if (cp < 0x80) b[n++] = (char)cp;
    else if (cp < 0x800) {
        b[n++] = (char)(0xC0 | (cp >> 6));
        b[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        b[n++] = (char)(0xE0 | (cp >> 12));
        b[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        b[n++] = (char)(0x80 | (cp & 0x3F));
    }
    emit(b, n);
}

bool is_letter_key(u16 c) { return (c >= 16 && c <= 25) || (c >= 30 && c <= 38) || (c >= 44 && c <= 50); }

}  // namespace

bool set_keymap(const char* name) {
    if (name[0] == 'u' && name[1] == 's' && !name[2]) g_layout = &g_us;
    else if (name[0] == 'n' && name[1] == 'o' && !name[2]) g_layout = &g_no;
    else return false;
    return true;
}

const char* keymap_name() { return g_layout->name; }

void console_key(u16 code, bool pressed, bool repeat) {
    switch (code) {
        case KEY_LEFTSHIFT: g_shift_l = pressed; return;
        case KEY_RIGHTSHIFT: g_shift_r = pressed; return;
        case KEY_LEFTCTRL: g_ctrl_l = pressed; return;
        case KEY_RIGHTCTRL: g_ctrl_r = pressed; return;
        case KEY_LEFTALT: g_alt = pressed; return;
        case KEY_RIGHTALT: g_altgr = pressed; return;
        case KEY_CAPSLOCK:
            if (pressed && !repeat) g_caps = !g_caps;
            return;
        case KEY_NUMLOCK:
            if (pressed && !repeat) g_num = !g_num;
            return;
    }
    if (!pressed) return;
    bool shift = g_shift_l || g_shift_r;
    bool ctrl = g_ctrl_l || g_ctrl_r;
    // Navigation and function keys (xterm/linux console sequences).
    const char* seq = nullptr;
    switch (code) {
        case KEY_UP: seq = "\x1b[A"; break;
        case KEY_DOWN: seq = "\x1b[B"; break;
        case KEY_RIGHT: seq = "\x1b[C"; break;
        case KEY_LEFT: seq = "\x1b[D"; break;
        case KEY_HOME: seq = "\x1b[1~"; break;
        case KEY_INSERT: seq = "\x1b[2~"; break;
        case KEY_DELETE: seq = "\x1b[3~"; break;
        case KEY_END: seq = "\x1b[4~"; break;
        case KEY_PAGEUP: seq = "\x1b[5~"; break;
        case KEY_PAGEDOWN: seq = "\x1b[6~"; break;
        case KEY_F1: seq = "\x1b[[A"; break;
        case KEY_F1 + 1: seq = "\x1b[[B"; break;
        case KEY_F1 + 2: seq = "\x1b[[C"; break;
        case KEY_F1 + 3: seq = "\x1b[[D"; break;
        case KEY_F1 + 4: seq = "\x1b[[E"; break;
        case KEY_F1 + 5: seq = "\x1b[17~"; break;
        case KEY_F1 + 6: seq = "\x1b[18~"; break;
        case KEY_F1 + 7: seq = "\x1b[19~"; break;
        case KEY_F1 + 8: seq = "\x1b[20~"; break;
        case KEY_F10: seq = "\x1b[21~"; break;
        case KEY_F11: seq = "\x1b[23~"; break;
        case KEY_F12: seq = "\x1b[24~"; break;
        case KEY_ESC: seq = "\x1b"; break;
        case KEY_TAB: seq = shift ? "\x1b[Z" : "\t"; break;
        case KEY_ENTER:
        case KEY_KPENTER: seq = "\r"; break;
        case KEY_BACKSPACE: seq = "\x7f"; break;
        case KEY_KPSLASH: seq = "/"; break;
        case KEY_KPASTERISK: seq = "*"; break;
        case KEY_KPMINUS: seq = "-"; break;
        case KEY_KPPLUS: seq = "+"; break;
    }
    if (!seq && code >= KEY_KP7 && code <= KEY_KPDOT && code != KEY_KPMINUS && code != KEY_KPPLUS) {
        static const char kp_num[] = "789-456+1230.";
        static const char* const kp_nav[] = {"\x1b[1~", "\x1b[A", "\x1b[5~", "-", "\x1b[D", "\x1b[G", "\x1b[C",
                                             "+",      "\x1b[4~", "\x1b[B", "\x1b[6~", "\x1b[2~", "\x1b[3~"};
        int i = code - KEY_KP7;
        if (g_num && !shift) {
            char c = kp_num[i];
            emit(&c, 1);
        } else {
            const char* s = kp_nav[i];
            usize n = 0;
            while (s[n]) n++;
            emit(s, n);
        }
        return;
    }
    if (seq) {
        if (g_alt && seq[0] != 0x1b) {
            char b[3] = {0x1b, seq[0], 0};
            emit(b, 2);
            return;
        }
        usize n = 0;
        while (seq[n]) n++;
        emit(seq, n);
        return;
    }
    if (code >= 128) return;
    if (ctrl) {
        // Control characters follow the physical US position.
        u16 base = g_us.plain[code];
        u8 c = 0;
        bool ok = true;
        if (base >= 'a' && base <= 'z') c = (u8)(base - 'a' + 1);
        else if (code == KEY_SPACE || code == KEY_2) c = 0;
        else if (code == KEY_LEFTBRACE) c = 0x1b;
        else if (code == KEY_BACKSLASH) c = 0x1c;
        else if (code == KEY_RIGHTBRACE) c = 0x1d;
        else if (code == KEY_6) c = 0x1e;
        else if (code == KEY_MINUS || code == KEY_SLASH) c = 0x1f;
        else ok = false;
        if (ok) {
            emit_cp(c, g_alt);
            return;
        }
    }
    if (code == KEY_SPACE) {
        emit_cp(' ', g_alt);
        return;
    }
    u16 cp;
    if (g_altgr && g_layout->altgr[code]) cp = g_layout->altgr[code];
    else {
        bool up = shift;
        if (g_caps && (is_letter_key(code) || g_layout->plain[code] >= 0xC0)) up = !up;
        cp = up ? g_layout->shift[code] : g_layout->plain[code];
    }
    if (!cp) return;
    emit_cp(cp, g_alt);
}

}  // namespace input
