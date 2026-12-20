# Privacy Policy — ps5-broadcast-ng

**ps5-broadcast-ng** runs 100% locally on your PlayStation 5 console. It does not operate any backend servers, analytics, telemetry, or third-party data collection.

## Data Accessed
When you link a **Twitch** or **YouTube** account via OAuth 2.0 Device Code Grant, the payload communicates directly from your console to official Twitch (`id.twitch.tv`, `api.twitch.tv`) and/or Google (`oauth2.googleapis.com`, `www.googleapis.com`) endpoints solely to:

- Read your channel username / display name for the PS5 Broadcast UI.
- Retrieve your RTMP/RTMPS stream key so you can broadcast directly to your channel.
- Update your live stream title, description, and privacy status when you edit them on your PS5 or local web control panel.
- Read your live viewer count while actively broadcasting.

## Storage & Security
- OAuth tokens and stream keys are stored exclusively on your local console at `/data/broadcast-ng/vault.bin`, encrypted with console-bound **AES-256-GCM** (`0600` permissions), and are redacted from local logs.
- No credentials, tokens, video, or audio are ever sent to the developer or any server other than the streaming platform(s) you explicitly link or configure.

## Revoking Access
- Click **Unlink Twitch** or **Unlink YouTube** in the local web control panel (`http://<ps5-ip>:8090`) to immediately delete stored tokens from your console.
- You may also revoke app permissions at any time from your [Twitch Connections](https://www.twitch.tv/settings/connections) or [Google Account Third-Party Connections](https://myaccount.google.com/connections) page.
