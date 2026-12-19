// Freestanding implementations of the C memory/string primitives used by both
// the kernel and native userland. Uses x86 string instructions where that is
// the fastest portable option (ERMS makes rep movsb/stosb fast).
#include <nstd/types.h>

extern "C" {

void* memcpy(void* dst, const void* src, size_t n) {
#if defined(__x86_64__) || defined(__i386__)
    void* d = dst;
    asm volatile("rep movsb" : "+D"(d), "+S"(src), "+c"(n) : : "memory");
#else
    u8* d = static_cast<u8*>(dst);
    const u8* s = static_cast<const u8*>(src);
    while (n--) *d++ = *s++;
#endif
    return dst;
}

void* memset(void* dst, int c, size_t n) {
#if defined(__x86_64__) || defined(__i386__)
    void* d = dst;
    asm volatile("rep stosb" : "+D"(d), "+c"(n) : "a"(c) : "memory");
#else
    u8* d = static_cast<u8*>(dst);
    while (n--) *d++ = (u8)c;
#endif
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    u8* d = static_cast<u8*>(dst);
    const u8* s = static_cast<const u8*>(src);
    if (d == s || n == 0) return dst;
    if (d < s || d >= s + n) return memcpy(dst, src, n);
#if defined(__x86_64__) || defined(__i386__)
    // Overlapping with dst after src: copy backwards.
    d += n - 1;
    s += n - 1;
    asm volatile("std; rep movsb; cld" : "+D"(d), "+S"(s), "+c"(n) : : "memory");
#else
    while (n--) d[n] = s[n];
#endif
    return dst;
}

int memcmp(const void* a, const void* b, size_t n) {
    const u8* x = static_cast<const u8*>(a);
    const u8* y = static_cast<const u8*>(b);
    for (size_t i = 0; i < n; i++)
        if (x[i] != y[i]) return x[i] < y[i] ? -1 : 1;
    return 0;
}

void* memchr(const void* s, int c, size_t n) {
    const u8* p = static_cast<const u8*>(s);
    for (size_t i = 0; i < n; i++)
        if (p[i] == (u8)c) return const_cast<u8*>(p + i);
    return nullptr;
}

size_t strlen(const char* s) {
    const char* p = s;
    while (*p) p++;
    return (size_t)(p - s);
}

size_t strnlen(const char* s, size_t max) {
    size_t i = 0;
    while (i < max && s[i]) i++;
    return i;
}

int strcmp(const char* a, const char* b) {
    while (*a && *a == *b) a++, b++;
    return (u8)*a - (u8)*b;
}

int strncmp(const char* a, const char* b, size_t n) {
    for (; n; n--, a++, b++) {
        if (*a != *b) return (u8)*a - (u8)*b;
        if (!*a) return 0;
    }
    return 0;
}

char* strcpy(char* d, const char* s) {
    char* r = d;
    while ((*d++ = *s++)) {
    }
    return r;
}

char* strncpy(char* d, const char* s, size_t n) {
    size_t i = 0;
    for (; i < n && s[i]; i++) d[i] = s[i];
    for (; i < n; i++) d[i] = 0;
    return d;
}

size_t strlcpy(char* d, const char* s, size_t n) {
    size_t len = strlen(s);
    if (n) {
        size_t c = len < n - 1 ? len : n - 1;
        memcpy(d, s, c);
        d[c] = 0;
    }
    return len;
}

char* strchr(const char* s, int c) {
    for (;; s++) {
        if (*s == (char)c) return const_cast<char*>(s);
        if (!*s) return nullptr;
    }
}

char* strrchr(const char* s, int c) {
    const char* r = nullptr;
    for (;; s++) {
        if (*s == (char)c) r = s;
        if (!*s) return const_cast<char*>(r);
    }
}

char* strstr(const char* h, const char* n) {
    size_t nl = strlen(n);
    if (!nl) return const_cast<char*>(h);
    for (; *h; h++)
        if (*h == *n && strncmp(h, n, nl) == 0) return const_cast<char*>(h);
    return nullptr;
}

}  // extern "C"
