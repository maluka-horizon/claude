#pragma once
#include <stdarg.h>
#include "types.h"

namespace nstd {

using FormatSink = void (*)(void* ctx, const char* s, usize n);

// printf-compatible formatting. Returns number of characters produced.
int vformat(FormatSink sink, void* ctx, const char* fmt, va_list ap);
int vsnformat(char* buf, usize cap, const char* fmt, va_list ap);
int snformat(char* buf, usize cap, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

}  // namespace nstd
