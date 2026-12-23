#pragma once
#include <stdarg.h>
#include <nstd/types.h>

enum LogLevel { LOG_DEBUG = 0, LOG_INFO = 1, LOG_WARN = 2, LOG_ERROR = 3 };

void kprintf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
void vkprintf(const char* fmt, va_list ap);
void klog(int level, const char* subsys, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
[[noreturn]] void panic(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// Enables mirroring of log output to the framebuffer console.
void log_enable_fbcon(bool on);
// Copies up to `cap` bytes of the kernel log ring (oldest first). Returns length.
usize log_read_ring(char* out, usize cap, usize offset);
usize log_ring_size();
extern int g_log_level;

#define KASSERT(cond)                                                                     \
    do {                                                                                  \
        if (__builtin_expect(!(cond), 0)) panic("assertion failed: %s (%s:%d)", #cond, __FILE__, __LINE__); \
    } while (0)

#define LOG(level, subsys, ...) klog(level, subsys, __VA_ARGS__)
#define LOGD(subsys, ...) klog(LOG_DEBUG, subsys, __VA_ARGS__)
#define LOGI(subsys, ...) klog(LOG_INFO, subsys, __VA_ARGS__)
#define LOGW(subsys, ...) klog(LOG_WARN, subsys, __VA_ARGS__)
#define LOGE(subsys, ...) klog(LOG_ERROR, subsys, __VA_ARGS__)
