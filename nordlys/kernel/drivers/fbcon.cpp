// Framebuffer text console. Keeps a character grid and renders anti-aliased
// glyphs from an atlas generated at build time (tools/mkfont).
#include <kernel/boot.h>
#include <kernel/fbcon.h>
#include <kernel/spinlock.h>
#include "font_console.h"

extern "C" void* memset(void*, int, size_t);
extern "C" void* memmove(void*, const void*, size_t);

namespace fbcon {

namespace {

struct Cell {
    u16 ch;
    u8 fg, bg;
};

constexpr int MAX_COLS = 400, MAX_ROWS = 200;
Cell g_grid[MAX_ROWS][MAX_COLS];
bool g_dirty[MAX_ROWS];
int g_cols = 0, g_rows = 0;
int g_cx = 0, g_cy = 0;
u8 g_fg = 7, g_bg = 0;
bool g_bold = false, g_inverse = false;
bool g_active = false, g_suspended = false;
int g_off_x = 0, g_off_y = 0;
Spinlock g_lock("fbcon");

// ANSI parser state
enum class St { Normal, Esc, Csi, Osc };
St g_st = St::Normal;
int g_params[16];
int g_nparams = 0;
bool g_private = false;
int g_saved_x = 0, g_saved_y = 0;
// UTF-8 decoder
u32 g_utf_cp = 0;
int g_utf_need = 0;

// Fluent-inspired dark palette (RGB)
const u32 g_palette[16] = {
    0x1c1c1c, 0xe74856, 0x16c60c, 0xc19c00, 0x3b78ff, 0x881798, 0x3a96dd, 0xcccccc,
    0x767676, 0xf04e5e, 0x45e03a, 0xf9f1a5, 0x6b9cff, 0xb4009e, 0x61d6d6, 0xf2f2f2,
};

inline u32 pack(u32 rgb) {
    auto& fb = g_boot.fb;
    u32 r = (rgb >> 16) & 0xff, g = (rgb >> 8) & 0xff, b = rgb & 0xff;
    return (r << fb.red_shift) | (g << fb.green_shift) | (b << fb.blue_shift);
}

void draw_cell(int col, int row, bool cursor) {
    auto& fb = g_boot.fb;
    Cell c = g_grid[row][col];
    u32 fg = g_palette[c.fg & 15], bg = g_palette[c.bg & 15];
    if (cursor) {
        u32 t = fg;
        fg = bg;
        bg = t;
    }
    u32 ch = c.ch;
    if (ch < FONT_FIRST || ch > FONT_LAST) ch = '?';
    const u8* glyph = &font_atlas[(ch - FONT_FIRST) * FONT_W * FONT_H];
    int px = g_off_x + col * FONT_W, py = g_off_y + row * FONT_H;
    u32 fr = (fg >> 16) & 255, fgc = (fg >> 8) & 255, fbl = fg & 255;
    u32 br = (bg >> 16) & 255, bgc = (bg >> 8) & 255, bbl = bg & 255;
    u32 bgp = pack(bg), fgp = pack(fg);
    for (int y = 0; y < FONT_H; y++) {
        u32* line = reinterpret_cast<u32*>(fb.virt + (u64)(py + y) * fb.pitch) + px;
        const u8* g = glyph + y * FONT_W;
        for (int x = 0; x < FONT_W; x++) {
            u32 a = g[x];
            if (a == 0) line[x] = bgp;
            else if (a == 255) line[x] = fgp;
            else {
                u32 r = (fr * a + br * (255 - a)) / 255;
                u32 gg = (fgc * a + bgc * (255 - a)) / 255;
                u32 b = (fbl * a + bbl * (255 - a)) / 255;
                line[x] = pack((r << 16) | (gg << 8) | b);
            }
        }
    }
}

void flush() {
    if (!g_active || g_suspended) return;
    for (int r = 0; r < g_rows; r++) {
        if (!g_dirty[r]) continue;
        for (int c = 0; c < g_cols; c++) draw_cell(c, r, false);
        g_dirty[r] = false;
    }
    if (g_cx < g_cols && g_cy < g_rows) draw_cell(g_cx, g_cy, true);
}

void clear_row(int r, int from = 0, int to = -1) {
    if (to < 0) to = g_cols;
    for (int c = from; c < to; c++) g_grid[r][c] = {' ', g_fg, g_bg};
    g_dirty[r] = true;
}

void scroll_up() {
    memmove(&g_grid[0][0], &g_grid[1][0], sizeof(Cell) * MAX_COLS * (g_rows - 1));
    clear_row(g_rows - 1);
    for (int r = 0; r < g_rows; r++) g_dirty[r] = true;
}

void newline() {
    g_dirty[g_cy] = true;
    g_cx = 0;
    if (++g_cy >= g_rows) {
        g_cy = g_rows - 1;
        scroll_up();
    }
}

void put_glyph(u32 cp) {
    if (g_cx >= g_cols) newline();
    u8 fg = g_fg, bg = g_bg;
    if (g_bold && fg < 8) fg += 8;
    if (g_inverse) {
        u8 t = fg;
        fg = bg;
        bg = t;
    }
    g_grid[g_cy][g_cx] = {(u16)(cp > 0xffff ? '?' : cp), fg, bg};
    g_dirty[g_cy] = true;
    g_cx++;
}

void sgr() {
    if (g_nparams == 0) g_params[g_nparams++] = 0;
    for (int i = 0; i < g_nparams; i++) {
        int p = g_params[i];
        if (p == 0) {
            g_fg = 7;
            g_bg = 0;
            g_bold = g_inverse = false;
        } else if (p == 1) g_bold = true;
        else if (p == 22) g_bold = false;
        else if (p == 7) g_inverse = true;
        else if (p == 27) g_inverse = false;
        else if (p >= 30 && p <= 37) g_fg = (u8)(p - 30);
        else if (p == 39) g_fg = 7;
        else if (p >= 40 && p <= 47) g_bg = (u8)(p - 40);
        else if (p == 49) g_bg = 0;
        else if (p >= 90 && p <= 97) g_fg = (u8)(p - 90 + 8);
        else if (p >= 100 && p <= 107) g_bg = (u8)(p - 100 + 8);
        else if ((p == 38 || p == 48) && i + 1 < g_nparams) {
            // 256-colour / truecolour: approximate to the nearest basic colour.
            if (g_params[i + 1] == 5 && i + 2 < g_nparams) {
                int v = g_params[i + 2] & 15;
                if (p == 38) g_fg = (u8)v;
                else g_bg = (u8)v;
                i += 2;
            } else if (g_params[i + 1] == 2) {
                i += 4;
            }
        }
    }
}

void csi(char f) {
    int p0 = g_nparams > 0 ? g_params[0] : 0;
    int p1 = g_nparams > 1 ? g_params[1] : 0;
    auto clampxy = [] {
        if (g_cx < 0) g_cx = 0;
        if (g_cy < 0) g_cy = 0;
        if (g_cx >= g_cols) g_cx = g_cols - 1;
        if (g_cy >= g_rows) g_cy = g_rows - 1;
    };
    g_dirty[g_cy] = true;
    switch (f) {
        case 'A': g_cy -= p0 ? p0 : 1; break;
        case 'B': g_cy += p0 ? p0 : 1; break;
        case 'C': g_cx += p0 ? p0 : 1; break;
        case 'D': g_cx -= p0 ? p0 : 1; break;
        case 'E': g_cy += p0 ? p0 : 1; g_cx = 0; break;
        case 'F': g_cy -= p0 ? p0 : 1; g_cx = 0; break;
        case 'G': g_cx = (p0 ? p0 : 1) - 1; break;
        case 'd': g_cy = (p0 ? p0 : 1) - 1; break;
        case 'H':
        case 'f':
            g_cy = (p0 ? p0 : 1) - 1;
            g_cx = (p1 ? p1 : 1) - 1;
            break;
        case 'J':
            if (p0 == 0) {
                clear_row(g_cy, g_cx);
                for (int r = g_cy + 1; r < g_rows; r++) clear_row(r);
            } else if (p0 == 1) {
                clear_row(g_cy, 0, g_cx + 1);
                for (int r = 0; r < g_cy; r++) clear_row(r);
            } else {
                for (int r = 0; r < g_rows; r++) clear_row(r);
            }
            break;
        case 'K':
            if (p0 == 0) clear_row(g_cy, g_cx);
            else if (p0 == 1) clear_row(g_cy, 0, g_cx + 1);
            else clear_row(g_cy);
            break;
        case 'm': sgr(); break;
        case 's': g_saved_x = g_cx; g_saved_y = g_cy; break;
        case 'u': g_cx = g_saved_x; g_cy = g_saved_y; break;
        default: break;
    }
    clampxy();
    g_dirty[g_cy] = true;
}

void feed(u8 c) {
    switch (g_st) {
        case St::Normal:
            if (g_utf_need) {
                if ((c & 0xC0) == 0x80) {
                    g_utf_cp = (g_utf_cp << 6) | (c & 0x3F);
                    if (--g_utf_need == 0) put_glyph(g_utf_cp);
                    return;
                }
                g_utf_need = 0;
                put_glyph('?');
            }
            if (c == 0x1b) {
                g_st = St::Esc;
            } else if (c == '\n') {
                newline();
            } else if (c == '\r') {
                g_dirty[g_cy] = true;
                g_cx = 0;
            } else if (c == '\b') {
                if (g_cx > 0) g_cx--;
                g_dirty[g_cy] = true;
            } else if (c == '\t') {
                int n = 8 - (g_cx % 8);
                while (n-- > 0 && g_cx < g_cols) put_glyph(' ');
            } else if (c == 7) {
            } else if (c >= 0xC0 && c < 0xE0) {
                g_utf_cp = c & 0x1F;
                g_utf_need = 1;
            } else if (c >= 0xE0 && c < 0xF0) {
                g_utf_cp = c & 0x0F;
                g_utf_need = 2;
            } else if (c >= 0xF0) {
                g_utf_cp = c & 0x07;
                g_utf_need = 3;
            } else if (c >= 0x20 && c < 0x80) {
                put_glyph(c);
            }
            break;
        case St::Esc:
            if (c == '[') {
                g_st = St::Csi;
                g_nparams = 0;
                g_private = false;
                for (int& p : g_params) p = 0;
            } else if (c == ']') {
                g_st = St::Osc;
            } else if (c == 'c') {
                g_fg = 7;
                g_bg = 0;
                for (int r = 0; r < g_rows; r++) clear_row(r);
                g_cx = g_cy = 0;
                g_st = St::Normal;
            } else {
                g_st = St::Normal;
            }
            break;
        case St::Csi:
            if (c >= '0' && c <= '9') {
                if (g_nparams == 0) g_nparams = 1;
                g_params[g_nparams - 1] = g_params[g_nparams - 1] * 10 + (c - '0');
            } else if (c == ';') {
                if (g_nparams == 0) g_nparams = 1;
                if (g_nparams < 16) g_nparams++;
            } else if (c == '?' || c == '>' || c == '=') {
                g_private = true;
            } else if (c >= 0x40 && c <= 0x7e) {
                if (!g_private) csi((char)c);
                g_st = St::Normal;
            }
            break;
        case St::Osc:
            if (c == 7 || c == 0x1b) g_st = St::Normal;
            break;
    }
}

}  // namespace

void init() {
    if (!g_boot.has_fb || g_boot.fb.bpp != 32) return;
    auto& fb = g_boot.fb;
    g_cols = (int)(fb.width / FONT_W);
    g_rows = (int)(fb.height / FONT_H);
    if (g_cols > MAX_COLS) g_cols = MAX_COLS;
    if (g_rows > MAX_ROWS) g_rows = MAX_ROWS;
    g_off_x = (int)(fb.width - g_cols * FONT_W) / 2;
    g_off_y = (int)(fb.height - g_rows * FONT_H) / 2;
    // Clear whole framebuffer to background colour.
    u32 bgp = pack(g_palette[0]);
    for (u32 y = 0; y < fb.height; y++) {
        u32* line = reinterpret_cast<u32*>(fb.virt + (u64)y * fb.pitch);
        for (u32 x = 0; x < fb.width; x++) line[x] = bgp;
    }
    for (int r = 0; r < g_rows; r++) clear_row(r);
    g_active = true;
}

bool active() { return g_active; }
int cols() { return g_cols; }
int rows() { return g_rows; }
bool suspended() { return g_suspended; }

void set_suspended(bool s) {
    bool irq = g_lock.lock();
    g_suspended = s;
    if (!s)
        for (int r = 0; r < g_rows; r++) g_dirty[r] = true;
    g_lock.unlock(irq);
    if (!s) redraw_all();
}

void redraw_all() {
    bool irq = g_lock.lock();
    for (int r = 0; r < g_rows; r++) g_dirty[r] = true;
    flush();
    g_lock.unlock(irq);
}

void write(const char* s, usize n) {
    if (!g_active) return;
    bool irq = g_lock.lock();
    if (g_cx < g_cols && g_cy < g_rows) g_dirty[g_cy] = true;  // erase cursor
    for (usize i = 0; i < n; i++) feed((u8)s[i]);
    flush();
    g_lock.unlock(irq);
}

}  // namespace fbcon
