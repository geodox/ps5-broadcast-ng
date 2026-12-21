<div align="center">

![ps5-broadcast-ng — No-PSN Twitch, YouTube & Multistream up to 4K60 on PS5](assets/readme-banner.png)

# ps5-broadcast-ng

**Native PS5 Broadcast to Twitch, YouTube, Facebook Live, TikTok Live, Kick, multiple Custom RTMP/RTMPS servers, and simultaneous Multistream — up to 4K60, with zero PSN.**

No PSN account, no PC, no capture card, and no developer apps to create.
Everything runs in memory from a single ELF payload — a reboot returns your console to stock.

[![PS5](https://img.shields.io/badge/Platform-PlayStation%205-174B91?style=for-the-badge)](#before-installing)
[![Firmware](https://img.shields.io/badge/Firmware-11.00%20%E2%80%93%2013.60-168E78?style=for-the-badge)](#before-installing)
[![Streaming](https://img.shields.io/badge/Protocol-RTMP%20%2F%20RTMPS%20%2F%20E--RTMP-9146FF?style=for-the-badge)](#features)
[![Multistream](https://img.shields.io/badge/Multistream-Twitch%20%2B%20YT%20%2B%20FB%20%2B%20TikTok%20%2B%20Kick-FF3B30?style=for-the-badge)](#simultaneous-multistream)
[![MIT License](https://img.shields.io/badge/License-MIT-556477?style=for-the-badge)](LICENSE)
[![Discord](https://img.shields.io/badge/Discord-Join%20Server-5865F2?style=for-the-badge&logo=discord&logoColor=white)](https://discord.gg/VEAsPEMkYg)
[![Ko-fi](https://img.shields.io/badge/Support-Ko--fi-FF5E5B?style=for-the-badge&logo=ko-fi&logoColor=white)](https://ko-fi.com/geodox)

[**Before Installing**](#before-installing) · [**Installation**](#installation) · [**Features**](#features) · [**Live Chat Overlay**](#live-chat-overlay) · [**FAQ**](#faq)

</div>

---

## Before Installing

- **Requirements:** A homebrew-enabled PS5 with a payload loader (`elfldr` on port `9021`, autoloader, etc.).
- **Supported Firmware:** **11.00**, **11.20**, **11.60**, **12.60**, **13.20**, **13.40**, **13.60** (firmware-independent Hermes vtable discovery + automatic `libSceAvcap2` layout detection).
- **Compatibility:** Works alongside [ps5-wh-widgets](https://github.com/geodox/ps5-wh-widgets) and [ps5-discord-ng](https://github.com/geodox/ps5-discord-ng) in any load order (chains cleanly in `libhermes-0.11.sprx` and coalesces `SceShellUI` reloads via `ps5-shellui-coord`).

---

## Installation

### Payload Manager (recommended)

[PS5 Payload Manager](https://github.com/itsPLK/ps5-payload-manager) installs `ps5-broadcast-ng` from our catalog and lets you update in one click.

1. Open Payload Manager and go to **Settings** (gear icon) → **Manage Sources**.
2. Select **Add Source**, paste this URL, and press **Add**:

   ```text
   https://raw.githubusercontent.com/geodox/geodox-payloads/main/repo.json
   ```

3. Find **ps5-broadcast-ng** in the **geodox** source, then install and run it.
4. When a new release is out, install and run it from Payload Manager — it stops the old copy automatically.

### Manual install

Download the latest `ps5-broadcast-ng.elf` from [GitHub Releases](https://github.com/geodox/ps5-broadcast-ng/releases) and send or autoload it with your payload loader (`elfldr` on port `9021` recommended). Repeat this to update.

### First-time setup

1. On startup, the PS5 shows a notification:

   ```text
   ps5-broadcast-ng
   http://<ps5-ip>:8090
   ```

2. Open `http://<ps5-ip>:8090` on your phone or computer.
3. Under **Destinations**, click **Link** on **Twitch**, **YouTube**, and/or **Facebook Live**, copy the activation code, and approve it at `twitch.tv/activate`, `google.com/device`, or `facebook.com/device`.
   - Your stream key, username/channel/page name, title/description/privacy updates, and live viewer count are configured automatically.
   - Prefer not to link an account? Click **Key** to paste a stream key directly, or click **+ Add** under **Custom RTMP** to add up to 4 custom RTMP/RTMPS servers.
4. Your credentials are saved encrypted on the console at `/data/broadcast-ng/vault.bin` (console-bound AES-256-GCM, `0600`).
5. Click **Go Live** from `:8090` — or open **Broadcast** directly from the PS5 **Control Center**!

---

## Features

### Native PS5 Control Center Broadcast

Re-enables Sony's native **Broadcast** menu in the PS5 Control Center (`ServiceSelection`, `BroadcastSetup`, `BroadcastOptions`, `OnAir`, `ConfirmStop`) without PSN sign-in:

- **Native Change Service Multistream Toggles:** Linked/configured destinations (**Twitch**, **YouTube**, **Facebook Live**, **TikTok Live**, **Kick**, and your **Custom RTMP** servers) appear with brand icons and native PS5 checkboxes (`✕` to toggle ON/OFF for multistream, `□` to open an active service's native Setup panel, with native PS5 button hints underneath). Unlinked services are automatically hidden.
- **1440p & 4K in Native Video Quality:** Adds `2560 × 1440` and `3840 × 2160` (30/60 fps) directly into PS5's native **Broadcast Options → Video Quality** dropdown.
- Entering a stream title (or YouTube/Facebook description & privacy) updates your channel automatically — and syncs your Twitch game category.
- Live uptime and viewer count feed directly into PS5's native **OnAir** card.

### 1-Click Twitch, YouTube & Facebook Live Linking

- **Twitch (Helix OAuth):** Device Code Grant login (`twitch.tv/activate`), automatic stream key fetch, automatic token refresh, stream title & game category sync (`PATCH /helix/channels`), and live viewer count (`GET /helix/streams`).
- **YouTube (Data API v3):** Device Code Grant login (`google.com/device`), automatic stream key creation/fetch, automatic `liveBroadcast` creation & binding (`enableAutoStart` + `enableAutoStop`) so streams appear live on your channel immediately, title/description/privacy updates, and live viewer count.
- **Facebook Live (Graph API):** Device Login (`facebook.com/device`) with automatic `LIVE_NOW` broadcast creation & RTMPS ingest (`rtmps://live-api-s.facebook.com:443/rtmp`), title/description/privacy (`Public` / `Friends` / `Only Me`) sync, live viewer count, and live comments — plus manual Live Producer persistent stream-key fallback.
- **TikTok Live & Kick (Built-in RTMP/RTMPS):** Dedicated destination rows in `:8090` and PS5 **Change Service** (with brand icons, pre-filled Kick global RTMPS ingest, and encrypted stream keys in `vault.bin`).
- **Multiple Custom RTMP / RTMPS (up to 4):** Add, label, edit, delete, and individually toggle up to 4 custom `rtmp://` or `rtmps://` servers (Restream, self-hosted NGINX/MediaMTX, etc.) with standard AAC-LC or Enhanced RTMP v2 Opus.

### Simultaneous Multistream

Toggle on **2 or more destinations** (any combination of **Twitch**, **YouTube**, **Facebook Live**, **TikTok Live**, **Kick**, and up to **4 Custom RTMP** servers) from PS5's native **Change Service** panel or `:8090` to stream to all of them simultaneously from a **single hardware H.264 encode**:

- Each destination runs on its own isolated sender thread and bounded packet queue — a slow or dropped connection on one platform never stalls the others.
- Clickable green **`LIVE ↗`** badges in `:8090` jump straight to your live Twitch channel or YouTube watch page.

### Live Chat Overlay

- Reads live chat from **Twitch IRC (TLS 6697)**, **YouTube Live Chat**, and **Facebook Live Comments** simultaneously while broadcasting.
- Renders native translucent chat cards (with platform badges/icons) and a **`LIVE · <viewers>`** pill directly over **games and the Home screen** via `NPXS40011` (`rnps-notification-overlay`) — no voice chat session required, zero HBC binary patching, and full coexistence with `ps5-discord-ng`'s Voice Overlay.
- Pick any screen corner (**Bottom Right** by default so it never overlaps `ps5-discord-ng` at Top Right) from `:8090` or PS5's native **Broadcast Options → Overlay Position**, and read unified chat in the `:8090` **Live Chat** card.

### Hardware Video, Audio & Microphone Mixing

- **Hardware H.264:** **720p**, **1080p**, **1440p**, and **4K** at **30** or **60 fps** with configurable bitrate (`1,000–25,000 kbps`). *(1440p/4K capture cannot run while Sony Remote Play is connected.)*
- **Audio codecs:** Native hardware **48 kHz stereo AAC-LC** (default for Twitch/YouTube) or **Enhanced RTMP v2 Opus** (`64–320 kbps`), with sample-accurate PTS for smooth browser playback.
- **Microphone mixing (optional):** Toggle **Include microphone** to mix DualSense or USB headset mic audio natively into the broadcast stream via `libSceAvcap2`.
- **Stream Home Screen (optional):** Toggle **Stream Home screen** to include PS5 menus and Control Center when no game is running.
- **Auto-reconnect:** Automatically reconnects dropped RTMP/RTMPS targets without stopping capture.

---

## FAQ

> [!IMPORTANT]
> Before opening an issue, update to the **latest build** from [GitHub Releases](https://github.com/geodox/ps5-broadcast-ng/releases) and grab your log file from **`http://<ps5-ip>:8090/api/logs`** (or via FTP at `/data/broadcast-ng/broadcast-ng.log`). Credentials and stream keys are automatically redacted from logs.

<details>
<summary><b>YouTube says "Live unlock pending" or isn't enabled on my channel yet.</b></summary>

- Google requires new YouTube channels to verify their phone number and wait **24 hours** before live streaming activates in [YouTube Studio](https://studio.youtube.com/).
- Once the 24-hour unlock finishes, click **Fetch Key** next to YouTube on `http://<ps5-ip>:8090` (or just click **Go Live**) — `ps5-broadcast-ng` automatically creates a reusable stream key and binds a live broadcast for you.

</details>

<details>
<summary><b>Will this weaken my PSN / firmware-update blocking DNS?</b></summary>

- **No.** Many jailbreak DNS servers (such as `45.56.67.85`, Nomadic, or Al-Azif) sinkhole `googleapis.com` and `a.rtmps.youtube.com` to `0.0.0.0`.
- `ps5-broadcast-ng` detects `0.0.0.0`/`127.x` sinkholes **only on its own outbound streaming sockets** and resolves them directly via `1.1.1.1` / `8.8.8.8`. Your PS5's system DNS, firmware-update blocks, and telemetry blocks remain completely untouched.

</details>

<details>
<summary><b>Where are my stream keys and OAuth tokens stored?</b></summary>

- Exclusively on your PS5 at `/data/broadcast-ng/vault.bin` (`0600`), encrypted with **AES-256-GCM** using a key derived from your console's hardware ID + a random per-file salt. A copied `vault.bin` cannot be decrypted on another console or PC, and `config.json` contains zero secrets.
- Click **Unlink** (or **Key → Clear**) on `http://<ps5-ip>:8090` at any time to wipe stored credentials. See [PRIVACY.md](PRIVACY.md).

</details>

<details>
<summary><b>How do I build it myself?</b></summary>

Requires WSL / Linux with [ps5-payload-sdk](https://github.com/ps5-payload-dev/ps5-payload-sdk) (`prospero-clang` / `ld.lld`), plus static `libopus.a` and `libfdk-aac.a` in `$DAVE_PREFIX/lib` (default `~/dave-ps5-test/prefix`).

```bash
wsl -e bash src/build_payload.sh
```

The payload is written to `out/ps5-broadcast-ng.elf`.

**Source layout:**

```text
src/            payload entry, broadcast engine, RTMP/RTMPS publisher, Avcap2 + mic mixer,
                Twitch Helix, YouTube Data API v3 & Facebook Graph API clients, live chat,
                AES-256-GCM vault, web panel (:8090), and chainable Hermes UI installer
caves/          position-independent x86_64 Hermes evaluateJavaScript hook cave (BNGHRMS2)
assets/         README banner and screenshots
PRIVACY.md      privacy policy for local OAuth linking
```

</details>

---

## Credits

- **PS5 homebrew community** — [ps5-payload-sdk](https://github.com/ps5-payload-dev/ps5-payload-sdk) and the toolchain this project builds with.
- **Open-source codecs** — [libopus](https://opus-codec.org/) and Fraunhofer [fdk-aac](https://github.com/mstorsjo/fdk-aac).
- **Ko-fi supporters** — thank you for [supporting development](https://ko-fi.com/geodox). You keep these projects going.
- **Testers** — everyone who tested early builds and shared logs on [Discord](https://discord.gg/VEAsPEMkYg) or [GitHub Issues](https://github.com/geodox/ps5-broadcast-ng/issues).

This is an independent, unofficial community homebrew project. It is not affiliated with or endorsed by Sony Interactive Entertainment, PlayStation, Twitch, YouTube, Meta/Facebook, TikTok, or Kick.

## License

Released under the MIT license — see [LICENSE](LICENSE).
