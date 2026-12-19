#pragma once
#include <nstd/types.h>

namespace serial {
using RxHandler = void (*)(char c);
void init();
bool present();
void putc(char c);
void write(const char* s, usize n);      // translates \n to \r\n
void write_raw(const char* s, usize n);  // no translation
int try_getc();
void enable_rx_interrupt(RxHandler h);
void handle_irq();
}  // namespace serial
