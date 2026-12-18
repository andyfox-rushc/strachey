// The program picorv32 runs in tests/m7/pico_soc.v: mixes the input word into a hash with
// shifts, compares, byte and halfword stores, a table in RAM and calls; writes the result out.
#define IN  (*(volatile unsigned *)0x10000000)
#define OUT (*(volatile unsigned *)0x10000004)

static unsigned char tab[64];
static unsigned short half[16];

__attribute__((noinline)) static unsigned mix(unsigned h, unsigned x) {
    h ^= x;
    h = (h << 5) | (h >> 27);
    h += 0x9e3779b9u;
    if ((int)h < 0) h ^= x >> 3; else h -= x << 1;
    return h;
}

__attribute__((noinline)) static unsigned mul(unsigned a, unsigned b) {   // no M extension
    unsigned r = 0;
    while (b) { if (b & 1) r += a; a <<= 1; b >>= 1; }
    return r;
}

void main(void) {
    unsigned h = 1;
    for (unsigned n = 0;; ++n) {
        unsigned x = IN;
        h = mix(h, x);
        tab[n & 63] = (unsigned char)(h >> (x & 7));
        half[n & 15] = (unsigned short)(h ^ tab[(x >> 8) & 63]);
        h += half[(x >> 4) & 15] + mul(x & 0xff, (h >> 8) & 0xff);
        if ((signed char)tab[x & 63] < (signed char)(x >> 16)) h = ~h;
        OUT = h;
    }
}
