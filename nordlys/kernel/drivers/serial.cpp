// 16550 UART driver (COM1). Used for kernel log output, the serial console
// TTY (ttyS0) and the automated test harness.
#include <kernel/arch.h>
#include <kernel/drivers/serial.h>

namespace serial {

namespace {
constexpr u16 COM1 = 0x3F8;
bool g_present = false;
RxHandler g_rx_handler = nullptr;
}  // namespace

void init() {
    using namespace arch;
    outb(COM1 + 1, 0x00);  // disable interrupts
    outb(COM1 + 3, 0x80);  // DLAB
    outb(COM1 + 0, 0x01);  // divisor 1 = 115200 baud
    outb(COM1 + 1, 0x00);
    outb(COM1 + 3, 0x03);  // 8N1
    outb(COM1 + 2, 0xC7);  // FIFO enable, clear, 14-byte threshold
    outb(COM1 + 4, 0x0B);  // DTR, RTS, OUT2
    // Loopback self-test.
    outb(COM1 + 4, 0x1E);
    outb(COM1 + 0, 0xAE);
    if (inb(COM1 + 0) != 0xAE) {
        g_present = false;
        return;
    }
    outb(COM1 + 4, 0x0F);
    g_present = true;
}

bool present() { return g_present; }

void putc(char c) {
    if (!g_present) return;
    for (int spin = 0; spin < 100000 && !(arch::inb(COM1 + 5) & 0x20); spin++) arch::pause();
    arch::outb(COM1, (u8)c);
}

void write(const char* s, usize n) {
    for (usize i = 0; i < n; i++) {
        if (s[i] == '\n') putc('\r');
        putc(s[i]);
    }
}

void write_raw(const char* s, usize n) {
    for (usize i = 0; i < n; i++) putc(s[i]);
}

int try_getc() {
    if (!g_present) return -1;
    if (arch::inb(COM1 + 5) & 1) return arch::inb(COM1);
    return -1;
}

void enable_rx_interrupt(RxHandler h) {
    g_rx_handler = h;
    arch::outb(COM1 + 1, 0x01);  // data available interrupt
}

void handle_irq() {
    int c;
    while ((c = try_getc()) >= 0)
        if (g_rx_handler) g_rx_handler((char)c);
}

}  // namespace serial
