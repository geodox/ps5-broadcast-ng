/* Live chat reader for Twitch IRC (TLS 6697) and YouTube Live Chat API.
 * Maintains a thread-safe ring buffer for GET /api/chat and optionally
 * displays rate-limited on-screen PS5 comment notifications.
 */
#ifndef CHAT_CLIENT_H
#define CHAT_CLIENT_H

#include <stddef.h>
#include <stdint.h>

#define BNG_CHAT_MAX_MSGS 64

typedef struct bng_chat_msg {
    uint64_t id;
    char     platform[16]; /* "twitch", "youtube", or "facebook" */
    char     author[64];
    char     text[256];
    uint64_t ts_ms;
} bng_chat_msg_t;

/* Start chat reader threads for active platforms (twitch / youtube / facebook).
 * Safe to call when already stopped; call chat_client_stop() when broadcast ends.
 */
void chat_client_start(int twitch_enabled, int youtube_enabled, int facebook_enabled);

/* Stop all chat reader threads cleanly. */
void chat_client_stop(void);

/* Copy up to `max_out` recent messages (oldest -> newest) into `out`.
 * Returns number of messages copied.
 */
size_t chat_client_get_messages(bng_chat_msg_t *out, size_t max_out);

/* Clear stored chat messages. */
void chat_client_clear(void);

#endif
