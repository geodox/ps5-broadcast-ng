/* Position-independent Hermes JSI evaluateJavaScript hook cave for SceShellUI.
 *
 * Chains cleanly onto whatever was previously in libhermes-0.11.sprx's JSI vtable
 * slot 2 (compatible with ps5-wh-widgets and ps5-discord-ng in any load order).
 *
 * Firmware- and CDN-revision-independent: whenever a large HBC v89 bundle
 * (>= 2 MB) is evaluated for the first time, signals ps5-broadcast-ng via g_ctx.
 * ps5-broadcast-ng checks whether it is Control Center (Broadcast-FC) and caches
 * its 20-byte sourceHash (or negative-caches non-CC bundles). For Control Center,
 * this cave evaluates PRELUDE_CC right before calling the original bundle — zero
 * HBC binary rewriting needed.
 */
#include <stddef.h>
#include <stdint.h>

typedef void *(*fn_eval_js_t)(void *sret, void *rt, const void *buf_holder, const void *url);
typedef size_t (*fn_buf_size_t)(const void *buf);
typedef const uint8_t *(*fn_buf_data_t)(const void *buf);

struct jsi_buf_obj {
    const void *vtable;
    uint64_t size;
    uint64_t data;
};

struct shared_ctrl {
    uint64_t vtable;
    uint64_t strong;
    uint64_t weak;
};

struct shared_holder {
    uint64_t ptr;
    uint64_t ctrl;
};

#define SKIP_MAX 16

/* Exact offsets must match src/hermes_ui.c */
struct hermes_ctx {
    uint64_t magic;              /* 0x000: "BNGHRMS2" */
    uint64_t orig_eval;          /* 0x008: previous vtable slot 2 target */
    uint64_t cnt_entered;        /* 0x010 */
    uint64_t cnt_injected_cc;    /* 0x018 */
    uint64_t cnt_requests;       /* 0x020 */
    uint64_t pad_align;          /* 0x028 */

    /* Synthetic jsi::Buffer + vtable + shared_ptr holder for PRELUDE_CC */
    uint64_t buf_vt[4];          /* 0x030: [dtor, dtor, buf_size_fn, buf_data_fn] */
    struct shared_ctrl ctrl;     /* 0x050 */
    struct jsi_buf_obj pre_buf;  /* 0x068: {vtable, size, data} -> size at 0x070 */
    struct shared_holder pre_sh; /* 0x080 */
    uint8_t url_str[24];         /* 0x090: libc++ SSO string "bng" */

    /* Handshake + positive/negative sourceHash cache */
    uint64_t req_status;         /* 0x0a8: 0=idle, 1=pending, 2=inject_cc, 3=skip, 4=inject_ov */
    uint64_t req_src_ptr;        /* 0x0b0 */
    uint64_t req_src_sz;         /* 0x0b8 */
    uint64_t cc_matched;         /* 0x0c0: 1 if cc_hash is populated */
    uint8_t  cc_hash[24];        /* 0x0c8: 20-byte sourceHash (+4 pad) */
    uint32_t skip_count;         /* 0x0e0 */
    uint32_t pad0;               /* 0x0e4 */
    uint8_t  skip_hashes[SKIP_MAX][20]; /* 0x0e8: 320 B -> ends at 0x228 */

    /* NPXS40297 (rnps-social-interaction-overlay) prelude slot */
    uint64_t cnt_injected_ov;    /* 0x228 */
    uint64_t ov_matched;         /* 0x230: 1 if ov_hash is populated */
    uint8_t  ov_hash[24];        /* 0x238: 20-byte sourceHash (+4 pad) */
    struct jsi_buf_obj ov_buf;   /* 0x250: {vtable, size, data} -> size at 0x258 */
    struct shared_holder ov_sh;  /* 0x268 -> ends at 0x278 */
};

/* static: forces RIP-relative addressing (no GOT relocations in flat cave). */
__attribute__((section(".ctx"), used))
static volatile struct hermes_ctx g_ctx;

__attribute__((visibility("default")))
void bng_buf_dtor(void *self) { (void)self; }

__attribute__((visibility("default")))
size_t bng_buf_size(const void *self) {
    return (size_t)((const struct jsi_buf_obj *)self)->size;
}

__attribute__((visibility("default")))
const uint8_t *bng_buf_data(const void *self) {
    return (const uint8_t *)(uintptr_t)((const struct jsi_buf_obj *)self)->data;
}

static inline uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}

static inline uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline int hash_eq(const uint8_t *a, const volatile uint8_t *b) {
    for (int i = 0; i < 20; i++) {
        if (a[i] != b[i]) return 0;
    }
    return 1;
}

__attribute__((visibility("default")))
void *hook_eval_js(void *sret, void *rt, const void *buf_holder, const void *url) {
    g_ctx.cnt_entered++;
    fn_eval_js_t orig = (fn_eval_js_t)g_ctx.orig_eval;

    if (buf_holder) {
        const void *buf = *(const void *const *)buf_holder;
        if (buf) {
            const void *const *vt = *(const void *const *const *)buf;
            size_t sz = ((fn_buf_size_t)vt[2])(buf);
            if (sz >= 0x100000) {
                const uint8_t *data = ((fn_buf_data_t)vt[3])(buf);
                if (data && rd64(data) == 0x1F1903C103BC1FC6ULL && rd32(data + 8) == 89u) {
                    const uint8_t *shash = data + 12;

                    /* 1. Positive cache hit: Control Center HBC */
                    if (g_ctx.cc_matched == 1 && hash_eq(shash, g_ctx.cc_hash)) {
                        uint8_t tmp_sret[32];
                        orig(tmp_sret, rt, (const void *)&g_ctx.pre_sh, (const void *)g_ctx.url_str);
                        g_ctx.cnt_injected_cc++;
                        return orig(sret, rt, buf_holder, url);
                    }

                    /* 1b. Positive cache hit: NPXS40297 overlay HBC */
                    if (g_ctx.ov_matched == 1 && hash_eq(shash, g_ctx.ov_hash)) {
                        uint8_t tmp_sret[32];
                        orig(tmp_sret, rt, (const void *)&g_ctx.ov_sh, (const void *)g_ctx.url_str);
                        g_ctx.cnt_injected_ov++;
                        return orig(sret, rt, buf_holder, url);
                    }

                    /* 2. Negative cache hit: known non-CC bundle */
                    uint32_t nskip = g_ctx.skip_count;
                    if (nskip > SKIP_MAX) nskip = SKIP_MAX;
                    for (uint32_t i = 0; i < nskip; i++) {
                        if (hash_eq(shash, g_ctx.skip_hashes[i])) {
                            return orig(sret, rt, buf_holder, url);
                        }
                    }

                    /* 3. Cache miss: ask ps5-broadcast-ng watcher to classify */
                    if (g_ctx.req_status == 0) {
                        g_ctx.req_src_ptr = (uint64_t)(uintptr_t)data;
                        g_ctx.req_src_sz  = (uint64_t)sz;
                        __sync_synchronize();
                        g_ctx.req_status  = 1;
                        g_ctx.cnt_requests++;

                        /* Wait up to ~2s for watcher (typically <20 ms) */
                        uint64_t st = 1;
                        for (uint32_t spin = 0; spin < 250000000u; spin++) {
                            __builtin_ia32_pause();
                            st = g_ctx.req_status;
                            if (st != 1) break;
                        }
                        g_ctx.req_status = 0;

                        if (st == 2) {
                            uint8_t tmp_sret[32];
                            orig(tmp_sret, rt, (const void *)&g_ctx.pre_sh, (const void *)g_ctx.url_str);
                            g_ctx.cnt_injected_cc++;
                            return orig(sret, rt, buf_holder, url);
                        }
                        if (st == 4) {
                            uint8_t tmp_sret[32];
                            orig(tmp_sret, rt, (const void *)&g_ctx.ov_sh, (const void *)g_ctx.url_str);
                            g_ctx.cnt_injected_ov++;
                            return orig(sret, rt, buf_holder, url);
                        }
                    }
                }
            }
        }
    }

    return orig(sret, rt, buf_holder, url);
}
