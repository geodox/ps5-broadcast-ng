#ifndef BROADCAST_H
#define BROADCAST_H

#include "bng_config.h"
#include <stddef.h>
#include <stdint.h>

typedef enum bng_state {
    BNG_STATE_OFFLINE = 0,
    BNG_STATE_CONNECTING,
    BNG_STATE_LIVE,
    BNG_STATE_RECONNECTING,
    BNG_STATE_ERROR,
} bng_state_t;

#define BNG_MAX_TARGETS (2 + BNG_MAX_CUSTOM_DESTS)

typedef struct bng_target_status {
    const char *id;
    char        name[48];
    bng_state_t state;
    uint64_t    bytes_sent;
    uint64_t    dropped;
    char        last_error[128];
} bng_target_status_t;

typedef struct bng_status {
    bng_state_t         state;
    uint64_t            uptime_sec;
    uint64_t            video_frames;
    uint64_t            audio_frames;
    uint64_t            bytes_sent;
    uint32_t            cur_fps;
    uint32_t            cur_kbps;
    int                 audio_active;
    int                 viewer_count;
    char                last_error[192];
    uint32_t            target_count;
    bng_target_status_t targets[BNG_MAX_TARGETS];
    bng_config_t        cfg;
} bng_status_t;

/* Initialize broadcast engine (loads saved config). */
int  broadcast_init(void);

/* Shutdown broadcast engine cleanly. */
void broadcast_shutdown(void);

/* Snapshot current status + config. */
void broadcast_get_status(bng_status_t *out);

/* Update & save config (empty stream_key preserves existing saved key). */
int  broadcast_update_config(const bng_config_t *new_cfg, int preserve_empty_key);

/* Start / stop streaming asynchronously. */
int  broadcast_start(char *err_out, size_t err_cap);
void broadcast_stop(void);

const char *bng_state_name(bng_state_t s);

#endif
