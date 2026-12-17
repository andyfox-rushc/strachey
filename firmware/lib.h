// A small freestanding runtime for the monitor: console, formatting, strings, an arena.
#pragma once
#include <stdarg.h>
#include <stddef.h>
#include "hw.h"

// ---- console
void putch(int c);
void puts_(const char *s);
int  getch_nb(void);            // -1 if no byte is waiting
int  getch(void);               // waits
int  getch_raw_nb(void);        // the device only, bypassing the type-ahead
void unget_ch(int c);           // keep a byte for the next getch (type-ahead)
void flush_out(void);           // wait until everything has been sent
void capture_begin(char *buf, u32 cap);   // send output to buf instead of the console...
int  capture_end(void);                   // ...until this: the length, -1 if it did not fit

// ---- formatted output: %d %u %x (int), %D %U %X (64-bit), %s %c %%, with width, '-' and '0'
void printf_(const char *fmt, ...);
void vprintf_(const char *fmt, va_list ap);

// ---- strings and memory
size_t strlen(const char *s);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strcpy(char *d, const char *s);
void  *memcpy(void *d, const void *s, size_t n);
void  *memmove(void *d, const void *s, size_t n);
void  *memset(void *d, int c, size_t n);
int    memcmp(const void *a, const void *b, size_t n);
int    parse_i64(const char *s, i64 *out);     // decimal or 0x hex, optional '-'; 1 on success

// ---- arena: images are decoded into it and freed all at once on the next load
void  arena_reset(void);
void *arena_alloc(size_t n);    // NULL when full
size_t arena_used(void);
u32   arena_epoch(void);        // changes on every reset
void  arena_release(size_t mark);   // free everything allocated since arena_used() returned mark
size_t arena_size(void);

// ---- checks and encodings
u32 crc32(const u8 *p, size_t n);
int b64_value(int c);           // -1 if not a base64 character
