#include "mic_cap.h"
#include "stream_log.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* Dynamic PS5 module loaders */
int sceKernelLoadStartModule(const char *name, size_t args, const void *argp,
                             uint32_t flags, const void *opt, int *res);
int sceKernelDlsym(int handle, const char *sym, void **addr);

typedef int (*fn_us_init)(const void *);
typedef int (*fn_us_get_initial)(int32_t *);
typedef int (*fn_ai_init)(void);
typedef int (*fn_ai_open)(int32_t user_id, uint32_t type, uint32_t index,
                          uint32_t len, uint32_t freq, uint32_t param);
typedef int (*fn_ai_input)(int32_t handle, void *dest);
typedef int (*fn_ai_close)(int32_t handle);

static struct {
    int            loaded;
    fn_us_init     us_init;
    fn_us_get_initial us_get_initial;
    fn_ai_init     ai_init;
    fn_ai_open     ai_open;
    fn_ai_input    ai_input;
    fn_ai_close    ai_close;
} g_ai;

#define MIC_RING_SIZE 16384u /* power of 2 (~341 ms @ 48 kHz) */
#define MIC_RING_MASK (MIC_RING_SIZE - 1u)
#define MIC_GRAIN     256u   /* 5.33 ms @ 48 kHz */

static float         g_ring[MIC_RING_SIZE];
static atomic_uint   g_rpos = 0;
static atomic_uint   g_wpos = 0;
static atomic_int    g_stop = 0;
static pthread_t     g_thr;
static int           g_running = 0;
static int32_t       g_port = -1;

static int mic_resolve(void) {
    if (g_ai.loaded) return 0;

    int mod_ai = sceKernelLoadStartModule("libSceAudioIn.sprx", 0, NULL, 0, NULL, NULL);
    if (mod_ai < 0)
        mod_ai = sceKernelLoadStartModule("/system/common/lib/libSceAudioIn.sprx", 0, NULL, 0, NULL, NULL);
    if (mod_ai < 0) {
        slog("[mic] failed loading libSceAudioIn.sprx (%#x)\n", mod_ai);
        return -1;
    }

    sceKernelDlsym(mod_ai, "sceAudioInInit",  (void **)&g_ai.ai_init);
    sceKernelDlsym(mod_ai, "sceAudioInOpen",  (void **)&g_ai.ai_open);
    sceKernelDlsym(mod_ai, "sceAudioInInput", (void **)&g_ai.ai_input);
    sceKernelDlsym(mod_ai, "sceAudioInClose", (void **)&g_ai.ai_close);
    if (!g_ai.ai_init || !g_ai.ai_open || !g_ai.ai_input || !g_ai.ai_close) {
        slog("[mic] failed resolving libSceAudioIn symbols\n");
        return -1;
    }

    int mod_us = sceKernelLoadStartModule("libSceUserService.sprx", 0, NULL, 0, NULL, NULL);
    if (mod_us < 0)
        mod_us = sceKernelLoadStartModule("/system/common/lib/libSceUserService.sprx", 0, NULL, 0, NULL, NULL);
    if (mod_us >= 0) {
        sceKernelDlsym(mod_us, "sceUserServiceInitialize",     (void **)&g_ai.us_init);
        sceKernelDlsym(mod_us, "sceUserServiceGetInitialUser", (void **)&g_ai.us_get_initial);
    }

    g_ai.ai_init();
    g_ai.loaded = 1;
    return 0;
}

static void *mic_thread(void *arg) {
    (void)arg;
    int16_t pcm[MIC_GRAIN];
    while (!atomic_load(&g_stop)) {
        int rc = g_ai.ai_input(g_port, pcm);
        if (rc < 0) {
            usleep(10000);
            continue;
        }
        unsigned w = atomic_load_explicit(&g_wpos, memory_order_relaxed);
        unsigned r = atomic_load_explicit(&g_rpos, memory_order_acquire);
        for (unsigned i = 0; i < MIC_GRAIN; i++) {
            if ((w - r) >= MIC_RING_SIZE - 1u) {
                /* Drop oldest sample if consumer is paused */
                r++;
                atomic_store_explicit(&g_rpos, r, memory_order_release);
            }
            g_ring[w & MIC_RING_MASK] = (float)pcm[i] * (1.0f / 32768.0f);
            w++;
        }
        atomic_store_explicit(&g_wpos, w, memory_order_release);
    }
    return NULL;
}

int mic_cap_start(void) {
    mic_cap_stop();
    if (mic_resolve() != 0) return -1;

    int32_t uid = 0x000000ff; /* SCE_USER_SERVICE_USER_ID_SYSTEM */
    if (g_ai.us_init) g_ai.us_init(NULL);
    if (g_ai.us_get_initial) {
        int32_t u = 0;
        if (g_ai.us_get_initial(&u) == 0 && u > 0) uid = u;
    }

    /* Try primary user voice mic (type=0, 48kHz S16 mono), then general (type=1), then system uid */
    int32_t h = g_ai.ai_open(uid, 0, 0, MIC_GRAIN, 48000, 0);
    if (h < 0) h = g_ai.ai_open(uid, 1, 0, MIC_GRAIN, 48000, 0);
    if (h < 0 && uid != 0x000000ff) h = g_ai.ai_open(0x000000ff, 0, 0, MIC_GRAIN, 48000, 0);
    if (h < 0) {
        slog("[mic] sceAudioInOpen failed (uid=%#x rc=%#x) — streaming game audio only\n",
             (unsigned)uid, (unsigned)h);
        return -1;
    }

    g_port = h;
    atomic_store(&g_rpos, 0);
    atomic_store(&g_wpos, 0);
    atomic_store(&g_stop, 0);
    if (pthread_create(&g_thr, NULL, mic_thread, NULL) != 0) {
        g_ai.ai_close(g_port);
        g_port = -1;
        return -1;
    }
    g_running = 1;
    slog("[mic] AudioIn opened (uid=%#x port=%d, 48kHz S16 mono)\n", (unsigned)uid, (int)g_port);
    return 0;
}

void mic_cap_stop(void) {
    atomic_store(&g_stop, 1);
    if (g_running) {
        pthread_join(g_thr, NULL);
        g_running = 0;
    }
    if (g_port >= 0 && g_ai.ai_close) {
        g_ai.ai_close(g_port);
        g_port = -1;
    }
}

void mic_cap_mix_stereo_f32(float *stereo_lr, size_t nframes, float gain) {
    if (!g_running || !stereo_lr || nframes == 0) return;
    unsigned r = atomic_load_explicit(&g_rpos, memory_order_relaxed);
    unsigned w = atomic_load_explicit(&g_wpos, memory_order_acquire);
    unsigned avail = w - r;
    if (avail == 0) return;

    /* Keep latency low (~60 ms max) if producer got ahead while game audio paused */
    if (avail > 3072u) {
        r = w - (unsigned)(nframes < 2048u ? nframes : 2048u);
        avail = w - r;
    }

    size_t mix_n = (avail < nframes) ? (size_t)avail : nframes;
    for (size_t i = 0; i < mix_n; i++) {
        float m = g_ring[(r + (unsigned)i) & MIC_RING_MASK] * gain;
        float l = stereo_lr[i * 2]     + m;
        float rr = stereo_lr[i * 2 + 1] + m;
        if (l > 1.0f) l = 1.0f; else if (l < -1.0f) l = -1.0f;
        if (rr > 1.0f) rr = 1.0f; else if (rr < -1.0f) rr = -1.0f;
        stereo_lr[i * 2]     = l;
        stereo_lr[i * 2 + 1] = rr;
    }
    atomic_store_explicit(&g_rpos, r + (unsigned)mix_n, memory_order_release);
}
