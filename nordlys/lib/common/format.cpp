// printf-style formatting engine shared by kernel log output and native libc.
// Floating point conversions are compiled only when NSTD_FORMAT_FLOAT is set
// (the kernel is built without FPU/SSE support).
#include <stdarg.h>
#include <nstd/format.h>

extern "C" size_t strlen(const char*);
extern "C" size_t strnlen(const char*, size_t);

namespace {

struct Out {
    nstd::FormatSink sink;
    void* ctx;
    int count;
    void put(const char* s, usize n) {
        if (n) sink(ctx, s, n);
        count += (int)n;
    }
    void pad(char c, int n) {
        char buf[32];
        for (int i = 0; i < 32; i++) buf[i] = c;
        while (n > 0) {
            int k = n > 32 ? 32 : n;
            put(buf, (usize)k);
            n -= k;
        }
    }
};

struct Spec {
    bool left = false, plus = false, space = false, alt = false, zero = false;
    int width = 0;
    int prec = -1;
};

void emit_number(Out& o, const Spec& sp, u64 v, bool neg, unsigned base, bool upper) {
    char digits[72];
    int n = 0;
    const char* tab = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    if (v == 0 && sp.prec != 0) digits[n++] = '0';
    while (v) {
        digits[n++] = tab[v % base];
        v /= base;
    }
    int prec_zeros = sp.prec > n ? sp.prec - n : 0;
    char prefix[3];
    int pn = 0;
    if (neg) prefix[pn++] = '-';
    else if (sp.plus) prefix[pn++] = '+';
    else if (sp.space) prefix[pn++] = ' ';
    if (sp.alt && base == 16 && (n > 1 || digits[0] != '0')) {
        prefix[pn++] = '0';
        prefix[pn++] = upper ? 'X' : 'x';
    } else if (sp.alt && base == 8 && prec_zeros == 0 && digits[n - 1] != '0') {
        prec_zeros = 1;
    }
    int total = pn + prec_zeros + n;
    int padn = sp.width > total ? sp.width - total : 0;
    bool zpad = sp.zero && !sp.left && sp.prec < 0;
    if (!sp.left && !zpad) o.pad(' ', padn);
    o.put(prefix, (usize)pn);
    if (zpad) o.pad('0', padn);
    o.pad('0', prec_zeros);
    char rev[72];
    for (int i = 0; i < n; i++) rev[i] = digits[n - 1 - i];
    o.put(rev, (usize)n);
    if (sp.left) o.pad(' ', padn);
}

void emit_string(Out& o, const Spec& sp, const char* s) {
    if (!s) s = "(null)";
    usize len = sp.prec >= 0 ? strnlen(s, (usize)sp.prec) : strlen(s);
    int padn = sp.width > (int)len ? sp.width - (int)len : 0;
    if (!sp.left) o.pad(' ', padn);
    o.put(s, len);
    if (sp.left) o.pad(' ', padn);
}

#ifdef NSTD_FORMAT_FLOAT
// Simple, reasonably accurate double formatting for %f/%e/%g.
void emit_double(Out& o, Spec sp, double v, char conv) {
    bool upper = conv == 'F' || conv == 'E' || conv == 'G';
    char lc = (char)(conv | 0x20);
    char buf[400];
    int n = 0;
    bool neg = __builtin_signbit(v);
    if (neg) v = -v;
    if (__builtin_isnan(v) || __builtin_isinf(v)) {
        const char* t = __builtin_isnan(v) ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        if (neg) buf[n++] = '-';
        else if (sp.plus) buf[n++] = '+';
        for (const char* p = t; *p; p++) buf[n++] = *p;
        sp.zero = false;
        int padn = sp.width > n ? sp.width - n : 0;
        if (!sp.left) o.pad(' ', padn);
        o.put(buf, (usize)n);
        if (sp.left) o.pad(' ', padn);
        return;
    }
    int prec = sp.prec < 0 ? 6 : sp.prec;
    if (prec > 60) prec = 60;
    int exp10 = 0;
    if (v != 0.0) {
        double t = v;
        while (t >= 10.0) {
            t /= 10.0;
            exp10++;
        }
        while (t < 1.0) {
            t *= 10.0;
            exp10--;
        }
    }
    bool use_exp = lc == 'e';
    bool strip = false;
    if (lc == 'g') {
        int P = prec == 0 ? 1 : prec;
        if (exp10 < -4 || exp10 >= P) {
            use_exp = true;
            prec = P - 1;
        } else {
            prec = P - 1 - exp10;
        }
        strip = !sp.alt;
    }
    char digits[400];
    int nd = 0;
    int e_out = 0;
    if (use_exp) {
        double m = v;
        if (v != 0.0) {
            for (int i = 0; i < exp10; i++) m /= 10.0;
            for (int i = 0; i > exp10; i--) m *= 10.0;
        }
        // round
        double r = 0.5;
        for (int i = 0; i < prec; i++) r /= 10.0;
        m += r;
        if (m >= 10.0) {
            m /= 10.0;
            exp10++;
        }
        e_out = exp10;
        int d = (int)m;
        digits[nd++] = (char)('0' + d);
        m -= d;
        for (int i = 0; i < prec; i++) {
            m *= 10.0;
            d = (int)m;
            if (d > 9) d = 9;
            digits[nd++] = (char)('0' + d);
            m -= d;
        }
    } else {
        double r = 0.5;
        for (int i = 0; i < prec; i++) r /= 10.0;
        double w = v + r;
        // integer part
        char ip[330];
        int ni = 0;
        double ipart = w;
        // extract integer digits using repeated division (bounded exponent)
        int iexp = 0;
        double t = ipart;
        while (t >= 10.0) {
            t /= 10.0;
            iexp++;
        }
        double scale = 1.0;
        for (int i = 0; i < iexp; i++) scale *= 10.0;
        double rem = ipart;
        for (int i = 0; i <= iexp; i++) {
            int d = (int)(rem / scale);
            if (d > 9) d = 9;
            if (d < 0) d = 0;
            ip[ni++] = (char)('0' + d);
            rem -= d * scale;
            scale /= 10.0;
        }
        for (int i = 0; i < ni; i++) digits[nd++] = ip[i];
        double frac = w - (double)(u64)w;
        if (w >= 1.8e19) frac = 0;
        e_out = ni;  // position of decimal point
        for (int i = 0; i < prec; i++) {
            frac *= 10.0;
            int d = (int)frac;
            if (d > 9) d = 9;
            digits[nd++] = (char)('0' + d);
            frac -= d;
        }
    }
    // assemble
    if (neg) buf[n++] = '-';
    else if (sp.plus) buf[n++] = '+';
    else if (sp.space) buf[n++] = ' ';
    int body_start = n;
    if (use_exp) {
        buf[n++] = digits[0];
        int fd = nd - 1;
        if (strip)
            while (fd > 0 && digits[fd] == '0') fd--;
        if (fd > 0 || sp.alt) buf[n++] = '.';
        for (int i = 1; i <= fd; i++) buf[n++] = digits[i];
        buf[n++] = upper ? 'E' : 'e';
        int e = e_out;
        buf[n++] = e < 0 ? '-' : '+';
        if (e < 0) e = -e;
        if (e >= 100) buf[n++] = (char)('0' + e / 100);
        buf[n++] = (char)('0' + (e / 10) % 10);
        buf[n++] = (char)('0' + e % 10);
    } else {
        for (int i = 0; i < e_out; i++) buf[n++] = digits[i];
        int fd = nd - e_out;
        if (strip)
            while (fd > 0 && digits[e_out + fd - 1] == '0') fd--;
        if (fd > 0 || sp.alt) buf[n++] = '.';
        for (int i = 0; i < fd; i++) buf[n++] = digits[e_out + i];
    }
    int padn = sp.width > n ? sp.width - n : 0;
    if (sp.zero && !sp.left) {
        o.put(buf, (usize)body_start);
        o.pad('0', padn);
        o.put(buf + body_start, (usize)(n - body_start));
        return;
    }
    if (!sp.left) o.pad(' ', padn);
    o.put(buf, (usize)n);
    if (sp.left) o.pad(' ', padn);
}
#endif

}  // namespace

namespace nstd {

int vformat(FormatSink sink, void* ctx, const char* fmt, va_list ap) {
    Out o{sink, ctx, 0};
    while (*fmt) {
        const char* p = fmt;
        while (*p && *p != '%') p++;
        o.put(fmt, (usize)(p - fmt));
        if (!*p) break;
        fmt = p + 1;
        if (*fmt == '%') {
            o.put("%", 1);
            fmt++;
            continue;
        }
        Spec sp;
        for (;; fmt++) {
            if (*fmt == '-') sp.left = true;
            else if (*fmt == '+') sp.plus = true;
            else if (*fmt == ' ') sp.space = true;
            else if (*fmt == '#') sp.alt = true;
            else if (*fmt == '0') sp.zero = true;
            else break;
        }
        if (*fmt == '*') {
            sp.width = va_arg(ap, int);
            if (sp.width < 0) {
                sp.left = true;
                sp.width = -sp.width;
            }
            fmt++;
        } else {
            while (*fmt >= '0' && *fmt <= '9') sp.width = sp.width * 10 + (*fmt++ - '0');
        }
        if (*fmt == '.') {
            fmt++;
            sp.prec = 0;
            if (*fmt == '*') {
                sp.prec = va_arg(ap, int);
                if (sp.prec < 0) sp.prec = -1;
                fmt++;
            } else {
                while (*fmt >= '0' && *fmt <= '9') sp.prec = sp.prec * 10 + (*fmt++ - '0');
            }
        }
        int len = 0;  // 0=int, 1=long, 2=long long, -1=short, -2=char, 3=size_t/ptrdiff
        bool ldbl = false;
        for (;;) {
            if (*fmt == 'l') {
                len++;
                fmt++;
            } else if (*fmt == 'h') {
                len--;
                fmt++;
            } else if (*fmt == 'z' || *fmt == 't' || *fmt == 'j') {
                len = 3;
                fmt++;
            } else if (*fmt == 'L') {
                ldbl = true;
                fmt++;
            } else if (*fmt == 'q') {
                len = 2;
                fmt++;
            } else break;
        }
        (void)ldbl;
        char c = *fmt++;
        switch (c) {
            case 'd':
            case 'i': {
                i64 v;
                if (len >= 2 || len == 3) v = va_arg(ap, long long);
                else if (len == 1) v = va_arg(ap, long);
                else v = va_arg(ap, int);
                if (len == -1) v = (short)v;
                if (len == -2) v = (signed char)v;
                bool neg = v < 0;
                emit_number(o, sp, neg ? (u64)0 - (u64)v : (u64)v, neg, 10, false);
                break;
            }
            case 'u':
            case 'x':
            case 'X':
            case 'o':
            case 'b': {
                u64 v;
                if (len >= 2 || len == 3) v = va_arg(ap, unsigned long long);
                else if (len == 1) v = va_arg(ap, unsigned long);
                else v = va_arg(ap, unsigned int);
                if (len == -1) v = (unsigned short)v;
                if (len == -2) v = (unsigned char)v;
                unsigned base = c == 'u' ? 10 : (c == 'o' ? 8 : (c == 'b' ? 2 : 16));
                emit_number(o, sp, v, false, base, c == 'X');
                break;
            }
            case 'p': {
                void* v = va_arg(ap, void*);
                sp.alt = true;
                emit_number(o, sp, (u64)(uptr)v, false, 16, false);
                break;
            }
            case 's':
                emit_string(o, sp, va_arg(ap, const char*));
                break;
            case 'c': {
                char ch = (char)va_arg(ap, int);
                int padn = sp.width > 1 ? sp.width - 1 : 0;
                if (!sp.left) o.pad(' ', padn);
                o.put(&ch, 1);
                if (sp.left) o.pad(' ', padn);
                break;
            }
            case 'n':
                (void)va_arg(ap, int*);
                break;
#ifdef NSTD_FORMAT_FLOAT
            case 'f':
            case 'F':
            case 'e':
            case 'E':
            case 'g':
            case 'G':
            case 'a':
            case 'A': {
                double d = ldbl ? (double)va_arg(ap, long double) : va_arg(ap, double);
                emit_double(o, sp, d, (c == 'a' || c == 'A') ? 'g' : c);
                break;
            }
#endif
            default:
                o.put("%", 1);
                if (c) o.put(&c, 1);
                else fmt--;
                break;
        }
    }
    return o.count;
}

namespace {
struct BufCtx {
    char* buf;
    usize cap;
    usize pos;
};
void buf_sink(void* c, const char* s, usize n) {
    BufCtx* b = static_cast<BufCtx*>(c);
    for (usize i = 0; i < n; i++) {
        if (b->pos + 1 < b->cap) b->buf[b->pos] = s[i];
        b->pos++;
    }
}
}  // namespace

int vsnformat(char* buf, usize cap, const char* fmt, va_list ap) {
    BufCtx b{buf, cap, 0};
    int r = vformat(buf_sink, &b, fmt, ap);
    if (cap) buf[b.pos < cap ? b.pos : cap - 1] = 0;
    return r;
}

int snformat(char* buf, usize cap, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int r = vsnformat(buf, cap, fmt, ap);
    va_end(ap);
    return r;
}

}  // namespace nstd
