#include "lib.h"

// ------------------------------------------------------------------ console

static char *cap_buf;
static u32 cap_len, cap_max;
static int cap_over;
void capture_begin(char *buf, u32 cap) { cap_buf = buf; cap_len = 0; cap_max = cap; cap_over = 0; }
int capture_end(void) {
    if (cap_buf && cap_len < cap_max) cap_buf[cap_len] = 0;
    cap_buf = NULL;
    return cap_over ? -1 : (int)cap_len;
}
void putch(int c) {
    if (cap_buf) {
        if (cap_len + 1 < cap_max) cap_buf[cap_len++] = (char)c; else cap_over = 1;
        return;
    }
    if (c == '\n') CON_DATA = '\r';
    CON_DATA = (u32)(u8)c;
}
void puts_(const char *s) { while (*s) putch(*s++); }
static u8 ahead[64];
static u32 ahead_r, ahead_w;
void unget_ch(int c) { if (ahead_w - ahead_r < sizeof ahead) ahead[ahead_w++ % sizeof ahead] = (u8)c; }
int getch_raw_nb(void) {
    u32 v = CON_DATA;
    return v == 0xFFFFFFFFu ? -1 : (int)v;
}
int getch_nb(void) {
    if (ahead_r != ahead_w) return ahead[ahead_r++ % sizeof ahead];
    return getch_raw_nb();
}
int getch(void) {
    int c;
    while ((c = getch_nb()) < 0) {}
    return c;
}
void flush_out(void) { while (!(CON_STATUS & 2)) {} }

// ------------------------------------------------------------------ formatting

static void out_num(u64 v, int base, int neg, int width, int left, char pad) {
    char buf[24];
    int n = 0;
    do { int d = (int)(v % (u64)base); buf[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= (u64)base; } while (v);
    int len = n + neg;
    if (!left && pad == '0' && neg) putch('-');
    if (!left) for (int i = len; i < width; ++i) putch(pad);
    if (neg && !(!left && pad == '0')) putch('-');
    while (n) putch(buf[--n]);
    if (left) for (int i = len; i < width; ++i) putch(' ');
}

void vprintf_(const char *f, va_list ap) {
    for (; *f; ++f) {
        if (*f != '%') { putch(*f); continue; }
        ++f;
        int left = 0, width = 0;
        char pad = ' ';
        if (*f == '-') { left = 1; ++f; }
        if (*f == '0') { pad = '0'; ++f; }
        while (*f >= '0' && *f <= '9') width = width * 10 + (*f++ - '0');
        switch (*f) {
        case 'd': { int v = va_arg(ap, int); out_num(v < 0 ? (u64)(-(i64)v) : (u64)v, 10, v < 0, width, left, pad); break; }
        case 'u': out_num(va_arg(ap, unsigned), 10, 0, width, left, pad); break;
        case 'x': out_num(va_arg(ap, unsigned), 16, 0, width, left, pad); break;
        case 'D': { i64 v = va_arg(ap, i64); out_num(v < 0 ? (u64)0 - (u64)v : (u64)v, 10, v < 0, width, left, pad); break; }
        case 'U': out_num(va_arg(ap, u64), 10, 0, width, left, pad); break;
        case 'X': out_num(va_arg(ap, u64), 16, 0, width, left, pad); break;
        case 'c': putch(va_arg(ap, int)); break;
        case 's': {
            const char *s = va_arg(ap, const char *);
            int n = (int)strlen(s);
            if (!left) for (int i = n; i < width; ++i) putch(' ');
            puts_(s);
            if (left) for (int i = n; i < width; ++i) putch(' ');
            break;
        }
        case '%': putch('%'); break;
        default: putch('%'); putch(*f); break;
        }
    }
}

void printf_(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf_(fmt, ap);
    va_end(ap);
}

// ------------------------------------------------------------------ strings and memory

size_t strlen(const char *s) { size_t n = 0; while (s[n]) ++n; return n; }
int strcmp(const char *a, const char *b) {
    while (*a && *a == *b) { ++a; ++b; }
    return (u8)*a - (u8)*b;
}
int strncmp(const char *a, const char *b, size_t n) {
    for (; n; --n, ++a, ++b) {
        if (*a != *b) return (u8)*a - (u8)*b;
        if (!*a) return 0;
    }
    return 0;
}
char *strcpy(char *d, const char *s) { char *r = d; while ((*d++ = *s++)) {} return r; }
void *memcpy(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    while (n--) *dp++ = *sp++;
    return d;
}
void *memmove(void *d, const void *s, size_t n) {
    u8 *dp = d; const u8 *sp = s;
    if (dp < sp) while (n--) *dp++ = *sp++;
    else { dp += n; sp += n; while (n--) *--dp = *--sp; }
    return d;
}
void *memset(void *d, int c, size_t n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
int memcmp(const void *a, const void *b, size_t n) {
    const u8 *x = a, *y = b;
    for (; n; --n, ++x, ++y) if (*x != *y) return *x - *y;
    return 0;
}

int parse_i64(const char *s, i64 *out) {
    int neg = 0;
    if (*s == '-') { neg = 1; ++s; }
    if (!*s) return 0;
    u64 v = 0;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        if (!*s) return 0;
        for (; *s; ++s) {
            int d = (*s >= '0' && *s <= '9') ? *s - '0' : (*s >= 'a' && *s <= 'f') ? *s - 'a' + 10
                  : (*s >= 'A' && *s <= 'F') ? *s - 'A' + 10 : -1;
            if (d < 0 || v >> 60) return 0;
            v = v * 16 + (u64)d;
        }
    } else {
        for (; *s; ++s) {
            if (*s < '0' || *s > '9' || v > 0x0CCCCCCCCCCCCCCCull) return 0;
            v = v * 10 + (u64)(*s - '0');
        }
    }
    *out = neg ? -(i64)v : (i64)v;
    return 1;
}

// ------------------------------------------------------------------ arena

#define ARENA_BYTES (96 * 1024)
static u8 arena[ARENA_BYTES] __attribute__((aligned(8)));
static size_t arena_top;
static u32 arena_epoch_;
void arena_reset(void) { arena_top = 0; ++arena_epoch_; }
u32 arena_epoch(void) { return arena_epoch_; }
void arena_release(size_t mark) { if (mark <= arena_top) arena_top = mark; }
void *arena_alloc(size_t n) {
    n = (n + 7u) & ~(size_t)7u;
    if (n > ARENA_BYTES - arena_top) return NULL;
    void *p = arena + arena_top;
    arena_top += n;
    memset(p, 0, n);
    return p;
}
size_t arena_used(void) { return arena_top; }
size_t arena_size(void) { return ARENA_BYTES; }

// ------------------------------------------------------------------ CRC-32 and base64

u32 crc32(const u8 *p, size_t n) {
    u32 c = 0xFFFFFFFFu;
    while (n--) {
        c ^= *p++;
        for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return c ^ 0xFFFFFFFFu;
}

int b64_value(int c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}
