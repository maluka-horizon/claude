#pragma once
#include <nstd/types.h>

// Framebuffer text console with a VT100/ANSI subset.
namespace fbcon {
void init();
bool active();
void write(const char* s, usize n);
void set_suspended(bool s);  // stop drawing (graphical session owns the framebuffer)
bool suspended();
int cols();
int rows();
void redraw_all();
}  // namespace fbcon
