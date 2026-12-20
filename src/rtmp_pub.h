/* Enhanced RTMP / RTMPS (TLS via libSceLibreSsl3) publisher.
 * Video: H.264/AVC (Annex-B -> AVCC).
 * Audio: Opus via Enhanced RTMP v2 (SoundFormat=9 ExHeader, FourCC="Opus", OpusHead).
 */
#ifndef RTMP_PUB_H
#define RTMP_PUB_H

#include <stddef.h>
#include <stdint.h>

typedef struct rtmp_pub rtmp_pub_t;

#define RTMP_AUDIO_AAC  0u /* Standard RTMP/FLV AAC-LC (Twitch/YouTube compatible) */
#define RTMP_AUDIO_OPUS 1u /* Enhanced RTMP v2 Opus (FourCC="Opus") */

typedef struct rtmp_pub_cfg {
    const char *url;        /* e.g. "rtmps://live.twitch.tv/app" or "rtmp://a.rtmp.youtube.com/live2" */
    const char *stream_key; /* stream key / publish name */
    uint32_t width;
    uint32_t height;
    uint32_t fps;
    uint32_t video_kbps;
    uint32_t audio_kbps;
    uint32_t audio_codec;   /* RTMP_AUDIO_AAC or RTMP_AUDIO_OPUS */
} rtmp_pub_cfg_t;

/* Connect, perform RTMP handshake + Enhanced RTMP connect + publish + metadata.
 * Returns NULL on failure (error message written to err_out if non-NULL).
 */
rtmp_pub_t *rtmp_pub_open(const rtmp_pub_cfg_t *cfg, char *err_out, size_t err_cap);

/* Close connection cleanly (sends FCUnpublish / deleteStream if alive) and free. */
void rtmp_pub_close(rtmp_pub_t *pub);

/* Publish one Annex-B H.264 access unit at timestamp `ts_ms`.
 * Automatically extracts SPS/PPS and emits AVCDecoderConfigurationRecord before keyframes.
 * Returns 0 on success, <0 on fatal socket/TLS error.
 */
int rtmp_pub_send_video_annexb(rtmp_pub_t *pub,
                               const uint8_t *annexb, size_t len,
                               int is_keyframe, uint32_t ts_ms);

/* Publish one raw 48 kHz stereo AAC-LC frame at timestamp `ts_ms`.
 * Automatically emits FLV AAC Sequence Header (AudioSpecificConfig) before first frame.
 * Returns 0 on success, <0 on fatal socket/TLS error.
 */
int rtmp_pub_send_audio_aac(rtmp_pub_t *pub,
                            const uint8_t *aac, size_t len,
                            uint32_t ts_ms);

/* Publish one raw 48 kHz stereo Opus frame at timestamp `ts_ms`.
 * Automatically emits Enhanced RTMP v2 Opus SequenceStart (OpusHead) before first frame.
 * Returns 0 on success, <0 on fatal socket/TLS error.
 */
int rtmp_pub_send_audio_opus(rtmp_pub_t *pub,
                             const uint8_t *opus, size_t len,
                             uint32_t ts_ms);

/* Non-blocking drain of incoming control messages (PingRequest, WindowAckSize, etc.).
 * Returns 0 if healthy, <0 if peer closed or fatal error.
 */
int rtmp_pub_poll_rx(rtmp_pub_t *pub);

/* Total bytes written to the socket/TLS layer since open. */
uint64_t rtmp_pub_bytes_sent(const rtmp_pub_t *pub);

#endif
