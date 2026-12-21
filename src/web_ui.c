#include "web_ui.h"
#include "broadcast.h"
#include "chat_client.h"
#include "facebook_api.h"
#include "stream_log.h"
#include "twitch_helix.h"
#include "youtube_api.h"
#include "version.h"

#include <arpa/inet.h>
#include <ctype.h>
#include <errno.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static int        g_listen_fd = -1;
static pthread_t  g_web_thr;
static int        g_web_started = 0;
static atomic_int g_web_stop = 0;

static const char INDEX_HTML[] =
"<!DOCTYPE html><html lang='en'><head><meta charset='utf-8'>"
"<meta name='viewport' content='width=device-width,initial-scale=1'>"
"<meta name='color-scheme' content='dark'>"
"<meta name='darkreader-lock'>"
"<title>Broadcast NG</title><style>"
":root{"
"--bg:#111214;--surface:#1b1c1f;--raised:#232428;--line:#2e3035;--text:#f2f3f5;--muted:#a3a7ae;--faint:#6d7079;"
"--accent:#5865f2;--accent-hi:#6d78f5;--on-accent:#fff;--live:#f23f43;--ok:#23a55a;--warn:#f0b232;--tw:#9146ff;--yt:#ff3b30;--fb:#1877f2;--tt:#fe2c55;--kk:#53fc18;"
"--shadow:0 1px 0 rgba(255,255,255,.03) inset,0 10px 30px rgba(0,0,0,.35)}"
"*{box-sizing:border-box}html{-webkit-text-size-adjust:100%}"
"body{margin:0;background:var(--bg);color:var(--text);font:15px/1.45 -apple-system,BlinkMacSystemFont,'Segoe UI',Roboto,'Helvetica Neue',Arial,sans-serif;-webkit-font-smoothing:antialiased}"
".wrap{max-width:600px;margin:0 auto;padding:20px 16px 40px}"
"header{display:flex;align-items:center;justify-content:space-between;gap:12px;margin:4px 2px 18px}"
".brand{display:flex;align-items:center;gap:10px;font-weight:700;font-size:17px;letter-spacing:-.01em}"
".mark{width:32px;height:32px;border-radius:9px;background:var(--accent);display:grid;place-items:center;color:#fff}"
".pill{display:inline-flex;align-items:center;gap:7px;padding:5px 12px;border-radius:99px;background:var(--surface);border:1px solid var(--line);font-size:12px;font-weight:600;color:var(--muted)}"
".card{background:var(--surface);border:1px solid var(--line);border-radius:16px;padding:20px;margin-bottom:14px;box-shadow:var(--shadow)}"
".card h2{margin:0 0 14px;font-size:12px;font-weight:700;letter-spacing:.08em;text-transform:uppercase;color:var(--faint);display:flex;align-items:center;justify-content:space-between}"
".state{display:flex;align-items:center;gap:12px}"
".dot{width:12px;height:12px;border-radius:50%;background:var(--faint);flex:none;box-shadow:0 0 0 4px color-mix(in srgb,var(--faint) 22%,transparent)}"
".s-live .dot{background:var(--live);box-shadow:0 0 0 4px color-mix(in srgb,var(--live) 25%,transparent);animation:pulse 1.6s ease-in-out infinite}"
".s-conn .dot{background:var(--warn);box-shadow:0 0 0 4px color-mix(in srgb,var(--warn) 25%,transparent)}"
".s-ready .dot{background:var(--ok);box-shadow:0 0 0 4px color-mix(in srgb,var(--ok) 22%,transparent)}"
".s-err .dot{background:var(--live)}"
"@keyframes pulse{50%{box-shadow:0 0 0 8px color-mix(in srgb,var(--live) 8%,transparent)}}"
".state-title{font-size:22px;font-weight:700;letter-spacing:-.02em}"
".state-sub{color:var(--muted);font-size:14px;margin-top:1px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
".stats{display:grid;grid-template-columns:repeat(4,1fr);gap:8px;margin:16px 0 4px}"
".stat{background:var(--raised);border-radius:10px;padding:9px 10px}"
".stat b{display:block;font-size:17px;font-variant-numeric:tabular-nums;letter-spacing:-.01em}"
".stat small{color:var(--faint);font-size:11px;text-transform:uppercase;letter-spacing:.06em}"
".tgt-row{display:flex;gap:8px;flex-wrap:wrap;margin-top:10px}"
".tbadge{font-size:12px;font-weight:600;padding:4px 10px;border-radius:99px;background:var(--raised);color:var(--muted);text-decoration:none;display:inline-flex;align-items:center;gap:4px}"
"a.tbadge:hover{filter:brightness(1.18)}"
".tbadge.LIVE{background:color-mix(in srgb,var(--ok) 18%,transparent);color:var(--ok)}"
".tbadge.CONNECTING,.tbadge.RECONNECTING{background:color-mix(in srgb,var(--warn) 18%,transparent);color:var(--warn)}"
".tbadge.ERROR{background:color-mix(in srgb,var(--live) 18%,transparent);color:var(--live)}"
".grid3{display:grid;grid-template-columns:1fr 1fr 1fr;gap:10px;margin-top:16px}"
"@media (max-width:480px){.grid3{grid-template-columns:1fr 1fr}.stats{grid-template-columns:repeat(2,1fr)}.state-title{font-size:20px}}"
"label.lbl{display:block;font-size:12px;color:var(--muted);margin-bottom:6px}"
"input[type=text],input[type=password],input[type=number]{width:100%;background:var(--raised);color:var(--text);border:1px solid var(--line);border-radius:10px;padding:10px 12px;font:inherit;font-size:14px}"
"select{width:100%;appearance:none;-webkit-appearance:none;background:var(--raised) url(\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='12' height='8' viewBox='0 0 12 8'%3E%3Cpath d='M1 1l5 5 5-5' fill='none' stroke='%23a3a7ae' stroke-width='1.6'/%3E%3C/svg%3E\") no-repeat right 14px center;color:var(--text);border:1px solid var(--line);border-radius:10px;padding:10px 36px 10px 12px;font:inherit;font-size:14px}"
"select:focus,input:focus,button:focus-visible,.switch input:focus-visible+i{outline:2px solid var(--accent);outline-offset:2px}"
".btn{display:inline-flex;align-items:center;justify-content:center;gap:8px;border:0;border-radius:10px;padding:10px 14px;font:inherit;font-weight:600;font-size:14px;cursor:pointer;transition:background .15s,opacity .15s,transform .05s;white-space:nowrap}"
".btn:active{transform:translateY(1px)}.btn:disabled{opacity:.4;cursor:not-allowed;transform:none}"
".btn-primary{background:var(--accent);color:var(--on-accent)}.btn-primary:hover:not(:disabled){background:var(--accent-hi)}"
".btn-danger{background:var(--live);color:#fff}"
".btn-quiet{background:var(--raised);color:var(--text);border:1px solid var(--line)}"
".btn-sm{padding:6px 11px;font-size:12.5px;border-radius:8px}"
".btn-wide{width:100%;margin-top:16px;padding:14px 16px;font-size:16px}"
".toggle{display:flex;align-items:center;justify-content:space-between;gap:14px;padding:12px 0;border-top:1px solid var(--line);cursor:pointer}"
".toggle.first{border-top:0;padding-top:4px}"
".toggle .t{font-size:14px;font-weight:600}.toggle .d{font-size:13px;color:var(--muted);margin-top:1px}"
".switch{position:relative;flex:none;display:inline-block}"
".switch input{position:absolute;opacity:0;width:0;height:0}"
".switch i{display:block;width:40px;height:24px;border-radius:99px;background:var(--line);transition:background .15s;position:relative;cursor:pointer}"
".switch i:after{content:'';position:absolute;top:3px;left:3px;width:18px;height:18px;border-radius:50%;background:#fff;transition:transform .15s;box-shadow:0 1px 2px rgba(0,0,0,.3)}"
".switch input:checked+i{background:var(--accent)}.switch input:checked+i:after{transform:translateX(16px)}"
".dest-row{padding:13px 0;border-top:1px solid var(--line)}.dest-row:first-of-type{border-top:0;padding-top:2px}.dest-row:last-of-type{padding-bottom:2px}"
".dest-top{display:flex;align-items:center;justify-content:space-between;gap:10px}"
".dest-l{display:flex;align-items:center;gap:11px;min-width:0}"
".dest-r{display:flex;align-items:center;gap:8px;flex:none}"
".sdot{width:10px;height:10px;border-radius:50%;flex:none}"
".dest-name{font-size:15px;font-weight:600;line-height:1.2}"
".dest-sub{font-size:12.5px;color:var(--muted);margin-top:2px;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}"
".dest-sub.ok{color:var(--ok)}"
".drawer{display:none;margin-top:11px;padding:12px;border-radius:10px;background:var(--raised)}"
".codebox{display:none;margin-top:11px;padding:11px 13px;border-radius:10px;background:color-mix(in srgb,var(--accent) 13%,var(--raised));border:1px solid color-mix(in srgb,var(--accent) 42%,transparent);font-size:13px}"
".codebox a{color:#8fa0ff;font-weight:600;text-decoration:none}.codebox a:hover{text-decoration:underline}"
".row{display:flex;gap:8px;align-items:center}"
".meta-box{margin-top:14px;padding-top:14px;border-top:1px solid var(--line)}"
".alert{display:none;margin-bottom:14px;padding:11px 14px;border-radius:12px;background:color-mix(in srgb,var(--live) 14%,transparent);color:var(--text);border:1px solid color-mix(in srgb,var(--live) 45%,transparent);font-size:14px}"
"details{margin-top:6px}"
"summary{cursor:pointer;color:var(--muted);font-size:13px;list-style:none;padding:6px 2px;user-select:none}"
"summary::-webkit-details-marker{display:none}"
"summary:before{content:'\\25B8  '}details[open] summary:before{content:'\\25BE  '}"
"pre{background:var(--bg);border:1px solid var(--line);border-radius:10px;padding:11px;font-size:11.5px;overflow:auto;max-height:240px;margin:8px 0 0;white-space:pre-wrap;color:var(--muted)}"
"footer{display:flex;align-items:center;justify-content:space-between;gap:12px;flex-wrap:wrap;margin:18px 2px 0;font-size:12px;color:var(--faint)}"
".upd{display:flex;align-items:center;justify-content:space-between;gap:12px;background:rgba(88,101,242,.14);border:1px solid rgba(88,101,242,.4);color:var(--text);padding:11px 14px;border-radius:12px;margin-bottom:14px;font-size:13px}"
".upd a{color:#9ea7ff;font-weight:600;text-decoration:none;white-space:nowrap}.upd a:hover{text-decoration:underline}"
".chat-list{max-height:220px;overflow-y:auto;display:flex;flex-direction:column;gap:6px;font-size:13.5px}"
".chat-msg{background:var(--raised);border-radius:9px;padding:7px 10px;line-height:1.35;word-break:break-word}"
".chat-tag{display:inline-block;font-size:10px;font-weight:700;text-transform:uppercase;padding:1px 6px;border-radius:4px;margin-right:6px;vertical-align:1px}"
".chat-tag.twitch{background:color-mix(in srgb,var(--tw) 28%,transparent);color:#c49bff}"
".chat-tag.youtube{background:color-mix(in srgb,var(--yt) 25%,transparent);color:#ff8a80}"
".chat-tag.facebook{background:color-mix(in srgb,var(--fb) 28%,transparent);color:#70b0ff}"
".hidden{display:none!important}"
"</style></head><body><div class='wrap'>"

"<header>"
"<div class='brand'>"
"<div class='mark' aria-hidden='true'><svg width='18' height='18' viewBox='0 0 24 24' fill='none' stroke='currentColor' stroke-width='2.2' stroke-linecap='round'><path d='M4.9 19.1a10 10 0 0 1 0-14.2M19.1 4.9a10 10 0 0 1 0 14.2M8.5 15.5a5 5 0 0 1 0-7M15.5 8.5a5 5 0 0 1 0 7'/><circle cx='12' cy='12' r='1.6' fill='currentColor'/></svg></div>"
"Broadcast NG"
"</div>"
"<div class='pill' id='hdrPill'>Offline</div>"
"</header>"

"<div class='upd hidden' id='updBanner'><span id='updText'>Update available</span>"
"<a id='updLink' href='https://github.com/geodox/ps5-broadcast-ng/releases/latest' target='_blank' rel='noopener'>View release &rarr;</a></div>"
"<div class='alert' id='err' role='alert'></div>"

"<section class='card'>"
"<h2><span>Go Live</span><span id='saveMsg' style='color:var(--ok);font-weight:600;text-transform:none;letter-spacing:0'></span></h2>"
"<div class='state s-ready' id='stateWrap'>"
"<div class='dot'></div>"
"<div style='min-width:0'>"
"<div class='state-title' id='stateTitle'>Ready to stream</div>"
"<div class='state-sub' id='stateSub'>Select a destination below</div>"
"</div></div>"

"<div id='liveStats' class='hidden'>"
"<div class='stats'>"
"<div class='stat'><b id='st_up'>00:00</b><small>Uptime</small></div>"
"<div class='stat'><b id='st_fps'>0</b><small>FPS</small></div>"
"<div class='stat'><b id='st_kbps'>0</b><small>Kbps</small></div>"
"<div class='stat'><b id='st_vc'>0</b><small>Viewers</small></div>"
"</div>"
"<div class='tgt-row' id='tgtBar'></div>"
"</div>"

"<div class='grid3'>"
"<div><label class='lbl' for='height'>Resolution</label><select id='height' onchange='saveCfg()'>"
"<option value='720'>720p</option><option value='1080'>1080p</option><option value='1440'>1440p</option><option value='2160'>4K</option>"
"</select></div>"
"<div><label class='lbl' for='fps'>Framerate</label><select id='fps' onchange='saveCfg()'>"
"<option value='30'>30 fps</option><option value='60'>60 fps</option>"
"</select></div>"
"<div><label class='lbl' for='video_kbps'>Bitrate (kbps)</label><input id='video_kbps' type='number' min='1000' max='25000' step='500' onchange='saveCfg()'></div>"
"</div>"

"<label class='toggle' style='margin-top:12px'>"
"<div><div class='t'>Stream Home screen</div><div class='d'>Include PS5 menus when no game is running</div></div>"
"<span class='switch'><input type='checkbox' id='full_screen' onchange='saveCfg()'><i></i></span>"
"</label>"
"<label class='toggle'>"
"<div><div class='t'>Include microphone</div><div class='d'>Mix DualSense / USB mic audio into stream</div></div>"
"<span class='switch'><input type='checkbox' id='include_mic' onchange='saveCfg()'><i></i></span>"
"</label>"
"<label class='toggle'>"
"<div><div class='t'>Show chat overlay on PS5</div><div class='d'>Render live Twitch &amp; YouTube chat over games &amp; Home</div></div>"
"<span class='switch'><input type='checkbox' id='display_comments' onchange='saveCfg()'><i></i></span>"
"</label>"
"<div style='display:flex;align-items:center;justify-content:space-between;gap:12px;padding:10px 0 2px;border-top:1px solid var(--line)'>"
"<span style='font-size:13px;color:var(--muted)'>Chat overlay corner</span>"
"<select id='overlay_pos' onchange='saveCfg()' style='width:155px;padding:7px 30px 7px 10px;font-size:13px'>"
"<option value='bottomRight'>Bottom Right</option><option value='bottomLeft'>Bottom Left</option>"
"<option value='topRight'>Top Right</option><option value='topLeft'>Top Left</option>"
"</select></div>"

"<button class='btn btn-primary btn-wide' id='btnLive' onclick='toggleLive()'>Go Live</button>"
"</section>"

"<section class='card hidden' id='chatCard'>"
"<h2><span>Live Chat</span><span id='chatCnt' style='font-weight:500;text-transform:none;letter-spacing:0;color:var(--faint)'></span></h2>"
"<div class='chat-list' id='chatList'><div style='color:var(--faint);font-size:13px'>Waiting for messages…</div></div>"
"</section>"

"<section class='card'>"
"<h2><span>Destinations</span><span style='font-weight:500;text-transform:none;letter-spacing:0;color:var(--faint)'>Toggle 2+ to multistream</span></h2>"

"<div class='dest-row'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--tw)'></span>"
"<div style='min-width:0'><div class='dest-name'>Twitch</div><div class='dest-sub' id='tw_sub'>Not linked</div></div></div>"
"<div class='dest-r'>"
"<button class='btn btn-primary btn-sm' id='tw_link' onclick='twAuth()'>Link</button>"
"<button class='btn btn-quiet btn-sm hidden' id='tw_unlink' onclick='twUnlink()'>Unlink</button>"
"<button class='btn btn-quiet btn-sm' onclick='tog(\"tw_drawer\")'>Key</button>"
"<label class='switch'><input type='checkbox' id='en_tw' onchange='saveCfg()'><i></i></label>"
"</div></div>"
"<div class='codebox' id='tw_code'></div>"
"<div class='drawer' id='tw_drawer'><div class='row'>"
"<input id='tw_key' type='password' placeholder='Manual Twitch stream key'>"
"<button class='btn btn-primary btn-sm' onclick='saveKey(\"twitch\",\"tw_key\")'>Save</button>"
"<button class='btn btn-quiet btn-sm' onclick='clearKey(\"twitch\")'>Clear</button>"
"</div></div></div>"

"<div class='dest-row'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--yt)'></span>"
"<div style='min-width:0'><div class='dest-name'>YouTube</div><div class='dest-sub' id='yt_sub'>Not linked</div></div></div>"
"<div class='dest-r'>"
"<button class='btn btn-primary btn-sm' id='yt_link' onclick='ytAuth()'>Link</button>"
"<button class='btn btn-primary btn-sm hidden' id='yt_refkey' onclick='ytRefreshKey()'>Fetch Key</button>"
"<button class='btn btn-quiet btn-sm hidden' id='yt_unlink' onclick='ytUnlink()'>Unlink</button>"
"<button class='btn btn-quiet btn-sm' onclick='tog(\"yt_drawer\")'>Key</button>"
"<label class='switch'><input type='checkbox' id='en_yt' onchange='saveCfg()'><i></i></label>"
"</div></div>"
"<div class='codebox' id='yt_code'></div>"
"<div class='drawer' id='yt_drawer'><div class='row'>"
"<input id='yt_key' type='password' placeholder='Manual YouTube stream key'>"
"<button class='btn btn-primary btn-sm' onclick='saveKey(\"youtube\",\"yt_key\")'>Save</button>"
"<button class='btn btn-quiet btn-sm' onclick='clearKey(\"youtube\")'>Clear</button>"
"</div></div></div>"

"<div class='dest-row'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--fb)'></span>"
"<div style='min-width:0'><div class='dest-name'>Facebook Live</div><div class='dest-sub' id='fb_sub'>Not linked</div></div></div>"
"<div class='dest-r'>"
"<button class='btn btn-primary btn-sm' id='fb_link' onclick='fbAuth()'>Link</button>"
"<button class='btn btn-quiet btn-sm hidden' id='fb_unlink' onclick='fbUnlink()'>Unlink</button>"
"<button class='btn btn-quiet btn-sm' onclick='tog(\"fb_drawer\")'>Key</button>"
"<label class='switch'><input type='checkbox' id='en_fb' onchange='saveCfg()'><i></i></label>"
"</div></div>"
"<div class='codebox' id='fb_code'></div>"
"<div class='drawer' id='fb_drawer'>"
"<div class='row' style='margin-bottom:8px'><input id='fb_key' type='password' placeholder='Live Producer persistent stream key'>"
"<button class='btn btn-primary btn-sm' onclick='saveKey(\"facebook\",\"fb_key\")'>Save</button>"
"<button class='btn btn-quiet btn-sm' onclick='clearKey(\"facebook\")'>Clear</button></div>"
"<div id='fbAppBox' class='row'><input id='fb_app_id' type='text' placeholder='Meta App ID (optional)'>"
"<input id='fb_ctok' type='password' placeholder='Client Token'>"
"<button class='btn btn-quiet btn-sm' onclick='fbAuth()'>Device Login</button></div>"
"</div></div>"

"<div class='dest-row'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--tt)'></span>"
"<div style='min-width:0'><div class='dest-name'>TikTok Live</div><div class='dest-sub' id='tt_sub'>Not configured</div></div></div>"
"<div class='dest-r'>"
"<button class='btn btn-quiet btn-sm' onclick='tog(\"tt_drawer\")'>Edit</button>"
"<label class='switch'><input type='checkbox' id='en_tt' onchange='saveCfg()'><i></i></label>"
"</div></div>"
"<div class='drawer' id='tt_drawer'>"
"<input id='tiktok_url' type='text' placeholder='TikTok Server URL (rtmp:// or rtmps:// from LIVE Center)' style='margin-bottom:8px'>"
"<div class='row'><input id='tt_key' type='password' placeholder='TikTok Stream Key'>"
"<button class='btn btn-primary btn-sm' onclick='saveTikTok()'>Save</button>"
"<button class='btn btn-quiet btn-sm' onclick='clearKey(\"tiktok\")'>Clear</button>"
"</div></div></div>"

"<div class='dest-row'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--kk)'></span>"
"<div style='min-width:0'><div class='dest-name'>Kick</div><div class='dest-sub' id='kk_sub'>Not configured</div></div></div>"
"<div class='dest-r'>"
"<button class='btn btn-quiet btn-sm' onclick='tog(\"kk_drawer\")'>Edit</button>"
"<label class='switch'><input type='checkbox' id='en_kk' onchange='saveCfg()'><i></i></label>"
"</div></div>"
"<div class='drawer' id='kk_drawer'>"
"<input id='kick_url' type='text' placeholder='rtmps://fa723fc1b171.global-contribute.live-video.net/app' style='margin-bottom:8px'>"
"<div class='row'><input id='kk_key' type='password' placeholder='Kick Stream Key (from Creator Dashboard)'>"
"<button class='btn btn-primary btn-sm' onclick='saveKick()'>Save</button>"
"<button class='btn btn-quiet btn-sm' onclick='clearKey(\"kick\")'>Clear</button>"
"</div></div></div>"

"<div id='cuList'></div>"
"<div class='dest-row' id='cuAddWrap'><div class='dest-top'>"
"<div class='dest-l'><span class='sdot' style='background:var(--accent);opacity:.6'></span>"
"<div style='min-width:0'><div class='dest-name' style='color:var(--muted)'>Custom RTMP</div><div class='dest-sub'>Add Kick, Restream, NGINX, or any RTMP/RTMPS server</div></div></div>"
"<div class='dest-r'><button class='btn btn-quiet btn-sm' onclick='tog(\"cu_add_drawer\")'>+ Add</button></div>"
"</div>"
"<div class='drawer' id='cu_add_drawer'>"
"<input id='cu_new_name' type='text' placeholder='Label (e.g. Kick, Restream)' style='margin-bottom:8px'>"
"<input id='cu_new_url' type='text' placeholder='rtmp:// or rtmps:// ingest URL' style='margin-bottom:8px'>"
"<div class='row'><input id='cu_new_key' type='password' placeholder='Stream key'>"
"<button class='btn btn-primary btn-sm' onclick='addCustom()'>Add</button>"
"</div></div></div>"

"<div class='meta-box hidden' id='metaBox'>"
"<label class='lbl' for='stream_title'>Stream title &amp; description</label>"
"<div class='row'>"
"<input id='stream_title' type='text' placeholder='Enter stream title…'>"
"<select id='yt_priv' class='hidden' style='width:146px;flex:none'><option value='public'>Public</option><option value='unlisted'>Unlisted / Friends</option><option value='private'>Private / Only Me</option></select>"
"<button class='btn btn-primary' onclick='updateTitle()'>Update</button>"
"</div>"
"<input id='stream_desc' class='hidden' type='text' placeholder='Stream description (YouTube / Facebook)…' style='margin-top:8px'>"
"<div id='titleMsg' style='font-size:12.5px;margin-top:6px'></div>"
"</div>"
"</section>"

"<section class='card' style='padding:14px 20px'>"
"<details><summary>Advanced settings</summary>"
"<div class='grid3' style='margin-top:12px'>"
"<div><label class='lbl' for='audio_kbps'>Audio (kbps)</label><input id='audio_kbps' type='number' min='64' max='320' step='16' onchange='saveCfg()'></div>"
"<div style='grid-column:span 2'><label class='lbl' for='audio_codec'>Audio codec</label><select id='audio_codec' onchange='saveCfg()'>"
"<option value='0'>AAC-LC 48 kHz (Twitch / YouTube)</option>"
"<option value='1'>Opus 48 kHz (Enhanced RTMP)</option>"
"</select></div></div>"
"<label class='toggle' style='margin-top:10px'>"
"<div><div class='t'>Auto-reconnect</div><div class='d'>Reconnect automatically if the network drops</div></div>"
"<span class='switch'><input type='checkbox' id='auto_reconnect' onchange='saveCfg()'><i></i></span>"
"</label>"
"</details>"
"<details id='logDet' ontoggle='if(this.open)refreshLogs()'><summary>Logs</summary>"
"<div style='display:flex;justify-content:flex-end;margin-top:6px'><button class='btn btn-quiet btn-sm' onclick='refreshLogs()'>Refresh</button></div>"
"<pre id='logs'>Loading…</pre>"
"</details>"
"</section>"

"<footer><span id='ver'>ps5-broadcast-ng</span><span>AES-256-GCM encrypted vault</span></footer>"
"</div><script>"
"let curState='OFFLINE',cfgLoaded=false,lastData=null;"
"const $=id=>document.getElementById(id);"
"function fmtTime(s){let h=Math.floor(s/3600),m=Math.floor((s%3600)/60),x=s%60;return h?([h,m,x].map(v=>String(v).padStart(2,'0')).join(':')):(String(m).padStart(2,'0')+':'+String(x).padStart(2,'0'));}"
"function tog(id){const el=$(id);el.style.display=el.style.display==='block'?'none':'block';}"
"function renderCode(uri,code){return '<div style=\"display:flex;align-items:center;justify-content:space-between;gap:10px;flex-wrap:wrap\">'+"
"'<span>Open <a href=\"'+uri+'\" target=\"_blank\" rel=\"noopener\">'+uri.replace(/^https?:\\/\\//,'')+'</a> &middot; Code: <b style=\"font-size:16px;letter-spacing:2px;color:var(--text)\">'+code+'</b></span>'+"
"'<button type=\"button\" class=\"btn btn-quiet btn-sm\" onclick=\"copyCode(\\''+code+'\\',this)\">Copy Code</button></div>';}"
"function copyCode(c,b){const done=()=>{const o=b.textContent;b.textContent='Copied!';setTimeout(()=>b.textContent=o,1500);};"
"if(navigator.clipboard&&navigator.clipboard.writeText){navigator.clipboard.writeText(c).then(done).catch(()=>fbCopy(c,done));}else{fbCopy(c,done);}}"
"function fbCopy(c,cb){const t=document.createElement('textarea');t.value=c;t.style.position='fixed';t.style.opacity='0';document.body.appendChild(t);t.select();try{document.execCommand('copy');}catch(e){}document.body.removeChild(t);cb();}"
"function setCodeBox(id,a){const b=$(id);"
"if(a.state==='pending'&&a.user_code){b.style.display='block';if(b.dataset.code!==a.user_code){b.dataset.code=a.user_code;b.innerHTML=renderCode(a.verification_uri,a.user_code);}}"
"else if(a.state==='error'&&a.error){b.dataset.code='';b.style.display='block';b.textContent='Error: '+a.error;}"
"else{b.dataset.code='';b.style.display='none';}}"
"async function poll(){try{const r=await fetch('/api/status');const d=await r.json();lastData=d;curState=d.state;"
"$('ver').textContent='ps5-broadcast-ng v'+d.version;"
"const active=(d.state==='LIVE'||d.state==='CONNECTING'||d.state==='RECONNECTING');"
"const sw=$('stateWrap'),st=$('stateTitle'),ss=$('stateSub'),hp=$('hdrPill');"
"const activeNames=[];"
"const twOn=cfgLoaded?$('en_tw').checked:(d.multistream?!!d.enable_twitch:(d.preset==='twitch'));"
"const ytOn=cfgLoaded?$('en_yt').checked:(d.multistream?!!d.enable_youtube:(d.preset==='youtube'));"
"const fbOn=cfgLoaded?$('en_fb').checked:(d.multistream?!!d.enable_facebook:(d.preset==='facebook'));"
"const ttOn=cfgLoaded?$('en_tt').checked:(d.multistream?!!d.enable_tiktok:(d.preset==='tiktok'));"
"const kkOn=cfgLoaded?$('en_kk').checked:(d.multistream?!!d.enable_kick:(d.preset==='kick'));"
"const cdests=d.custom_dests||[];"
"if(twOn)activeNames.push('Twitch');if(ytOn)activeNames.push('YouTube');if(fbOn)activeNames.push('Facebook');if(ttOn)activeNames.push('TikTok');if(kkOn)activeNames.push('Kick');"
"cdests.forEach(c=>{if(c.enabled)activeNames.push(c.name||'Custom RTMP');});"
"if(d.state==='LIVE'){sw.className='state s-live';st.textContent='Live';ss.textContent=(activeNames.join(' + ')||'Streaming')+' · '+d.width+'x'+d.height+' @ '+d.fps+' fps';hp.textContent='Live';}"
"else if(d.state==='CONNECTING'||d.state==='RECONNECTING'){sw.className='state s-conn';st.textContent=d.state==='CONNECTING'?'Connecting…':'Reconnecting…';ss.textContent=activeNames.join(' + ')||'Ingest';hp.textContent='Connecting';}"
"else if(d.state==='ERROR'){sw.className='state s-err';st.textContent='Stream error';ss.textContent=d.last_error||'Check logs for details';hp.textContent='Error';}"
"else{sw.className='state s-ready';st.textContent='Ready to stream';ss.textContent=activeNames.length?('Target: '+activeNames.join(' + ')):'Enable a destination below';hp.textContent='Ready';}"
"$('liveStats').classList.toggle('hidden',!active);"
"$('chatCard').classList.toggle('hidden',!active);"
"$('st_up').textContent=fmtTime(d.uptime_sec);$('st_fps').textContent=String(d.cur_fps);$('st_kbps').textContent=String(d.cur_kbps);$('st_vc').textContent=String(d.viewer_count||0);"
"const ta=d.twitch_auth||{},ya=d.youtube_auth||{},fa=d.facebook_auth||{};const twL=(ta.state==='linked'),ytL=(ya.state==='linked'),fbL=(fa.state==='linked');"
"const tb=$('tgtBar');if(d.targets){const vis=d.targets.filter(t=>t.state!=='OFFLINE'||t.error);"
"tb.innerHTML=vis.map(t=>{"
"const txt=t.name+' · '+t.state+(t.state==='LIVE'?' ('+(t.bytes_sent/1048576).toFixed(1)+' MB)':(t.error?' ('+t.error+')':''));"
"let url='';if(t.state==='LIVE'){"
"if(t.id==='twitch'&&ta.login)url='https://twitch.tv/'+encodeURIComponent(ta.login);"
"else if(t.id==='youtube')url=ya.broadcast_id?('https://youtube.com/watch?v='+encodeURIComponent(ya.broadcast_id)):'https://studio.youtube.com/';}"
"return url?('<a class=\"tbadge '+t.state+'\" href=\"'+url+'\" target=\"_blank\" rel=\"noopener\">'+txt+' &#8599;</a>'):('<span class=\"tbadge '+t.state+'\">'+txt+'</span>');"
"}).join('');}"
"const e=$('err');if(d.last_error){e.textContent=d.last_error;e.style.display='block';}else{e.style.display='none';}"
"const btn=$('btnLive');btn.textContent=active?'Stop Broadcast':'Go Live';btn.className='btn btn-wide '+(active?'btn-danger':'btn-primary');"
"const ts=$('tw_sub');ts.textContent=twL?('@'+(ta.login||'twitch')+(d.has_twitch_key?' · Ready':' · No key')):(d.has_twitch_key?'Stream key saved':'Not linked');"
"ts.className='dest-sub'+(twL||d.has_twitch_key?' ok':'');"
"$('tw_link').classList.toggle('hidden',twL);$('tw_unlink').classList.toggle('hidden',!twL);setCodeBox('tw_code',ta);"
"const ys=$('yt_sub');ys.textContent=ytL?((ya.channel||'YouTube')+(d.has_youtube_key?' · Ready':' · Live unlock pending')):(d.has_youtube_key?'Stream key saved':'Not linked');"
"ys.className='dest-sub'+(ytL||d.has_youtube_key?' ok':'');"
"$('yt_link').classList.toggle('hidden',ytL);$('yt_unlink').classList.toggle('hidden',!ytL);$('yt_refkey').classList.toggle('hidden',!(ytL&&!d.has_youtube_key));setCodeBox('yt_code',ya);"
"const fs=$('fb_sub');fs.textContent=fbL?((fa.page_name||'Facebook Live')+' · Ready'):(d.has_facebook_key?'Stream key saved':'Not linked');"
"fs.className='dest-sub'+(fbL||d.has_facebook_key?' ok':'');"
"$('fb_link').classList.toggle('hidden',fbL);$('fb_unlink').classList.toggle('hidden',!fbL);$('fbAppBox').classList.toggle('hidden',!!fa.has_default_app);setCodeBox('fb_code',fa);"
"const tts=$('tt_sub');tts.textContent=(d.tiktok_url&&d.has_tiktok_key)?'Configured · Ready':(d.has_tiktok_key?'Key saved (set Server URL)':'Not configured');"
"tts.className='dest-sub'+((d.tiktok_url&&d.has_tiktok_key)?' ok':'');"
"const kks=$('kk_sub');kks.textContent=(d.kick_url&&d.has_kick_key)?'Configured · Ready':(d.has_kick_key?'Key saved (set URL)':'Not configured');"
"kks.className='dest-sub'+((d.kick_url&&d.has_kick_key)?' ok':'');"
"renderCustomList(cdests);"
"$('cuAddWrap').classList.toggle('hidden',cdests.length>=4);"
"$('metaBox').classList.toggle('hidden',!(twL||ytL||fbL));$('yt_priv').classList.toggle('hidden',!(ytL||fbL));$('stream_desc').classList.toggle('hidden',!(ytL||fbL));"
"if(!cfgLoaded){cfgLoaded=true;$('en_tw').checked=twOn;$('en_yt').checked=ytOn;$('en_fb').checked=fbOn;$('en_tt').checked=ttOn;$('en_kk').checked=kkOn;$('tiktok_url').value=d.tiktok_url||'';$('kick_url').value=d.kick_url||'';"
"$('height').value=String(d.height);$('fps').value=String(d.fps);"
"$('video_kbps').value=d.video_kbps;$('audio_kbps').value=d.audio_kbps;$('audio_codec').value=String(d.audio_codec||0);"
"$('full_screen').checked=!!d.full_screen;$('include_mic').checked=!!d.include_mic;$('display_comments').checked=!!d.display_comments;$('overlay_pos').value=d.overlay_pos||'bottomRight';$('auto_reconnect').checked=!!d.auto_reconnect;}}catch(e){}}"
"let lastCuSig='';"
"function renderCustomList(list){"
"const sig=JSON.stringify(list);if(sig===lastCuSig)return;lastCuSig=sig;"
"const openSet={};list.forEach((_,i)=>{const el=$('cu_dr_'+i);if(el&&el.style.display==='block')openSet[i]=1;});"
"$('cuList').innerHTML=list.map((c,i)=>{"
"const ok=!!(c.url&&c.has_key);const sub=ok?(escH(c.url)+' · Ready'):(c.has_key?'Key saved (set URL)':'Missing URL or key');"
"return '<div class=\"dest-row\"><div class=\"dest-top\">'+"
"'<div class=\"dest-l\"><span class=\"sdot\" style=\"background:var(--accent)\"></span>'+"
"'<div style=\"min-width:0\"><div class=\"dest-name\">'+escH(c.name||'Custom RTMP')+'</div><div class=\"dest-sub'+(ok?' ok':'')+'\">'+sub+'</div></div></div>'+"
"'<div class=\"dest-r\">'+"
"'<button class=\"btn btn-quiet btn-sm\" onclick=\"tog(\\'cu_dr_'+i+'\\')\">Edit</button>'+"
"'<label class=\"switch\"><input type=\"checkbox\" '+(c.enabled?'checked':'')+' onchange=\"togCustom('+i+',this.checked)\"><i></i></label>'+"
"'</div></div>'+"
"'<div class=\"drawer\" id=\"cu_dr_'+i+'\" style=\"display:'+(openSet[i]?'block':'none')+'\">'+"
"'<input id=\"cu_nm_'+i+'\" type=\"text\" value=\"'+escH(c.name||'')+'\" placeholder=\"Label\" style=\"margin-bottom:8px\">'+"
"'<input id=\"cu_ur_'+i+'\" type=\"text\" value=\"'+escH(c.url||'')+'\" placeholder=\"rtmp:// or rtmps:// ingest URL\" style=\"margin-bottom:8px\">'+"
"'<div class=\"row\"><input id=\"cu_ky_'+i+'\" type=\"password\" placeholder=\"'+(c.has_key?'Saved (enter to replace)':'Stream key')+'\">'+"
"'<button class=\"btn btn-primary btn-sm\" onclick=\"saveCustomAt('+i+')\">Save</button>'+"
"'<button class=\"btn btn-quiet btn-sm\" onclick=\"delCustom('+i+')\">Delete</button>'+"
"'</div></div></div>';"
"}).join('');}"
"function buildCfg(extra){const tw=$('en_tw').checked?1:0,yt=$('en_yt').checked?1:0,fb=$('en_fb').checked?1:0,tt=$('en_tt').checked?1:0,kk=$('en_kk').checked?1:0;"
"const cdests=(lastData&&lastData.custom_dests)||[];"
"const cuCnt=cdests.filter(c=>c.enabled).length;const cu=cuCnt>0?1:0;"
"const multi=(tw+yt+fb+tt+kk+cuCnt)>1?1:0;const preset=tw?'twitch':(yt?'youtube':(fb?'facebook':(tt?'tiktok':(kk?'kick':'custom'))));"
"return Object.assign({preset:preset,multistream:multi,enable_twitch:tw,enable_youtube:yt,enable_facebook:fb,enable_tiktok:tt,enable_kick:kk,enable_custom:cu,"
"height:Number($('height').value),fps:Number($('fps').value),video_kbps:Number($('video_kbps').value),"
"audio_kbps:Number($('audio_kbps').value),audio_codec:Number($('audio_codec').value),"
"full_screen:$('full_screen').checked?1:0,include_mic:$('include_mic').checked?1:0,"
"display_comments:$('display_comments').checked?1:0,overlay_pos:$('overlay_pos').value,auto_reconnect:$('auto_reconnect').checked?1:0},extra||{});}"
"async function saveCfg(extra){const r=await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(buildCfg(extra))});"
"if(r.ok){const m=$('saveMsg');m.textContent='Saved';setTimeout(()=>m.textContent='',1400);poll();}}"
"async function saveKey(p,inp){const v=$(inp).value.trim();if(!v)return;const ex={};ex[p+'_key']=v;await saveCfg(ex);$(inp).value='';tog(inp.replace('_key','_drawer'));}"
"async function saveTikTok(){const u=$('tiktok_url').value.trim(),k=$('tt_key').value.trim();const ex={tiktok_url:u};if(k)ex.tiktok_key=k;await saveCfg(ex);$('tt_key').value='';tog('tt_drawer');}"
"async function saveKick(){const u=$('kick_url').value.trim(),k=$('kk_key').value.trim();const ex={kick_url:u};if(k)ex.kick_key=k;await saveCfg(ex);$('kk_key').value='';tog('kk_drawer');}"
"async function addCustom(){const nm=$('cu_new_name').value.trim(),u=$('cu_new_url').value.trim(),k=$('cu_new_key').value.trim();"
"if(!u)return;const r=await fetch('/api/custom/save',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({idx:99,name:nm||'Custom RTMP',url:u,key:k,enabled:1})});"
"if(r.ok){$('cu_new_name').value='';$('cu_new_url').value='';$('cu_new_key').value='';tog('cu_add_drawer');lastCuSig='';poll();}}"
"async function saveCustomAt(i){const nm=$('cu_nm_'+i).value.trim(),u=$('cu_ur_'+i).value.trim(),k=$('cu_ky_'+i).value.trim();"
"const body={idx:i,name:nm||'Custom RTMP',url:u};if(k)body.key=k;"
"const r=await fetch('/api/custom/save',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});"
"if(r.ok){$('cu_ky_'+i).value='';tog('cu_dr_'+i);lastCuSig='';const m=$('saveMsg');m.textContent='Saved';setTimeout(()=>m.textContent='',1400);poll();}}"
"async function delCustom(i){const r=await fetch('/api/custom/delete',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({idx:i})});"
"if(r.ok){lastCuSig='';poll();}}"
"async function togCustom(i,on){const r=await fetch('/api/custom/toggle',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({idx:i,enabled:on?1:0})});"
"if(r.ok){lastCuSig='';const m=$('saveMsg');m.textContent='Saved';setTimeout(()=>m.textContent='',1400);poll();}}"
"async function clearKey(p){await fetch('/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({clear_key:p})});poll();}"
"async function toggleLive(){const active=(curState==='LIVE'||curState==='CONNECTING'||curState==='RECONNECTING');"
"if(!active)await saveCfg();await fetch(active?'/api/stop':'/api/start',{method:'POST'});setTimeout(poll,300);}"
"async function twAuth(){const r=await fetch('/api/twitch/auth',{method:'POST',headers:{'Content-Type':'application/json'},body:'{}'});"
"const j=await r.json();if(!r.ok){const cb=$('tw_code');cb.style.display='block';cb.textContent='Error: '+(j.error||'failed');return;}poll();}"
"async function twUnlink(){await fetch('/api/twitch/unlink',{method:'POST'});poll();}"
"async function ytAuth(){const r=await fetch('/api/youtube/auth',{method:'POST',headers:{'Content-Type':'application/json'},body:'{}'});"
"const j=await r.json();if(!r.ok){const cb=$('yt_code');cb.style.display='block';cb.textContent='Error: '+(j.error||'failed');return;}poll();}"
"async function ytUnlink(){await fetch('/api/youtube/unlink',{method:'POST'});poll();}"
"async function fbAuth(){const aid=$('fb_app_id').value.trim(),ct=$('fb_ctok').value.trim();"
"const r=await fetch('/api/facebook/auth',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({app_id:aid,client_token:ct})});"
"const j=await r.json();if(!r.ok){const cb=$('fb_code');cb.style.display='block';cb.textContent='Error: '+(j.error||'failed');if((j.error||'').indexOf('App ID')>=0)$('fb_drawer').style.display='block';return;}poll();}"
"async function fbUnlink(){await fetch('/api/facebook/unlink',{method:'POST'});poll();}"
"async function ytRefreshKey(){const b=$('yt_refkey');b.disabled=true;b.textContent='Fetching…';"
"const r=await fetch('/api/youtube/refresh_key',{method:'POST'});const j=await r.json();"
"b.disabled=false;b.textContent='Fetch Key';"
"if(!r.ok){const cb=$('yt_code');cb.style.display='block';cb.textContent='Error: '+(j.error||'failed');}else{$('yt_code').style.display='none';poll();}}"
"async function checkUpdate(curVer){try{const r=await fetch('https://api.github.com/repos/geodox/ps5-broadcast-ng/releases/latest');"
"if(!r.ok)return;const j=await r.json();const tag=(j.tag_name||'').replace(/^v/,'');"
"const base=(curVer||'').split(' ')[0];if(tag&&base&&tag!==base){"
"$('updText').textContent='Update available: v'+tag;"
"if(j.html_url)$('updLink').href=j.html_url;$('updBanner').classList.remove('hidden');}}catch(e){}}"
"async function updateTitle(){const t=$('stream_title').value.trim(),d=$('stream_desc').value.trim(),pr=$('yt_priv').value;if(!t&&!d)return;"
"const ta=(lastData&&lastData.twitch_auth)||{},ya=(lastData&&lastData.youtube_auth)||{},fa=(lastData&&lastData.facebook_auth)||{};const msgs=[];let okAll=true;"
"if(ta.state==='linked'&&t){const r=await fetch('/api/title',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({provider:'twitch',title:t})});"
"const j=await r.json();if(r.ok)msgs.push('✓ Twitch');else{okAll=false;msgs.push('✗ Twitch: '+(j.error||'err'));}}"
"if(ya.state==='linked'){const r=await fetch('/api/youtube/meta',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title:t,description:d,privacy:pr})});"
"const j=await r.json();if(r.ok)msgs.push('✓ YouTube');else{okAll=false;msgs.push('✗ YouTube: '+(j.error||'err'));}}"
"if(fa.state==='linked'){const r=await fetch('/api/facebook/meta',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify({title:t,description:d,privacy:pr})});"
"const j=await r.json();if(r.ok)msgs.push('✓ Facebook');else{okAll=false;msgs.push('✗ Facebook: '+(j.error||'err'));}}"
"const m=$('titleMsg');m.textContent=msgs.join('  ·  ');m.style.color=okAll?'var(--ok)':'var(--warn)';}"
"async function refreshLogs(){try{const r=await fetch('/api/logs');$('logs').textContent=await r.text();}catch(e){}}"
"let lastChatId=0;"
"function escH(s){return String(s).replace(/&/g,'&amp;').replace(/</g,'&lt;').replace(/>/g,'&gt;');}"
"async function pollChat(){if(curState!=='LIVE')return;try{const r=await fetch('/api/chat');if(!r.ok)return;"
"const arr=await r.json();const el=$('chatList');$('chatCnt').textContent=arr.length?(arr.length+' messages'):'';"
"if(!arr.length)return;const topId=arr[arr.length-1].id;if(topId===lastChatId)return;lastChatId=topId;"
"el.innerHTML=arr.map(m=>'<div class=\"chat-msg\"><span class=\"chat-tag '+escH(m.p)+'\">'+(m.p==='youtube'?'YT':(m.p==='facebook'?'FB':'TW'))+'</span><b>'+escH(m.a)+'</b>: '+escH(m.t)+'</div>').join('');"
"el.scrollTop=el.scrollHeight;}catch(e){}}"
"let updChecked=false;"
"poll().then(()=>{if(lastData&&!updChecked){updChecked=true;checkUpdate(lastData.version);}});setInterval(poll,1500);setInterval(pollChat,2000);setInterval(()=>{if($('logDet').open)refreshLogs();},5000);"
"</script></body></html>";

static void send_all(int fd, const char *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, 0);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) break;
        off += (size_t)n;
    }
}

static void send_http(int fd, int code, const char *status, const char *ctype,
                      const char *body, size_t body_len) {
    char hdr[512];
    int hlen = snprintf(hdr, sizeof(hdr),
                        "HTTP/1.1 %d %s\r\n"
                        "Content-Type: %s\r\n"
                        "Content-Length: %zu\r\n"
                        "Cache-Control: no-store\r\n"
                        "Connection: close\r\n\r\n",
                        code, status, ctype, body_len);
    if (hlen > 0) send_all(fd, hdr, (size_t)hlen);
    if (body && body_len > 0) send_all(fd, body, body_len);
}

static size_t json_escape_str(const char *src, char *dst, size_t cap) {
    size_t n = 0;
    for (; *src && n + 2 < cap; src++) {
        if (*src == '"' || *src == '\\') {
            dst[n++] = '\\';
            dst[n++] = *src;
        } else if (*src == '\n') {
            dst[n++] = '\\';
            dst[n++] = 'n';
        } else if ((unsigned char)*src >= 0x20) {
            dst[n++] = *src;
        }
    }
    dst[n] = '\0';
    return n;
}

/* Minimal JSON field parsers for POST /api/config */
static const char *jfind(const char *j, const char *key) {
    char pat[64];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(j, pat);
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return NULL;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    return p;
}
static int jstr(const char *j, const char *key, char *out, size_t cap) {
    const char *p = jfind(j, key);
    if (!p || *p != '"') return -1;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (n + 1 < cap) out[n++] = *p;
        p++;
    }
    out[n] = '\0';
    return 0;
}
static int ju32(const char *j, const char *key, uint32_t *out) {
    const char *p = jfind(j, key);
    if (!p) return -1;
    if (strncmp(p, "true", 4) == 0)  { *out = 1; return 0; }
    if (strncmp(p, "false", 5) == 0) { *out = 0; return 0; }
    if (!isdigit((unsigned char)*p)) return -1;
    *out = (uint32_t)strtoul(p, NULL, 10);
    return 0;
}

static void handle_client(int fd) {
    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));

    char req[8192];
    size_t got = 0;
    size_t content_len = 0;
    char *body = NULL;

    while (got + 1 < sizeof(req)) {
        ssize_t n = recv(fd, req + got, sizeof(req) - 1 - got, 0);
        if (n <= 0) break;
        got += (size_t)n;
        req[got] = '\0';
        if (!body) {
            char *sep = strstr(req, "\r\n\r\n");
            if (sep) {
                body = sep + 4;
                const char *cl = strstr(req, "Content-Length:");
                if (!cl) cl = strstr(req, "content-length:");
                if (cl && cl < sep) content_len = (size_t)strtoul(cl + 15, NULL, 10);
            }
        }
        if (body && (got - (size_t)(body - req)) >= content_len) break;
    }
    if (got == 0) return;

    char method[16] = {0}, path[128] = {0};
    if (sscanf(req, "%15s %127s", method, path) != 2) {
        send_http(fd, 400, "Bad Request", "text/plain", "Bad Request", 11);
        return;
    }

    if (strcmp(method, "GET") == 0 && strcmp(path, "/") == 0) {
        send_http(fd, 200, "OK", "text/html; charset=utf-8", INDEX_HTML, sizeof(INDEX_HTML) - 1);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/status") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        char e_url[1024], e_tw[512], e_yt[512], e_fb[512], e_tt[1024], e_kk[1024], e_cu[1024], e_err[384], e_pre[64];
        json_escape_str(bng_config_active_url(&st.cfg), e_url, sizeof(e_url));
        json_escape_str(st.cfg.twitch_url, e_tw, sizeof(e_tw));
        json_escape_str(st.cfg.youtube_url, e_yt, sizeof(e_yt));
        json_escape_str(st.cfg.facebook_url, e_fb, sizeof(e_fb));
        json_escape_str(st.cfg.tiktok_url, e_tt, sizeof(e_tt));
        json_escape_str(st.cfg.kick_url, e_kk, sizeof(e_kk));
        json_escape_str(st.cfg.custom_url, e_cu, sizeof(e_cu));
        json_escape_str(st.last_error, e_err, sizeof(e_err));
        json_escape_str(st.cfg.preset, e_pre, sizeof(e_pre));

        int h_tw = st.cfg.keys.twitch_key[0] ? 1 : 0;
        int h_yt = st.cfg.keys.youtube_key[0] ? 1 : 0;
        int h_fb = st.cfg.keys.facebook_key[0] ? 1 : 0;
        int h_tt = st.cfg.keys.tiktok_key[0] ? 1 : 0;
        int h_kk = st.cfg.keys.kick_key[0] ? 1 : 0;
        int h_cu = st.cfg.keys.custom_key[0] ? 1 : 0;
        int h_ck[BNG_MAX_CUSTOM_DESTS] = {0};
        for (uint32_t ci = 0; ci < st.cfg.custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
            h_ck[ci] = st.cfg.keys.custom_keys[ci][0] ? 1 : 0;
        }
        int h_act = bng_config_active_key(&st.cfg)[0] ? 1 : 0;
        char e_cid[128] = {0}, e_ybid[128] = {0};
        json_escape_str(st.cfg.keys.twitch_client_id, e_cid, sizeof(e_cid));
        json_escape_str(st.cfg.keys.youtube_broadcast_id, e_ybid, sizeof(e_ybid));
        vault_zero(&st.cfg.keys);

        twitch_auth_state_t ta;
        twitch_helix_get_auth_state(&ta);
        char e_tcode[64], e_turi[512], e_tlog[128], e_terr[320];
        json_escape_str(ta.user_code, e_tcode, sizeof(e_tcode));
        json_escape_str(ta.verification_uri, e_turi, sizeof(e_turi));
        json_escape_str(ta.login, e_tlog, sizeof(e_tlog));
        json_escape_str(ta.error, e_terr, sizeof(e_terr));

        youtube_auth_state_t ya;
        youtube_api_get_auth_state(&ya);
        char e_ycode[64], e_yuri[512], e_ych[256], e_yerr[320];
        json_escape_str(ya.user_code, e_ycode, sizeof(e_ycode));
        json_escape_str(ya.verification_uri, e_yuri, sizeof(e_yuri));
        json_escape_str(ya.channel, e_ych, sizeof(e_ych));
        json_escape_str(ya.error, e_yerr, sizeof(e_yerr));
        int yt_has_def = (sizeof(BNG_DEFAULT_YT_CLIENT_ID) > 1 && sizeof(BNG_DEFAULT_YT_CLIENT_SECRET) > 1) ? 1 : 0;

        facebook_auth_state_t fa;
        facebook_api_get_auth_state(&fa);
        char e_fcode[64], e_furi[512], e_fpg[256], e_ferr[320];
        json_escape_str(fa.user_code, e_fcode, sizeof(e_fcode));
        json_escape_str(fa.verification_uri, e_furi, sizeof(e_furi));
        json_escape_str(fa.page_name, e_fpg, sizeof(e_fpg));
        json_escape_str(fa.error, e_ferr, sizeof(e_ferr));
        int fb_has_def = (sizeof(BNG_DEFAULT_FB_APP_ID) > 1 && sizeof(BNG_DEFAULT_FB_CLIENT_TOKEN) > 1) ? 1 : 0;

        char ip[64] = "ps5";
        {
            int s = socket(AF_INET, SOCK_DGRAM, 0);
            if (s >= 0) {
                struct sockaddr_in dst;
                memset(&dst, 0, sizeof(dst));
                dst.sin_family = AF_INET;
                dst.sin_port = htons(53);
                inet_pton(AF_INET, "8.8.8.8", &dst.sin_addr);
                if (connect(s, (struct sockaddr *)&dst, sizeof(dst)) == 0) {
                    struct sockaddr_in loc;
                    socklen_t llen = sizeof(loc);
                    if (getsockname(s, (struct sockaddr *)&loc, &llen) == 0)
                        inet_ntop(AF_INET, &loc.sin_addr, ip, (socklen_t)sizeof(ip));
                }
                close(s);
            }
        }

        char tjson[2048] = "[";
        size_t tpos = 1;
        for (uint32_t ti = 0; ti < st.target_count && ti < BNG_MAX_TARGETS; ti++) {
            char te[256], tn[128];
            json_escape_str(st.targets[ti].last_error, te, sizeof(te));
            json_escape_str(st.targets[ti].name, tn, sizeof(tn));
            tpos += (size_t)snprintf(tjson + tpos, sizeof(tjson) - tpos,
                "%s{\"id\":\"%s\",\"name\":\"%s\",\"state\":\"%s\","
                "\"bytes_sent\":%llu,\"dropped\":%llu,\"error\":\"%s\"}",
                ti ? "," : "", st.targets[ti].id, tn,
                bng_state_name(st.targets[ti].state),
                (unsigned long long)st.targets[ti].bytes_sent,
                (unsigned long long)st.targets[ti].dropped, te);
        }
        snprintf(tjson + tpos, sizeof(tjson) - tpos, "]");

        char cjson[4096] = "[";
        size_t cpos = 1;
        for (uint32_t ci = 0; ci < st.cfg.custom_count && ci < BNG_MAX_CUSTOM_DESTS; ci++) {
            char cn[128], cu[1024];
            json_escape_str(st.cfg.custom_dests[ci].name, cn, sizeof(cn));
            json_escape_str(st.cfg.custom_dests[ci].url, cu, sizeof(cu));
            cpos += (size_t)snprintf(cjson + cpos, sizeof(cjson) - cpos,
                "%s{\"idx\":%u,\"name\":\"%s\",\"url\":\"%s\",\"enabled\":%u,\"has_key\":%d}",
                ci ? "," : "", ci, cn, cu, st.cfg.custom_dests[ci].enabled, h_ck[ci]);
        }
        snprintf(cjson + cpos, sizeof(cjson) - cpos, "]");

        char out[12288];
        int n = snprintf(out, sizeof(out),
            "{\"version\":\"%s\",\"local_ip\":\"%s\",\"state\":\"%s\",\"uptime_sec\":%llu,"
            "\"video_frames\":%llu,\"audio_frames\":%llu,\"bytes_sent\":%llu,"
            "\"cur_fps\":%u,\"cur_kbps\":%u,\"audio_active\":%d,\"viewer_count\":%d,"
            "\"last_error\":\"%s\",\"has_stream_key\":%d,"
            "\"has_twitch_key\":%d,\"has_youtube_key\":%d,\"has_facebook_key\":%d,\"has_tiktok_key\":%d,\"has_kick_key\":%d,\"has_custom_key\":%d,"
            "\"preset\":\"%s\",\"rtmp_url\":\"%s\","
            "\"twitch_url\":\"%s\",\"youtube_url\":\"%s\",\"facebook_url\":\"%s\",\"tiktok_url\":\"%s\",\"kick_url\":\"%s\",\"custom_url\":\"%s\","
            "\"width\":%u,\"height\":%u,\"fps\":%u,\"video_kbps\":%u,\"audio_kbps\":%u,\"audio_codec\":%u,"
            "\"full_screen\":%u,\"auto_reconnect\":%u,\"display_comments\":%u,\"include_mic\":%u,\"overlay_pos\":\"%s\","
            "\"multistream\":%u,\"enable_twitch\":%u,\"enable_youtube\":%u,\"enable_facebook\":%u,\"enable_tiktok\":%u,\"enable_kick\":%u,\"enable_custom\":%u,"
            "\"custom_dests\":%s,"
            "\"twitch_auth\":{\"state\":\"%s\",\"user_code\":\"%s\",\"verification_uri\":\"%s\","
            "\"login\":\"%s\",\"error\":\"%s\",\"client_id\":\"%s\"},"
            "\"youtube_auth\":{\"state\":\"%s\",\"user_code\":\"%s\",\"verification_uri\":\"%s\","
            "\"channel\":\"%s\",\"broadcast_id\":\"%s\",\"error\":\"%s\",\"has_default_client\":%d},"
            "\"facebook_auth\":{\"state\":\"%s\",\"user_code\":\"%s\",\"verification_uri\":\"%s\","
            "\"page_name\":\"%s\",\"error\":\"%s\",\"has_default_app\":%d},"
            "\"targets\":%s}",
            BNG_VERSION_FULL, ip, bng_state_name(st.state),
            (unsigned long long)st.uptime_sec,
            (unsigned long long)st.video_frames,
            (unsigned long long)st.audio_frames,
            (unsigned long long)st.bytes_sent,
            st.cur_fps, st.cur_kbps, st.audio_active, st.viewer_count,
            e_err, h_act, h_tw, h_yt, h_fb, h_tt, h_kk, h_cu,
            e_pre, e_url, e_tw, e_yt, e_fb, e_tt, e_kk, e_cu,
            st.cfg.width, st.cfg.height,
            st.cfg.fps, st.cfg.video_kbps, st.cfg.audio_kbps, st.cfg.audio_codec,
            st.cfg.full_screen, st.cfg.auto_reconnect, st.cfg.display_comments, st.cfg.include_mic, st.cfg.overlay_pos,
            st.cfg.multistream, st.cfg.enable_twitch, st.cfg.enable_youtube, st.cfg.enable_facebook, st.cfg.enable_tiktok, st.cfg.enable_kick, st.cfg.enable_custom,
            cjson,
            ta.state, e_tcode, e_turi, e_tlog, e_terr, e_cid,
            ya.state, e_ycode, e_yuri, e_ych, e_ybid, e_yerr, yt_has_def,
            fa.state, e_fcode, e_furi, e_fpg, e_ferr, fb_has_def,
            tjson);
        send_http(fd, 200, "OK", "application/json", out, (size_t)n);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/config") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        bng_config_t nc = st.cfg;
        vault_zero(&st.cfg.keys);
        int preserve = 1;
        if (body) {
            char clear_k[32] = {0};
            if (jstr(body, "clear_key", clear_k, sizeof(clear_k)) == 0 && clear_k[0]) {
                if (strcmp(clear_k, "twitch") == 0)        nc.keys.twitch_key[0] = '\0';
                else if (strcmp(clear_k, "youtube") == 0)  nc.keys.youtube_key[0] = '\0';
                else if (strcmp(clear_k, "facebook") == 0) nc.keys.facebook_key[0] = '\0';
                else if (strcmp(clear_k, "tiktok") == 0)   nc.keys.tiktok_key[0] = '\0';
                else if (strcmp(clear_k, "kick") == 0)     nc.keys.kick_key[0] = '\0';
                else if (strcmp(clear_k, "custom") == 0)   nc.keys.custom_key[0] = '\0';
                preserve = 0;
            }
            jstr(body, "preset", nc.preset, sizeof(nc.preset));
            char rtmp_u[512] = {0};
            if (jstr(body, "rtmp_url", rtmp_u, sizeof(rtmp_u)) == 0) {
                if (strcmp(nc.preset, "twitch") == 0)
                    snprintf(nc.twitch_url, sizeof(nc.twitch_url), "%s", rtmp_u);
                else if (strcmp(nc.preset, "youtube") == 0)
                    snprintf(nc.youtube_url, sizeof(nc.youtube_url), "%s", rtmp_u);
                else
                    snprintf(nc.custom_url, sizeof(nc.custom_url), "%s", rtmp_u);
            }
            jstr(body, "twitch_url", nc.twitch_url, sizeof(nc.twitch_url));
            jstr(body, "youtube_url", nc.youtube_url, sizeof(nc.youtube_url));
            jstr(body, "facebook_url", nc.facebook_url, sizeof(nc.facebook_url));
            jstr(body, "tiktok_url", nc.tiktok_url, sizeof(nc.tiktok_url));
            jstr(body, "kick_url", nc.kick_url, sizeof(nc.kick_url));
            jstr(body, "custom_url", nc.custom_url, sizeof(nc.custom_url));

            char sk[256] = {0};
            if (jstr(body, "stream_key", sk, sizeof(sk)) == 0 && sk[0]) {
                if (strcmp(nc.preset, "twitch") == 0)
                    snprintf(nc.keys.twitch_key, sizeof(nc.keys.twitch_key), "%s", sk);
                else if (strcmp(nc.preset, "youtube") == 0)
                    snprintf(nc.keys.youtube_key, sizeof(nc.keys.youtube_key), "%s", sk);
                else
                    snprintf(nc.keys.custom_key, sizeof(nc.keys.custom_key), "%s", sk);
            }
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "twitch_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.twitch_key, sizeof(nc.keys.twitch_key), "%s", sk);
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "youtube_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.youtube_key, sizeof(nc.keys.youtube_key), "%s", sk);
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "facebook_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.facebook_key, sizeof(nc.keys.facebook_key), "%s", sk);
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "tiktok_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.tiktok_key, sizeof(nc.keys.tiktok_key), "%s", sk);
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "kick_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.kick_key, sizeof(nc.keys.kick_key), "%s", sk);
            memset(sk, 0, sizeof(sk));
            if (jstr(body, "custom_key", sk, sizeof(sk)) == 0 && sk[0])
                snprintf(nc.keys.custom_key, sizeof(nc.keys.custom_key), "%s", sk);
            memset(sk, 0, sizeof(sk));

            ju32(body, "height", &nc.height);
            ju32(body, "fps", &nc.fps);
            ju32(body, "video_kbps", &nc.video_kbps);
            ju32(body, "audio_kbps", &nc.audio_kbps);
            ju32(body, "audio_codec", &nc.audio_codec);
            ju32(body, "full_screen", &nc.full_screen);
            ju32(body, "auto_reconnect", &nc.auto_reconnect);
            ju32(body, "display_comments", &nc.display_comments);
            ju32(body, "include_mic", &nc.include_mic);
            jstr(body, "overlay_pos", nc.overlay_pos, sizeof(nc.overlay_pos));
            ju32(body, "multistream", &nc.multistream);
            ju32(body, "enable_twitch", &nc.enable_twitch);
            ju32(body, "enable_youtube", &nc.enable_youtube);
            ju32(body, "enable_facebook", &nc.enable_facebook);
            ju32(body, "enable_tiktok", &nc.enable_tiktok);
            ju32(body, "enable_kick", &nc.enable_kick);
            ju32(body, "enable_custom", &nc.enable_custom);
            uint32_t recalc = 0;
            if (ju32(body, "recalc", &recalc) == 0 && recalc) {
                bng_config_recalc_multistream(&nc);
            }
        }
        broadcast_update_config(&nc, preserve);
        vault_zero(&nc.keys);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/custom/save") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        bng_config_t nc = st.cfg;
        vault_zero(&st.cfg.keys);
        if (body) {
            uint32_t idx = nc.custom_count;
            ju32(body, "idx", &idx);
            if (idx >= nc.custom_count) {
                if (nc.custom_count >= BNG_MAX_CUSTOM_DESTS) {
                    vault_zero(&nc.keys);
                    send_http(fd, 400, "Bad Request", "application/json", "{\"ok\":false,\"error\":\"Max 4 custom destinations\"}", 48);
                    return;
                }
                idx = nc.custom_count++;
                memset(&nc.custom_dests[idx], 0, sizeof(nc.custom_dests[idx]));
                nc.keys.custom_keys[idx][0] = '\0';
            }
            jstr(body, "name", nc.custom_dests[idx].name, sizeof(nc.custom_dests[idx].name));
            jstr(body, "url", nc.custom_dests[idx].url, sizeof(nc.custom_dests[idx].url));
            ju32(body, "enabled", &nc.custom_dests[idx].enabled);
            char sk[256] = {0};
            if (jstr(body, "key", sk, sizeof(sk)) == 0 && sk[0]) {
                snprintf(nc.keys.custom_keys[idx], sizeof(nc.keys.custom_keys[idx]), "%s", sk);
            }
            memset(sk, 0, sizeof(sk));
            bng_config_recalc_multistream(&nc);
        }
        broadcast_update_config(&nc, 1);
        vault_zero(&nc.keys);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/custom/delete") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        bng_config_t nc = st.cfg;
        vault_zero(&st.cfg.keys);
        uint32_t idx = BNG_MAX_CUSTOM_DESTS;
        if (body && ju32(body, "idx", &idx) == 0 && idx < nc.custom_count) {
            for (uint32_t i = idx; i + 1 < nc.custom_count; i++) {
                nc.custom_dests[i] = nc.custom_dests[i + 1];
                memcpy(nc.keys.custom_keys[i], nc.keys.custom_keys[i + 1], sizeof(nc.keys.custom_keys[i]));
            }
            nc.custom_count--;
            memset(&nc.custom_dests[nc.custom_count], 0, sizeof(nc.custom_dests[nc.custom_count]));
            memset(nc.keys.custom_keys[nc.custom_count], 0, sizeof(nc.keys.custom_keys[nc.custom_count]));
            bng_config_recalc_multistream(&nc);
            broadcast_update_config(&nc, 0);
        }
        vault_zero(&nc.keys);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/custom/toggle") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        bng_config_t nc = st.cfg;
        vault_zero(&st.cfg.keys);
        uint32_t idx = BNG_MAX_CUSTOM_DESTS, en = 0;
        if (body && ju32(body, "idx", &idx) == 0 && idx < nc.custom_count) {
            ju32(body, "enabled", &en);
            nc.custom_dests[idx].enabled = en ? 1u : 0u;
            bng_config_recalc_multistream(&nc);
            broadcast_update_config(&nc, 1);
        }
        vault_zero(&nc.keys);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/notify") == 0) {
        if (body && body[0]) dng_notify("%.180s", body);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/twitch/auth") == 0) {
        char cid[64] = {0}, err[160] = {0};
        if (body) jstr(body, "client_id", cid, sizeof(cid));
        if (twitch_helix_start_device_auth(cid, err, sizeof(err)) == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/twitch/unlink") == 0) {
        twitch_helix_unlink();
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/youtube/auth") == 0) {
        char cid[160] = {0}, csec[128] = {0}, err[160] = {0};
        if (body) {
            jstr(body, "client_id", cid, sizeof(cid));
            jstr(body, "client_secret", csec, sizeof(csec));
        }
        int rc = youtube_api_start_device_auth(cid, csec, err, sizeof(err));
        memset(csec, 0, sizeof(csec));
        if (rc == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/youtube/unlink") == 0) {
        youtube_api_unlink();
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/facebook/auth") == 0) {
        char aid[64] = {0}, ctok[128] = {0}, err[160] = {0};
        if (body) {
            jstr(body, "app_id", aid, sizeof(aid));
            jstr(body, "client_token", ctok, sizeof(ctok));
        }
        int rc = facebook_api_start_device_auth(aid, ctok, err, sizeof(err));
        memset(ctok, 0, sizeof(ctok));
        if (rc == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/facebook/unlink") == 0) {
        facebook_api_unlink();
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/facebook/meta") == 0) {
        char title[256] = {0}, desc[512] = {0}, priv[24] = {0}, err[160] = {0};
        if (body) {
            jstr(body, "title", title, sizeof(title));
            jstr(body, "description", desc, sizeof(desc));
            jstr(body, "privacy", priv, sizeof(priv));
        }
        if (facebook_api_set_meta(title, desc, priv, err, sizeof(err)) == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/youtube/refresh_key") == 0) {
        char err[160] = {0};
        if (youtube_api_refresh_stream_key(err, sizeof(err)) == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/youtube/meta") == 0) {
        char title[256] = {0}, desc[512] = {0}, priv[24] = {0}, err[160] = {0};
        if (body) {
            jstr(body, "title", title, sizeof(title));
            jstr(body, "description", desc, sizeof(desc));
            jstr(body, "privacy", priv, sizeof(priv));
        }
        if (youtube_api_set_broadcast_meta(title, desc, priv, err, sizeof(err)) == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/title") == 0) {
        char prov[24] = {0}, title[256] = {0}, game[160] = {0}, desc[512] = {0}, priv[24] = {0}, err[160] = {0};
        if (body) {
            jstr(body, "provider", prov, sizeof(prov));
            jstr(body, "title", title, sizeof(title));
            jstr(body, "game", game, sizeof(game));
            jstr(body, "description", desc, sizeof(desc));
            jstr(body, "privacy", priv, sizeof(priv));
        }
        int rc = (strcmp(prov, "youtube") == 0)
            ? youtube_api_set_broadcast_meta(title, desc, priv, err, sizeof(err))
            : twitch_helix_set_channel_info(title, game, err, sizeof(err));
        if (rc == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[320], out[384];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/start") == 0) {
        char err[192] = {0};
        int rc = broadcast_start(err, sizeof(err));
        if (rc == 0) {
            send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
        } else {
            char e[384], out[448];
            json_escape_str(err, e, sizeof(e));
            int n = snprintf(out, sizeof(out), "{\"ok\":false,\"error\":\"%s\"}", e);
            send_http(fd, 400, "Bad Request", "application/json", out, (size_t)n);
        }
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/stop") == 0) {
        broadcast_stop();
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "POST") == 0 && strcmp(path, "/api/ui_debug") == 0) {
        if (body && body[0]) slog("[ui] %.512s\n", body);
        send_http(fd, 200, "OK", "application/json", "{\"ok\":true}", 11);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/overlay") == 0) {
        bng_status_t st;
        broadcast_get_status(&st);
        vault_zero(&st.cfg.keys);
        int is_live = (st.state == BNG_STATE_LIVE ||
                       st.state == BNG_STATE_CONNECTING ||
                       st.state == BNG_STATE_RECONNECTING);
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now_ms = (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)ts.tv_nsec / 1000000ULL;

        bng_chat_msg_t msgs[BNG_CHAT_MAX_MSGS];
        size_t cnt = chat_client_get_messages(msgs, BNG_CHAT_MAX_MSGS);

        char out[4096];
        int pos = snprintf(out, sizeof(out),
                           "{\"enabled\":%s,\"pos\":\"%s\",\"live\":%s,\"state\":\"%s\",\"viewers\":%d,\"messages\":[",
                           st.cfg.display_comments ? "true" : "false",
                           st.cfg.overlay_pos[0] ? st.cfg.overlay_pos : "bottomRight",
                           is_live ? "true" : "false",
                           bng_state_name(st.state),
                           st.viewer_count);
        int emitted = 0;
        /* Emit up to 5 most recent messages younger than 15 seconds */
        size_t start = 0;
        for (size_t i = cnt; i > 0; i--) {
            if (now_ms - msgs[i - 1].ts_ms > 15000ULL) break;
            start = i - 1;
            if (++emitted >= 5) break;
        }
        int first = 1;
        for (size_t i = start; i < cnt && emitted > 0; i++) {
            if (now_ms - msgs[i].ts_ms > 15000ULL) continue;
            char ea[128], et[512];
            json_escape_str(msgs[i].author, ea, sizeof(ea));
            json_escape_str(msgs[i].text, et, sizeof(et));
            int w = snprintf(out + pos, sizeof(out) - (size_t)pos,
                             "%s{\"id\":%llu,\"p\":\"%s\",\"a\":\"%s\",\"t\":\"%s\"}",
                             first ? "" : ",", (unsigned long long)msgs[i].id,
                             msgs[i].platform, ea, et);
            if (w > 0 && (size_t)(pos + w) < sizeof(out) - 4) { pos += w; first = 0; }
        }
        pos += snprintf(out + pos, sizeof(out) - (size_t)pos, "]}");
        send_http(fd, 200, "OK", "application/json", out, (size_t)pos);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/chat") == 0) {
        bng_chat_msg_t msgs[BNG_CHAT_MAX_MSGS];
        size_t cnt = chat_client_get_messages(msgs, BNG_CHAT_MAX_MSGS);
        size_t cap = cnt * 700 + 64;
        char *buf = malloc(cap);
        if (!buf) {
            send_http(fd, 500, "Internal Server Error", "application/json", "[]", 2);
            return;
        }
        size_t pos = 0;
        buf[pos++] = '[';
        for (size_t i = 0; i < cnt; i++) {
            char ea[128], et[512];
            json_escape_str(msgs[i].author, ea, sizeof(ea));
            json_escape_str(msgs[i].text, et, sizeof(et));
            int w = snprintf(buf + pos, cap - pos,
                             "%s{\"id\":%llu,\"p\":\"%s\",\"a\":\"%s\",\"t\":\"%s\"}",
                             i ? "," : "", (unsigned long long)msgs[i].id,
                             msgs[i].platform, ea, et);
            if (w > 0 && pos + (size_t)w < cap - 2) pos += (size_t)w;
        }
        buf[pos++] = ']';
        buf[pos] = '\0';
        send_http(fd, 200, "OK", "application/json", buf, pos);
        free(buf);
    } else if (strcmp(method, "GET") == 0 && strcmp(path, "/api/logs") == 0) {
        FILE *fp = fopen(BNG_LOG_PATH, "rb");
        if (!fp) {
            send_http(fd, 200, "OK", "text/plain", "(no logs yet)\n", 14);
            return;
        }
        fseek(fp, 0, SEEK_END);
        long sz = ftell(fp);
        long max_tail = 16384;
        if (sz > max_tail) fseek(fp, sz - max_tail, SEEK_SET);
        else fseek(fp, 0, SEEK_SET);
        char *buf = malloc((size_t)max_tail + 1);
        if (buf) {
            size_t n = fread(buf, 1, (size_t)max_tail, fp);
            send_http(fd, 200, "OK", "text/plain; charset=utf-8", buf, n);
            free(buf);
        }
        fclose(fp);
    } else {
        send_http(fd, 404, "Not Found", "text/plain", "Not Found", 9);
    }
}

static void *web_thread(void *arg) {
    (void)arg;
    while (!atomic_load(&g_web_stop)) {
        struct sockaddr_in cli;
        socklen_t clen = sizeof(cli);
        int cfd = accept(g_listen_fd, (struct sockaddr *)&cli, &clen);
        if (cfd < 0) {
            if (errno == EINTR) continue;
            if (atomic_load(&g_web_stop)) break;
            usleep(50000);
            continue;
        }
        handle_client(cfd);
        close(cfd);
    }
    return NULL;
}

int web_ui_start(uint16_t port) {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
#ifdef SO_NOSIGPIPE
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        slog("[web] bind(:%u) failed: errno=%d\n", port, errno);
        close(fd);
        return -1;
    }
    if (listen(fd, 8) < 0) {
        slog("[web] listen(:%u) failed: errno=%d\n", port, errno);
        close(fd);
        return -1;
    }

    g_listen_fd = fd;
    atomic_store(&g_web_stop, 0);
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 256u * 1024u);
    int pc = pthread_create(&g_web_thr, &attr, web_thread, NULL);
    pthread_attr_destroy(&attr);
    if (pc != 0) {
        close(fd);
        g_listen_fd = -1;
        return -1;
    }
    g_web_started = 1;
    slog("[web] control panel listening on port %u\n", port);
    return 0;
}

void web_ui_stop(void) {
    atomic_store(&g_web_stop, 1);
    if (g_listen_fd >= 0) {
        shutdown(g_listen_fd, SHUT_RDWR);
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    if (g_web_started) {
        pthread_join(g_web_thr, NULL);
        g_web_started = 0;
    }
}
