/* Renders the same random SFX through two builds of audio.c (old_ prefixed
 * symbols vs new) and reports the difference per filter setting. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
typedef struct p8p_audio p8p_audio_t;
#define DECL(prefix) \
  p8p_audio_t *prefix##p8p_audio_create(uint8_t *); \
  int prefix##p8p_audio_sfx(p8p_audio_t *, int, int, int, int); \
  void prefix##p8p_audio_render(p8p_audio_t *, int16_t *, size_t); \
  void prefix##p8p_audio_destroy(p8p_audio_t *);
DECL(old_)
DECL()
static uint32_t rng = 12345;
static uint32_t rnd(void) { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return rng; }
#define FRAMES (48000 * 2)
static int16_t a[FRAMES * 2], b[FRAMES * 2];
int main(void) {
    static const int filters[] = {0, 4, 2, 8, 16, 24, 48, 72, 144, 4 + 72, 2 + 48 + 144, 4 + 16 + 24 + 72};
    static const char *names[] = {"plain", "buzz", "noiz", "detune1", "detune2", "reverb1", "reverb2",
                                  "dampen1", "dampen2", "buzz+damp1", "noiz+rev2+damp2", "all"};
    double worst = 1e9;
    for (int f = 0; f < 12; ++f) {
        double sig = 0, err = 0; int maxd = 0;
        for (int trial = 0; trial < 8; ++trial) {
            static uint8_t ram[65536];
            memset(ram, 0, sizeof ram);
            for (int sfx = 0; sfx < 64; ++sfx) {
                uint8_t *d = ram + 0x3200 + sfx * 68;
                for (int n = 0; n < 32; ++n) {
                    uint8_t low = rnd() & 0xff, high = rnd() & 0x7f;  /* no custom */
                    if (sfx >= 8 && (rnd() & 7) == 0) high |= 0x80;  /* some instruments */
                    if ((rnd() & 3) == 0) high = (high & ~0x0e) | 0x0e; /* loud */
                    d[n * 2] = low; d[n * 2 + 1] = high;
                }
                d[64] = (uint8_t)filters[f];
                d[65] = 1 + rnd() % 16;
                d[66] = 0; d[67] = 0;
            }
            p8p_audio_t *x = old_p8p_audio_create(ram), *y = p8p_audio_create(ram);
            for (int ch = 0; ch < 4; ++ch) {
                int s = 8 + rnd() % 56;
                old_p8p_audio_sfx(x, s, ch, 0, 32);
                p8p_audio_sfx(y, s, ch, 0, 32);
            }
            old_p8p_audio_render(x, a, FRAMES);
            p8p_audio_render(y, b, FRAMES);
            for (int i = 0; i < FRAMES * 2; i += 2) {
                double d = a[i] - b[i];
                sig += (double)a[i] * a[i]; err += d * d;
                if (abs(a[i] - b[i]) > maxd) maxd = abs(a[i] - b[i]);
            }
            old_p8p_audio_destroy(x); p8p_audio_destroy(y);
        }
        double snr = err ? 10 * log10(sig / err) : 999;
        if (snr < worst) worst = snr;
        printf("%-16s SNR %6.1f dB, max sample diff %d\n", names[f], snr, maxd);
    }
    printf("worst SNR %.1f dB\n", worst);
}
