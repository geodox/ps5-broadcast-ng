/* PS5 Microphone capture (libSceAudioIn.sprx) + stereo float32 mixer.
 * Captures DualSense / USB headset microphone at 48 kHz S16 mono into a
 * lock-free ring buffer and mixes into stereo 48 kHz float32 game PCM.
 */
#ifndef MIC_CAP_H
#define MIC_CAP_H

#include <stddef.h>

/* Start microphone capture thread. Returns 0 on success, -1 if unavailable. */
int  mic_cap_start(void);

/* Stop microphone capture thread and close AudioIn port. */
void mic_cap_stop(void);

/* Mix `nframes` of captured mono mic audio into interleaved stereo float32 PCM
 * (`stereo_lr` has `nframes * 2` floats) with `gain` (e.g. 1.0f).
 * Non-blocking: if no mic samples are ready, leaves `stereo_lr` unchanged.
 */
void mic_cap_mix_stereo_f32(float *stereo_lr, size_t nframes, float gain);

#endif
