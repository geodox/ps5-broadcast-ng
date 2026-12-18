# ps5-broadcast-ng

Re-enable the PS5's native Broadcast feature without PSN (Twitch, YouTube, and custom RTMP/RTMPS endpoints), powered by hardware H.264 video capture (`libSceAvcap2`).

## Starter Modules (`src/`)

Seeded from [`ps5-discord-ng`](https://github.com/geodox/ps5-discord-ng):

- `stream_avcap.c` / `stream_avcap.h` — Hardware H.264 Annex-B video capture (720p–4K60, SPS+PPS injection, IDR keyframe requests, privacy-guard handling) via `libSceAvcap2` + `libSceResourceArbitrator(165)`, plus share-ring audio capture (`SceAvCapture` / float32 PCM).
- `libressl_dyn.c` / `libressl_dyn.h` — Dynamic loader for PS5's built-in `/system/common/lib/libSceLibreSsl3.sprx` (TLS client + crypto with zero static bloat).
- `shellui_coord.h` — Cooperative `SceShellUI` restart & `PT_ATTACH` serialization ([`ps5-shellui-coord`](https://github.com/geodox/ps5-shellui-coord)).
- `kmem_lock.c` / `kmem_lock.h` — Mutex wrapper for `ps5-payload-sdk` kernel read/write helpers.
- `stream_log.c` / `stream_log.h` — Ring-buffered file + syslog logging and PS5 toast notifications (`dng_notify`).
- `build_payload.sh` — WSL `ps5-payload-sdk` (`prospero-clang`) build script template.

## Next Steps

1. Investigate PS5's native Broadcast UI & daemon pipeline (Create menu / Control Center Broadcast card, `SceShellUI` RNPS/Hermes bundles, and any native broadcast daemon/service).
2. Adapt audio capture for RTMP/FLV (AAC-LC via `libSceAvcap2` AAC / `libSceAjm` / static `fdk-aac`).
3. Implement RTMP / RTMPS (TLS over `libSceLibreSsl3.sprx`) publisher for Twitch, YouTube, and custom RTMP servers, plus a local web control panel & native PS5 UI integration.
