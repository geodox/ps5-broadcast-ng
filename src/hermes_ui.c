#include "hermes_ui.h"
#include "caves_embed.h"
#include "stream_log.h"

#include <ps5/kernel.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define SKIP_MAX    16u
#define CAVE_SZ     0x10000u
#define PRE_CC_OFF  0x1000u
#define PRE_OV_OFF  0xa000u

/* Context offsets matching caves/hermes_cave.c */
#define CTX_MAGIC       0x000u
#define CTX_ORIG_EVAL   0x008u
#define CTX_BUF_VT      0x030u
#define CTX_CTRL        0x050u
#define CTX_PRE_BUF     0x068u
#define CTX_PRE_SZ      0x070u
#define CTX_PRE_SH      0x080u
#define CTX_URL_STR     0x090u
#define CTX_REQ_STATUS  0x0a8u
#define CTX_REQ_SRC_PTR 0x0b0u
#define CTX_REQ_SRC_SZ  0x0b8u
#define CTX_CC_MATCHED  0x0c0u
#define CTX_CC_HASH     0x0c8u
#define CTX_SKIP_COUNT  0x0e0u
#define CTX_SKIP_HASHES 0x0e8u
#define CTX_OV_MATCHED  0x230u
#define CTX_OV_HASH     0x238u
#define CTX_OV_BUF      0x250u
#define CTX_OV_SZ       0x258u
#define CTX_OV_SH       0x268u

static uintptr_t g_cave_addr = 0;
static int       g_was_fresh = 0;

void hermes_ui_reset(void) {
    g_cave_addr = 0;
    g_was_fresh = 0;
}

int hermes_ui_was_fresh(void) {
    return g_was_fresh;
}

/* Firmware-independent masked signatures for libhermes-0.11.sprx */
static const uint8_t SIG_EVAL_P[28] = {
    0x55,0x48,0x89,0xe5,0x41,0x56,0x53,0x48,0x83,0xec,0x20,0x4c,0x8b,0x35,
    0x00,0x00,0x00,0x00,0x48,0x89,0xfb,0x49,0x89,0xc8,0xc5,0xf8,0x57,0xc0
};
static const uint8_t SIG_EVAL_M[28] = {
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,1,1,1,1,1,1,1,1,1,1
};
static const uint8_t SIG_PREP_P[31] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,0x48,0x83,0xec,0x48,
    0x4c,0x8b,0x25,0x00,0x00,0x00,0x00,0xc5,0xf8,0x57,0xc0,0x49,0x89,0xce
};
static const uint8_t SIG_PREP_M[31] = {
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,1,1,1,1,1,1,1
};
static const uint8_t SIG_EPREP_P[30] = {
    0x55,0x48,0x89,0xe5,0x41,0x57,0x41,0x56,0x41,0x55,0x41,0x54,0x53,
    0x48,0x81,0xec,0xa8,0x01,0x00,0x00,0x48,0x8b,0x05,0x00,0x00,0x00,0x00,0x49,0x89,0xf6
};
static const uint8_t SIG_EPREP_M[30] = {
    1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,0,0,0,0,1,1,1
};

/* Pure-JS Webpack require.s interceptor prelude for Control Center (Broadcast-FC).
 * Keeps 100% of PS5's native Broadcast UI (ServiceSelection, BroadcastSetup,
 * BroadcastPreferences, OnAir, ConfirmStop) intact and hooks only the PSN/game
 * prohibition gates, ThirdPartyAccount, Restriction, ShareComponent, Service classes,
 * Broadcast native bridge, and Debug->Custom RTMP label. */
static const char PRELUDE_CC[] =
"(function(){"
"if(globalThis.__bngCC)return;globalThis.__bngCC=1;"
"var API='http://127.0.0.1:8090/api/';"
"var TW='twitch',YT='youtube',DBG='debug',PERMIT='Permitted';"
"var FAKE_TID='PPSA00000',DBG_LABEL='Custom RTMP',KEEP_CC_OPEN=false;"
"var QMAP={best_2k60:[1080,60,6000],best_2k30:[1080,30,4500],best_hd60:[720,60,4500],best_hd2:[720,30,3500],"
"  best_qhd30:[1440,30,9000],best_qhd60:[1440,60,12000],best_4k30:[2160,30,15000],best_4k60:[2160,60,20000]};"
"var VQ_EXTRA=["
"  {v:'best_qhd30',tid:'function-control-broadcast-preferences-overlay-video-quality-2560x1440-30fps',lbl:'2560 \\u00d7 1440 at 30 fps'},"
"  {v:'best_qhd60',tid:'function-control-broadcast-preferences-overlay-video-quality-2560x1440-60fps',lbl:'2560 \\u00d7 1440 at 60 fps'},"
"  {v:'best_4k30', tid:'function-control-broadcast-preferences-overlay-video-quality-3840x2160-30fps',lbl:'3840 \\u00d7 2160 at 30 fps'},"
"  {v:'best_4k60', tid:'function-control-broadcast-preferences-overlay-video-quality-3840x2160-60fps',lbl:'3840 \\u00d7 2160 at 60 fps'}"
"];"
"var BC=null,L={},R=null,RN=null,SW_ROW=null,svcLogged=0,kdLogged=0,vqLogged=0,focusedSvc=null,live={status:'offair',uid:null,t0:0,url:''},tick=null,syncedCfg=0;"
"var STORE={title:'',serviceProvider:DBG,privacyWarning:'true',quality:'best_2k60',streamingMode:'game',"
"  micMute:'false',displayCamera:'false',displayComments:'true',displayActivity:'true',"
"  commentsPosition:'topRight',includePartyAudio:'false'};"
"function own(o,k){return Object.prototype.hasOwnProperty.call(o,k);}"
"function dbg(msg){try{fetch(API+'ui_debug',{method:'POST',body:String(msg)}).catch(function(){});}catch(e){}}"
"function setFn(o,k,fn){try{Object.defineProperty(o,k,{value:fn,writable:true,configurable:true,enumerable:true});}catch(e){try{o[k]=fn;}catch(e2){}}}"
"function postApi(p,body){"
"  var o={method:'POST'};"
"  if(body){o.headers={'Content-Type':'application/json'};o.body=JSON.stringify(body);}"
"  return fetch(API+p,o).then(function(r){return r.json().catch(function(){return {};});});"
"}"
"function emit(ev,p){var a=L[ev];if(a)a.slice().forEach(function(cb){try{cb(p);}catch(e){}});}"
"function setStatus(ns,prevOverride){"
"  var ps=live.status;if(ps===ns)return;live.status=ns;"
"  if(BC)emit(BC.eventStateChanged,{status:ns,prevStatus:prevOverride||ps});"
"  if(ns==='onair'){"
"    if(!live.t0)live.t0=Date.now();"
"    clearInterval(tick);"
"    tick=setInterval(function(){"
"      var vc=(globalThis.__bngSt&&globalThis.__bngSt.viewer_count)||0;"
"      if(BC)emit(BC.eventProgramInfoUpdated,{elapsedTime:Math.floor((Date.now()-live.t0)/1000),viewers:vc});"
"    },1000);"
"  }else if(ns==='offair'){clearInterval(tick);tick=null;live.t0=0;}"
"}"
"function pollSt(){"
"  fetch(API+'status').then(function(r){return r.json();}).then(function(j){"
"    if(!j||!j.state)return;"
"    globalThis.__bngSt=j;"
"    if(j.custom_url||j.rtmp_url)live.url=j.custom_url||j.rtmp_url;"
"    if(!syncedCfg){"
"      syncedCfg=1;"
"      if(j.preset==='twitch')STORE.serviceProvider=TW;"
"      else if(j.preset==='youtube')STORE.serviceProvider=YT;"
"      else STORE.serviceProvider=DBG;"
"      if(j.height>=2160)STORE.quality=(j.fps>=60)?'best_4k60':'best_4k30';"
"      else if(j.height>=1440)STORE.quality=(j.fps>=60)?'best_qhd60':'best_qhd30';"
"      else if(j.height<=720)STORE.quality=(j.fps>=60)?'best_hd60':'best_hd2';"
"      else STORE.quality=(j.fps>=60)?'best_2k60':'best_2k30';"
"    }"
"    var want=(j.state==='LIVE')?'onair':((j.state==='CONNECTING'||j.state==='RECONNECTING')?'preparing':'offair');"
"    if(want==='onair'&&j.uptime_sec>0&&!live.t0)live.t0=Date.now()-j.uptime_sec*1000;"
"    if(live.status!==want&&live.status!=='stopping')setStatus(want);"
"  }).catch(function(){});"
"}"
"pollSt();setInterval(pollSt,2000);"
"function overrideProp(k){"
"  switch(k){"
"    case 'permitBroadcast':return 'true';"
"    case 'providerList':{"
"      var st=globalThis.__bngSt||{},pl=[];"
"      var hasFb=!!(st.has_facebook_key||(st.facebook_auth&&st.facebook_auth.state==='linked'));"
"      var hasTt=!!(st.tiktok_url&&st.has_tiktok_key);"
"      var hasKk=!!(st.kick_url&&st.has_kick_key);"
"      if(st.has_twitch_key)pl.push({provider:TW,reason:PERMIT});"
"      if(st.has_youtube_key)pl.push({provider:YT,reason:PERMIT});"
"      if(hasFb||hasTt||hasKk||(st.custom_dests&&st.custom_dests.length>0))pl.push({provider:DBG,reason:PERMIT});"
"      if(!pl.length)pl=[{provider:TW,reason:PERMIT},{provider:YT,reason:PERMIT},{provider:DBG,reason:PERMIT}];"
"      return JSON.stringify(pl);"
"    }"
"    case 'privacyWarning':return 'true';"
"    case 'debugBroadcastMode':return '0';"
"    case 'debugBroadcastUrl':return live.url||'rtmp:// (configure on :8090)';"
"    case 'isCameraConnected':case 'switchMicMute':return 'false';"
"    case 'streamingMode':return live.status==='onair'?'game':undefined;"
"    case 'quality':return (STORE.quality&&STORE.quality.indexOf('qhd')>=0||STORE.quality.indexOf('4k')>=0)?STORE.quality:undefined;"
"    case 'broadcastingUserId':return (live.status!=='offair'&&live.uid)?live.uid:undefined;"
"  }"
"}"
"function mirrorProp(k,v){"
"  if(k==='quality'&&QMAP[v]){var q=QMAP[v];postApi('config',{height:q[0],fps:q[1],video_kbps:q[2]});}"
"  else if(k==='displayComments'||k==='display_comments'){postApi('config',{display_comments:(v===true||v==='true'||v===1)?1:0});}"
"  else if(k==='overlayPosition'||k==='overlay_position'){"
"    var pm={top_right:'topRight',top_left:'topLeft',bottom_right:'bottomRight',bottom_left:'bottomLeft',center_right:'bottomRight',center_left:'bottomLeft'};"
"    if(pm[v])postApi('config',{overlay_pos:pm[v]});"
"  }"
"  else if(k==='includePartyAudio'||k==='switchMicMute'){if(k==='switchMicMute')postApi('config',{include_mic:(v===false||v==='false'||v===0)?1:0});}"
"  else if(k==='serviceProvider'){"
"    var st=globalThis.__bngSt||{};"
"    if(!st.multistream){"
"      if(v===TW)postApi('config',{preset:'twitch',rtmp_url:'rtmp://live.twitch.tv/app'});"
"      else if(v===YT)postApi('config',{preset:'youtube',rtmp_url:'rtmps://a.rtmps.youtube.com/live2'});"
"      else if(st.enable_facebook||(focusedSvc&&focusedSvc.kind==='facebook'))postApi('config',{preset:'facebook'});"
"      else if(st.enable_tiktok||(focusedSvc&&focusedSvc.kind==='tiktok'))postApi('config',{preset:'tiktok'});"
"      else if(st.enable_kick||(focusedSvc&&focusedSvc.kind==='kick'))postApi('config',{preset:'kick'});"
"      else postApi('config',{preset:'custom'});"
"    }"
"  }"
"}"
"function hookBroadcast(B){"
"  if(B.__bng)return;B.__bng=1;BC=B;"
"  var oAdd=B.addEventListener,oRem=B.removeEventListener,oGet=B.getProperty,oSet=B.setProperty;"
"  B.addEventListener=function(ev,cb){"
"    var sub=oAdd?oAdd.call(B,ev,cb):null;"
"    (L[ev]=L[ev]||[]).push(cb);"
"    return {remove:function(){var a=L[ev],i=a?a.indexOf(cb):-1;if(i>=0)a.splice(i,1);if(sub&&sub.remove)sub.remove();}};"
"  };"
"  B.removeEventListener=function(ev,cb){"
"    var a=L[ev],i=a?a.indexOf(cb):-1;if(i>=0)a.splice(i,1);"
"    try{return oRem?oRem.call(B,ev,cb):undefined;}catch(e){}"
"  };"
"  B.getBroadcastStatus=function(){return Promise.resolve({status:live.status});};"
"  B.getProperty=function(k){"
"    var v=overrideProp(k);if(v!==undefined)return Promise.resolve(v);"
"    return Promise.resolve().then(function(){return oGet.call(B,k);})"
"      .then(function(r){return r==null?(STORE[k]!==undefined?STORE[k]:''):r;},"
"            function(){return STORE[k]!==undefined?STORE[k]:'';});"
"  };"
"  B.setProperty=function(k,v){"
"    STORE[k]=v;mirrorProp(k,v);"
"    return Promise.resolve().then(function(){return oSet.call(B,k,v);}).catch(function(){});"
"  };"
"  B.setup=function(p){"
"    p=p||{};if(p.userId!=null)live.uid=String(p.userId);"
"    var ttl=(p.detail&&p.detail.title)?String(p.detail.title):'';"
"    var desc=(p.detail&&p.detail.description)?String(p.detail.description):'';"
"    var game=(p.titleName&&typeof p.titleName==='string')?p.titleName:'';"
"    var priv=(typeof p.privacy==='string')?p.privacy.toLowerCase():'';"
"    if(ttl||game||desc){"
"      if(ttl)STORE.title=ttl;"
"      var st=globalThis.__bngSt||{};"
"      if(p.provider===DBG&&(st.enable_facebook||(st.facebook_auth&&st.facebook_auth.state==='linked'))){"
"        postApi('facebook/meta',{title:ttl,description:desc});"
"      }else{"
"        var prov=(p.provider===YT)?'youtube':'twitch';"
"        postApi('title',{provider:prov,title:ttl,game:game,description:desc,privacy:priv});"
"      }"
"    }"
"    dbg('BC.setup provider='+String(p.provider));"
"    setTimeout(function(){emit(B.eventBroadcastEvent,{eventType:'setup_streaming_finished',eventValue:0});},0);"
"    return Promise.resolve();"
"  };"
"  B.start=function(){"
"    dbg('BC.start');"
"    setStatus('preparing');"
"    return postApi('start').then(function(r){"
"      if(r&&r.ok===false)throw r;"
"      live.t0=Date.now();"
"      setStatus('onair',KEEP_CC_OPEN?'onair':undefined);"
"    }).catch(function(e){"
"      dbg('BC.start err='+(e&&(e.error||e.message)||'failed'));"
"      emit(B.eventBroadcastEvent,{eventType:'error_occurred',eventValue:2157973505});"
"      setStatus('offair');"
"    });"
"  };"
"  B.stop=function(){"
"    dbg('BC.stop');"
"    setStatus('stopping');"
"    function fin(){setStatus('offair');}"
"    return postApi('stop').then(fin,fin);"
"  };"
"  dbg('hooked Broadcast (2305)');"
"}"
"function hookHelpers(H){"
"  if(H.__bng)return;H.__bng=1;"
"  var oT=H.getPlayingBigAppTitleId,oA=H.getAccountInfo,oH=H.getServiceSelectionScreenHeight;"
"  setFn(H,'getConnectionStatusScene',function(){return null;});"
"  if(oH)setFn(H,'getServiceSelectionScreenHeight',function(){"
"    var h=oH.call(H),st=globalThis.__bngSt||{};"
"    var hasFb=!!(st.has_facebook_key||(st.facebook_auth&&st.facebook_auth.state==='linked'));"
"    var hasTt=!!(st.tiktok_url&&st.has_tiktok_key);"
"    var hasKk=!!(st.kick_url&&st.has_kick_key);"
"    var n=(st.has_twitch_key?1:0)+(st.has_youtube_key?1:0)+(hasFb?1:0)+(hasTt?1:0)+(hasKk?1:0)+((st.custom_dests&&st.custom_dests.length)||0);"
"    if(n===0)n=3;"
"    return (n>2&&h<360)?(h+(n-2)*98):h;"
"  });"
"  setFn(H,'getPlayingBigAppTitleId',function(u){"
"    return Promise.resolve().then(function(){return oT.call(H,u);}).catch(function(){return null;})"
"      .then(function(id){return id||FAKE_TID;});"
"  });"
"  setFn(H,'getApplicationInfo',function(){"
"    return Promise.resolve({categoryType:0,isPsNow:false,isDebugApp:false,isSuspended:false});"
"  });"
"  setFn(H,'getAccountInfo',function(u){"
"    return Promise.resolve().then(function(){return oA.call(H,u);}).catch(function(){return null;})"
"      .then(function(r){return r||{userId:u,countryCode:'US'};});"
"  });"
"  dbg('hooked Helpers (168)');"
"}"
"function hookThirdParty(T){"
"  if(T.__bng)return;T.__bng=1;"
"  T.getCountryConfig=function(){return Promise.resolve({error:null,maintenance:false,partners:[YT,TW]});};"
"  T.getLinkingStatus=function(u,pid){"
"    var st=globalThis.__bngSt||{};"
"    var linked=(pid===TW)?!!st.has_twitch_key:((pid===YT)?!!st.has_youtube_key:false);"
"    return Promise.resolve(linked);"
"  };"
"  T.getMetadata=function(u,pid){return Promise.resolve({partnerId:pid});};"
"  T.getPartnerToken=function(){return Promise.resolve({accessToken:'local',expiresIn:3600,expirationDate:new Date(Date.now()+3600000)});};"
"  dbg('hooked ThirdPartyAccount (279)');"
"}"
"function hookLinking(LP){"
"  if(!LP||LP.__bng)return;LP.__bng=1;"
"  ['openURL','openURLArg'].forEach(function(fnName){"
"    var orig=LP[fnName];if(typeof orig!=='function')return;"
"    var wrap=function(u){"
"      var urlStr=(typeof u==='string')?u:(u&&typeof u.url==='string'?u.url:'');"
"      if(urlStr&&urlStr.indexOf('accountlink')>=0){"
"        var svc=(urlStr.indexOf('twitch')>=0)?'Twitch':((urlStr.indexOf('youtube')>=0)?'YouTube':'Broadcast');"
"        var ip=(globalThis.__bngSt&&globalThis.__bngSt.local_ip)||'PS5';"
"        dbg('intercepted '+fnName+' accountlink for '+svc);"
"        try{fetch(API+'notify',{method:'POST',body:'Add your '+svc+' stream key at\\nhttp://'+ip+':8090'}).catch(function(){});}catch(e){}"
"        return Promise.resolve();"
"      }"
"      return orig.apply(this,arguments);"
"    };"
"    setFn(LP,fnName,wrap);"
"    var pr=Object.getPrototypeOf(LP);"
"    if(pr&&own(pr,fnName))setFn(pr,fnName,wrap);"
"  });"
"  dbg('hooked LinkingPS');"
"}"
"function hookRestriction(R){"
"  if(R.__bng)return;R.__bng=1;"
"  R.getRestriction=function(){return Promise.resolve({error:null,maintenance:false,restricted:null});};"
"  dbg('hooked Restriction (3583)');"
"}"
"function hookShare(S){"
"  if(S.__bng)return;S.__bng=1;"
"  var o=S.checkServiceAvailability;"
"  S.checkServiceAvailability=function(p){"
"    return (p&&p.feature==='liveStreaming')?Promise.resolve({providers:[TW,YT]}):o.apply(S,arguments);"
"  };"
"  dbg('hooked ShareComponent (990)');"
"}"
"function hookServiceClass(C){"
"  var P=C&&C.prototype;if(!P||P.__bng||!own(P,'setupBroadcast')||typeof P._setupBroadcast!=='function')return;"
"  var icon;try{icon=P.getServiceIconId();}catch(e){return;}"
"  var type=(icon==='broadcast')?DBG:((icon==='3rd_party_twitch')?TW:((icon==='3rd_party_youtube')?YT:null));"
"  if(!type)return;"
"  P.__bng=1;var base=Object.getPrototypeOf(P);"
"  P.setupBroadcast=function(uid,p){"
"    p=p||{};"
"    return this._setupBroadcast({provider:type,userId:uid,titleId:p.titleId,entryPoint:p.entryPoint,"
"      titleName:(p.titleName||''),privacy:p.privacy,detail:{title:p.title,description:p.description,tags:p.tags}});"
"  };"
"  if(own(P,'startBroadcast'))P.startBroadcast=base.startBroadcast;"
"  if(type===DBG){P.getServiceName=function(){return DBG_LABEL;};}"
"  else{"
"    P.accountCheck=function(){return Promise.resolve(true);};"
"    if(type===TW){"
"      P.getUserName=function(){var ta=globalThis.__bngSt&&globalThis.__bngSt.twitch_auth;return (ta&&ta.login)||'Stream Key';};"
"      P.getChannel=function(){this._twitchName=this.getUserName();return Promise.resolve(true);};"
"    }else{"
"      P.getUserName=function(){var ya=globalThis.__bngSt&&globalThis.__bngSt.youtube_auth;return (ya&&ya.channel)||'Live';};"
"      P.getChannel=function(){this._youtubeName=this.getUserName();return Promise.resolve(true);};"
"    }"
"  }"
"  dbg('hooked Service('+type+')');"
"}"
"function toggleDest(kind,idx,nv){"
"  var st=globalThis.__bngSt=globalThis.__bngSt||{};"
"  var curTw=!!st.enable_twitch;"
"  var curYt=!!st.enable_youtube;"
"  var curFb=!!st.enable_facebook;"
"  var curTt=!!st.enable_tiktok;"
"  var curKk=!!st.enable_kick;"
"  if(kind==='twitch'){curTw=!!nv;}"
"  else if(kind==='youtube'){curYt=!!nv;}"
"  else if(kind==='facebook'){curFb=!!nv;}"
"  else if(kind==='tiktok'){curTt=!!nv;}"
"  else if(kind==='kick'){curKk=!!nv;}"
"  st.enable_twitch=curTw?1:0;st.enable_youtube=curYt?1:0;st.enable_facebook=curFb?1:0;st.enable_tiktok=curTt?1:0;st.enable_kick=curKk?1:0;"
"  var cd=st.custom_dests||[];"
"  if(kind==='custom'&&cd[idx])cd[idx].enabled=nv?1:0;"
"  var tot=st.enable_twitch+st.enable_youtube+st.enable_facebook+st.enable_tiktok+st.enable_kick;"
"  for(var i=0;i<cd.length;i++)if(cd[i]&&cd[i].enabled)tot++;"
"  st.multistream=(tot>1)?1:0;"
"  var body={enable_twitch:st.enable_twitch,enable_youtube:st.enable_youtube,enable_facebook:st.enable_facebook,enable_tiktok:st.enable_tiktok,enable_kick:st.enable_kick,recalc:1};"
"  if(kind==='custom'){"
"    postApi('config',body)"
"      .then(function(){return postApi('custom/toggle',{idx:idx,enabled:nv?1:0});})"
"      .then(function(){pollSt();});"
"  }else{"
"    postApi('config',body).then(function(){pollSt();});"
"  }"
"}"
"function isSquareEv(e){"
"  if(!e)return false;"
"  var ne=e.nativeEvent||e;"
"  var k=ne.key||e.key,kc=ne.keyCode!=null?ne.keyCode:e.keyCode;"
"  if(kdLogged<2){kdLogged=2;dbg('keyDown k='+String(k)+' kc='+String(kc)+' neKeys='+Object.keys(ne).slice(0,8).join(','));}"
"  return k==='Square'||k==='SQUARE'||k==='square'||kc===17||kc===121||kc===103||kc===100;"
"}"
"function getSwRow(){"
"  if(SW_ROW)return SW_ROW;"
"  if(RN&&RN.MenuListItemPS&&RN.MenuListItemPS.Switch){SW_ROW=RN.MenuListItemPS.Switch;return SW_ROW;}"
"  if(kind==='kick'){"
"    return R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',left:16,width:42,height:42,borderRadius:4,backgroundColor:'#0b0e0f',borderWidth:1,borderColor:'rgba(83,252,24,0.35)',justifyContent:'center',alignItems:'center'}},"
"      R.createElement(RN.Text,{style:fs?{color:'#53fc18',fontSize:fs,fontWeight:'bold'}:{color:'#53fc18',fontWeight:'bold'}},'K'));"
"  }"
"  return null;"
"}"
"function makeBrandIcon(kind){"
"  if(!RN||!RN.View||!RN.Text)return null;"
"  var FS=RN.FontSizePS||{};"
"  var fs=FS.SizeLarge||FS.SizeMedium||FS.SizeSmall;"
"  if(kind==='facebook'){"
"    return R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',left:16,width:42,height:42,borderRadius:4,backgroundColor:'#1877f2',justifyContent:'center',alignItems:'center'}},"
"      R.createElement(RN.Text,{style:fs?{color:'#ffffff',fontSize:fs,fontWeight:'bold'}:{color:'#ffffff',fontWeight:'bold'}},'f'));"
"  }"
"  if(kind==='tiktok'){"
"    var base={position:'absolute',fontWeight:'bold'};"
"    if(fs)base.fontSize=fs;"
"    return R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',left:16,width:42,height:42,borderRadius:4,backgroundColor:'#09090b',borderWidth:1,borderColor:'rgba(255,255,255,0.2)',justifyContent:'center',alignItems:'center'}},"
"      R.createElement(RN.Text,{style:Object.assign({},base,{color:'#25f4ee',left:9,top:3})},'\\u266a'),"
"      R.createElement(RN.Text,{style:Object.assign({},base,{color:'#fe2c55',left:13,top:5})},'\\u266a'),"
"      R.createElement(RN.Text,{style:Object.assign({},base,{color:'#ffffff',left:11,top:4})},'\\u266a'));"
"  }"
"  if(kind==='kick'){"
"    return R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',left:16,width:42,height:42,borderRadius:4,backgroundColor:'#0b0e0f',borderWidth:1,borderColor:'rgba(83,252,24,0.35)',justifyContent:'center',alignItems:'center'}},"
"      R.createElement(RN.Text,{style:fs?{color:'#53fc18',fontSize:fs,fontWeight:'bold'}:{color:'#53fc18',fontWeight:'bold'}},'K'));"
"  }"
"  return null;"
"}"
"function BngSvcRow(pr){"
"  var st=R.useState(!!pr.initVal),val=st[0],setVal=st[1];"
"  try{"
"    var base=pr.btnProps||{};"
"    var oPress=base.onPress;"
"    if(!focusedSvc)focusedSvc={kind:pr.kind,idx:pr.idx,open:oPress,isOn:function(){return val;}};"
"    var leftP=Object.assign({},base,{"
"      __bngSvc:1,"
"      onFocus:function(){"
"        focusedSvc={kind:pr.kind,idx:pr.idx,open:oPress,isOn:function(){return val;}};"
"        if(typeof base.onFocus==='function')return base.onFocus.apply(this,arguments);"
"      },"
"      onPress:function(){"
"        var b=!val;"
"        setVal(b);"
"        focusedSvc={kind:pr.kind,idx:pr.idx,open:oPress,isOn:function(){return b;}};"
"        toggleDest(pr.kind,pr.idx,b);"
"      }"
"    });"
"    delete leftP.title;"
"    if(pr.labelOverride)leftP.label=pr.labelOverride;"
"    var btn=pr.jsx(pr.btnType,leftP);"
"    if(!RN||!RN.View||!RN.Switch)return btn;"
"    var brandIc=makeBrandIcon(pr.kind);"
"    var swWrap=R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',right:28}},"
"      R.createElement(RN.Switch,{value:val,disabled:false}));"
"    return brandIc"
"      ? R.createElement(RN.View,{style:{position:'relative',justifyContent:'center'}},btn,brandIc,swWrap)"
"      : R.createElement(RN.View,{style:{position:'relative',justifyContent:'center'}},btn,swWrap);"
"  }catch(e){dbg('BngSvcRow err='+e);return pr.jsx(pr.btnType,pr.btnProps);}"
"}"
"function svcInitVal(kind,idx){"
"  var st=globalThis.__bngSt||{};"
"  if(kind==='twitch')return !!st.enable_twitch;"
"  if(kind==='youtube')return !!st.enable_youtube;"
"  if(kind==='facebook')return !!st.enable_facebook;"
"  if(kind==='tiktok')return !!st.enable_tiktok;"
"  if(kind==='kick')return !!st.enable_kick;"
"  var cds=st.custom_dests||[];"
"  return !!(cds[idx]&&cds[idx].enabled);"
"}"
"function patchVqDropdown(p,origJsx){"
"  try{"
"    if(!vqLogged){vqLogged=1;dbg('vqDrop keys='+Object.keys(p).join(','));}"
"    var ak=['items','options','data','menuItems','list'].filter(function(k){return Array.isArray(p[k])&&p[k].length>0;})[0];"
"    if(ak){"
"      var arr=p[ak],tpl=arr[arr.length-1];"
"      if(tpl&&typeof tpl==='object'){"
"        var add=VQ_EXTRA.map(function(x){"
"          var it=Object.assign({},tpl);"
"          if('value' in it)it.value=x.v;"
"          if('id' in it)it.id=x.v;"
"          if('key' in it)it.key=x.v;"
"          if('testID' in it)it.testID=x.tid;"
"          if('label' in it)it.label=(typeof it.label==='object'&&it.label&&it.label.$$typeof&&RN&&RN.Text)?R.createElement(RN.Text,{style:it.label.props&&it.label.props.style},x.lbl):x.lbl;"
"          if('title' in it)it.title=x.lbl;"
"          if('text' in it)it.text=x.lbl;"
"          return it;"
"        });"
"        var np=Object.assign({},p,{__bngVq:1});np[ak]=arr.concat(add);return np;"
"      }"
"    }"
"    if(Array.isArray(p.children)){"
"      var tplEl=null;"
"      for(var i=0;i<p.children.length;i++){"
"        var c=p.children[i];"
"        if(c&&c.props&&c.props.testID&&c.props.testID.indexOf('video-quality-1920x1080-60fps')>=0){tplEl=c;break;}"
"      }"
"      if(tplEl){"
"        if(vqLogged<2){vqLogged=2;dbg('vqItem keys='+Object.keys(tplEl.props).join(','));}"
"        var extraEls=VQ_EXTRA.map(function(x){"
"          var cp=Object.assign({},tplEl.props,{testID:x.tid,label:x.lbl,value:x.v});"
"          if('title' in cp)cp.title=x.lbl;"
"          if('text' in cp)cp.text=x.lbl;"
"          if('children' in cp)cp.children=x.lbl;"
"          return origJsx(tplEl.type,cp,x.v);"
"        });"
"        return Object.assign({},p,{__bngVq:1,children:p.children.concat(extraEls)});"
"      }"
"    }"
"  }catch(e){dbg('patchVq err='+e);}"
"  if(kind==='kick'){"
"    return R.createElement(RN.View,{pointerEvents:'none',style:{position:'absolute',left:16,width:42,height:42,borderRadius:4,backgroundColor:'#0b0e0f',borderWidth:1,borderColor:'rgba(83,252,24,0.35)',justifyContent:'center',alignItems:'center'}},"
"      R.createElement(RN.Text,{style:fs?{color:'#53fc18',fontSize:fs,fontWeight:'bold'}:{color:'#53fc18',fontWeight:'bold'}},'K'));"
"  }"
"  return null;"
"}"
"function hookJsx(J){"
"  if(J.__bng)return;J.__bng=1;"
"  var origJsx=J.jsx;"
"  ['jsx','jsxs'].forEach(function(k){"
"    var o=J[k];if(typeof o!=='function')return;"
"    J[k]=function(t,p){"
"      if(p&&!p.__bngVq&&(p.testID==='function-control-broadcast-preferences-overlay-video-quality-dropdown'||"
"        (Array.isArray(p.children)&&p.children.some(function(c){return c&&c.props&&c.props.testID==='function-control-broadcast-preferences-overlay-video-quality-1920x1080-60fps';})))){ "
"        var vp=patchVqDropdown(p,origJsx);"
"        if(vp){var av=[].slice.call(arguments);av[1]=vp;return o.apply(this,av);}"
"      }"
"      if(p&&!p.__bngKd&&(p.testID==='function-control-broadcast-keydown-view'||typeof p.onBackKeyDown==='function')){"
"        if(kdLogged<1){kdLogged=1;dbg('kdView keys='+Object.keys(p).join(','));}"
"        var oKd=p.onKeyDown,oSq=p.onSquareKeyDown;"
"        var a0=[].slice.call(arguments);"
"        a0[1]=Object.assign({},p,{__bngKd:1,"
"          onSquareKeyDown:function(){"
"            dbg('onSquareKeyDown fired');"
"            if(focusedSvc&&focusedSvc.isOn&&focusedSvc.isOn()&&typeof focusedSvc.open==='function'){focusedSvc.open();return;}"
"            if(typeof oSq==='function')return oSq.apply(this,arguments);"
"          },"
"          onKeyDown:function(e){"
"            if(isSquareEv(e)&&focusedSvc&&focusedSvc.isOn&&focusedSvc.isOn()&&typeof focusedSvc.open==='function'){focusedSvc.open();return;}"
"            if(typeof oKd==='function')return oKd.apply(this,arguments);"
"          }"
"        });"
"        return o.apply(this,a0);"
"      }"
"      if(p&&p.testID==='function-control-broadcast-preferences-comments-switch'&&!SW_ROW){SW_ROW=t;dbg('captured SW_ROW from prefs='+(t&&(t.displayName||t.name)||typeof t));}"
"      if(p&&!p.__bngSvc&&R&&("
"        p.testID==='function-control-broadcast-twitch-button'||"
"        p.testID==='function-control-broadcast-youtube-button'||"
"        p.testID==='function-control-broadcast-debug-button')){"
"        if(!svcLogged){svcLogged=1;dbg('svcBtn keys='+Object.keys(p).join(','));}"
"        var kind=(p.testID.indexOf('twitch')>=0)?'twitch':((p.testID.indexOf('youtube')>=0)?'youtube':'custom');"
"        var st=globalThis.__bngSt||{};"
"        var cds=st.custom_dests||[];"
"        var hasFb=!!(st.has_facebook_key||(st.facebook_auth&&st.facebook_auth.state==='linked'));"
"        var hasTt=!!(st.tiktok_url&&st.has_tiktok_key);"
"        var hasKk=!!(st.kick_url&&st.has_kick_key);"
"        if(kind==='custom'&&(hasFb||hasTt||hasKk||cds.length>1)){"
"          var rows=[];"
"          if(hasFb){"
"            var fp=Object.assign({},p,{testID:'function-control-broadcast-facebook-button'});"
"            rows.push(origJsx(BngSvcRow,{kind:'facebook',idx:0,initVal:svcInitVal('facebook',0),"
"              labelOverride:'Facebook Live',btnType:t,btnProps:fp,jsx:origJsx},'bng-fb'));"
"          }"
"          if(hasTt){"
"            var tp=Object.assign({},p,{testID:'function-control-broadcast-tiktok-button'});"
"            rows.push(origJsx(BngSvcRow,{kind:'tiktok',idx:0,initVal:svcInitVal('tiktok',0),"
"              labelOverride:'TikTok Live',btnType:t,btnProps:tp,jsx:origJsx},'bng-tt'));"
"          }"
"          if(hasKk){"
"            var kp=Object.assign({},p,{testID:'function-control-broadcast-kick-button'});"
"            rows.push(origJsx(BngSvcRow,{kind:'kick',idx:0,initVal:svcInitVal('kick',0),"
"              labelOverride:'Kick',btnType:t,btnProps:kp,jsx:origJsx},'bng-kk'));"
"          }"
"          for(var ci=0;ci<cds.length;ci++){"
"            var cp=Object.assign({},p,{testID:'function-control-broadcast-debug-button-'+ci});"
"            rows.push(origJsx(BngSvcRow,{kind:'custom',idx:ci,initVal:svcInitVal('custom',ci),"
"              labelOverride:(cds[ci].name||('Custom RTMP '+(ci+1))),btnType:t,btnProps:cp,jsx:origJsx},'bng-cu-'+ci));"
"          }"
"          if(rows.length===1)return rows[0];"
"          return (RN&&RN.View)?R.createElement(RN.View,null,rows):rows[0];"
"        }"
"        var lblOv=(kind==='custom')?((cds[0]&&cds[0].name)||DBG_LABEL):null;"
"        return origJsx(BngSvcRow,{kind:kind,idx:0,initVal:svcInitVal(kind,0),"
"          labelOverride:lblOv,btnType:t,btnProps:p,jsx:origJsx});"
"      }"
"      if(p&&Array.isArray(p.children)&&!p.__bngHint&&R&&RN&&RN.View&&RN.Text){"
"        var hasSvc=false;"
"        for(var hi=0;hi<p.children.length;hi++){"
"          var hc=p.children[hi];"
"          if(hc&&hc.type===BngSvcRow){hasSvc=true;break;}"
"        }"
"        if(hasSvc){"
"          var hint=null;"
"          if(RN.KeyGuidePS){"
"            hint=R.createElement(RN.View,{key:'bng-svc-hint',pointerEvents:'none',style:{position:'absolute',left:0,right:8,bottom:-74,alignItems:'flex-end'}},"
"              R.createElement(RN.KeyGuidePS,{autoHideBehavior:'none',square:'Configure',enter:'Toggle'}));"
"          }else{"
"            var FS=RN.FontSizePS||{};"
"            var hfs=FS.Size3XSmall||FS.Size2XSmall||FS.SizeSmall;"
"            var txtSt=hfs?{color:'rgba(255,255,255,0.65)',fontSize:hfs}:{color:'rgba(255,255,255,0.65)'};"
"            hint=R.createElement(RN.View,{key:'bng-svc-hint',style:{flexDirection:'row',alignItems:'center',justifyContent:'center',paddingTop:14,paddingBottom:4}},"
"              R.createElement(RN.Text,{style:txtSt},'[Square] Configure   \\u00b7   [X] Toggle'));"
"          }"
"          var a2=[].slice.call(arguments);"
"          a2[1]=Object.assign({},p,{__bngHint:1,children:p.children.concat([hint])});"
"          return o.apply(this,a2);"
"        }"
"      }"
"      return o.apply(this,arguments);"
"    };"
"  });"
"}"
"function inspectObj(x){"
"  if(!x||(typeof x!=='object'&&typeof x!=='function'))return;"
"  if(typeof x==='function'){hookServiceClass(x);}"
"  if(typeof x.useState==='function'&&typeof x.createElement==='function'&&!R)R=x;"
"  if(x.MenuListItemPS&&x.MenuListItemPS.Switch&&!SW_ROW){SW_ROW=x.MenuListItemPS.Switch;dbg('captured RN.MenuListItemPS.Switch');}"
"  if(x.View&&x.Text&&!RN)RN=x;"
"  if(typeof x.getProperty==='function'&&typeof x.setup==='function'&&('eventStateChanged' in x))hookBroadcast(x);"
"  if(typeof x.getConnectionStatusScene==='function'&&typeof x.getPlayingBigAppTitleId==='function'&&typeof x.getApplicationInfo==='function'&&typeof x.getAccountInfo==='function')hookHelpers(x);"
"  if(typeof x.getCountryConfig==='function'&&typeof x.getLinkingStatus==='function'&&typeof x.getMetadata==='function'&&typeof x.getThirdPartyArray==='function')hookThirdParty(x);"
"  if(typeof x.getRestriction==='function')hookRestriction(x);"
"  if(typeof x.checkServiceAvailability==='function'&&typeof x.getAvailableServices==='function')hookShare(x);"
"  if(typeof x.jsx==='function'&&typeof x.jsxs==='function'&&('Fragment' in x))hookJsx(x);"
"  if(x.LinkingPS&&typeof x.LinkingPS.openURL==='function')hookLinking(x.LinkingPS);"
"}"
"function inspectExports(ex){"
"  if(!ex||(typeof ex!=='object'&&typeof ex!=='function'))return;"
"  inspectObj(ex);"
"  try{if(ex['default'])inspectObj(ex['default']);}catch(e){}"
"  try{if(ex.Broadcast)inspectObj(ex.Broadcast);}catch(e){}"
"  try{if(ex.ShareComponent)inspectObj(ex.ShareComponent);}catch(e){}"
"}"
"function hookReq(req){"
"  try{"
"    var M=req.m;"
"    if(M){"
"      for(var id in M){"
"        (function(orig){"
"          if(typeof orig!=='function')return;"
"          M[id]=function(mod,exp,r){"
"            var wr=function(depId){"
"              var dep=r(depId);"
"              try{inspectExports(dep);}catch(e){}"
"              return dep;"
"            };"
"            for(var k in r)wr[k]=r[k];"
"            orig.call(this,mod,exp,wr);"
"            try{inspectExports(mod&&mod.exports);}catch(e){}"
"          };"
"        })(M[id]);"
"      }"
"    }"
"    setTimeout(function(){"
"      try{var C=req.c||{};for(var k in C){if(C[k]&&C[k].exports)inspectExports(C[k].exports);}}catch(e){}"
"    },200);"
"  }catch(e){}"
"}"
"try{"
"  var prevDesc=Object.getOwnPropertyDescriptor(Function.prototype,'s');"
"  Object.defineProperty(Function.prototype,'s',{"
"    configurable:true,"
"    get:function(){return prevDesc&&prevDesc.get?prevDesc.get.call(this):undefined;},"
"    set:function(v){"
"      if(prevDesc&&prevDesc.set){try{prevDesc.set.call(this,v);}catch(e){}}"
"      else{Object.defineProperty(this,'s',{value:v,writable:true,enumerable:true,configurable:true});}"
"      if(typeof this==='function'&&this.m&&this.c&&!globalThis.__bngReq){"
"        globalThis.__bngReq=this;"
"        hookReq(this);"
"      }"
"    }"
"  });"
"}catch(e){}"
"})();";

/* Pure-JS Live Chat Overlay prelude injected into NPXS40297 (rnps-social-interaction-overlay).
 * Wraps AppRegistry.registerComponent via Webpack interception (zero HBC patching, coexists
 * cleanly with ps5-discord-ng's Voice Overlay in any load order).
 */
static const char PRELUDE_OV[] =
"(function(){"
"if(globalThis.__bngOV)return;globalThis.__bngOV=1;"
"var API='http://127.0.0.1:8090/api/';"
"var R=null,J=null,RN=null,AR=null,mounted=0;"
"function dbg(m){try{fetch(API+'ui_debug',{method:'POST',body:'[ov] '+String(m)}).catch(function(){});}catch(e){}}"
"function makeOverlay(){"
"  if(!R||!J||!RN||!RN.View||!RN.Text)return null;"
"  var View=RN.View,Text=RN.Text,IconPS=RN.IconPS,Anim=RN.Animated,NM=RN.NativeModules;"
"  var FS=RN.FontSizePS||{};"
"  var fsVals=Object.keys(FS).map(function(k){return FS[k];}).filter(function(v){return typeof v==='number';}).sort(function(a,b){return a-b;});"
"  function pickFs(w){if(!fsVals.length)return undefined;var b=fsVals[0],bd=Math.abs(b-w);for(var i=1;i<fsVals.length;i++){var d=Math.abs(fsVals[i]-w);if(d<bd){b=fsVals[i];bd=d;}}return b;}"
"  var fsSm=pickFs(14),fsMd=pickFs(16);"
"  var NA=NM&&(NM.VshNMApplicationShellUINativeAppModule||NM.VshNMApplicationNativeAppModule);"
"  var AView=(Anim&&Anim.View&&Anim.Value&&Anim.timing)?Anim.View:null;"
"  function posStyle(pos,topVal){"
"    var s={position:'absolute',flexDirection:'column'};"
"    if(pos==='topLeft'){s.top=topVal;s.left=40;s.alignItems='flex-start';}"
"    else if(pos==='bottomLeft'){s.bottom=40;s.left=40;s.alignItems='flex-start';}"
"    else if(pos==='topRight'){s.top=topVal;s.right=40;s.alignItems='flex-end';}"
"    else{s.bottom=40;s.right=40;s.alignItems='flex-end';}"
"    return s;"
"  }"
"  return function BngChatOverlay(){"
"    try{"
"      var st=R.useState(null),cfg=st[0],setCfg=st[1];"
"      var fg=R.useState(false),inGame=fg[0],setInGame=fg[1];"
"      var wantTop=inGame?40:128;"
"      var yRef=R.useRef?R.useRef(null):null;"
"      if(yRef&&!yRef.current&&AView)yRef.current=new Anim.Value(wantTop);"
"      R.useEffect(function(){"
"        if(yRef&&yRef.current&&AView)Anim.timing(yRef.current,{toValue:wantTop,duration:280,useNativeDriver:false}).start();"
"      },[wantTop]);"
"      R.useEffect(function(){"
"        if(!NA||typeof NA.GetRunningAppList!=='function')return;"
"        var alive=true;"
"        function chk(){NA.GetRunningAppList().then(function(list){if(!alive||!list)return;var f=false;for(var k in list){var a=list[k];if(a&&a.isFocused&&!a.suspended){f=true;break;}}setInGame(f);}).catch(function(){});}"
"        chk();var t=setInterval(chk,600);return function(){alive=false;clearInterval(t);};"
"      },[]);"
"      R.useEffect(function(){"
"        dbg('BngChatOverlay mounted!');"
"        var alive=true;"
"        function poll(){fetch(API+'overlay').then(function(r){return r.json();}).then(function(j){if(alive&&j)setCfg(j);}).catch(function(){});}"
"        poll();var t=setInterval(poll,1000);return function(){alive=false;clearInterval(t);};"
"      },[]);"
"      if(!cfg||!cfg.live)return null;"
"      var pos=cfg.pos||'bottomRight';"
"      var isBottom=(pos==='bottomLeft'||pos==='bottomRight');"
"      var vc=(typeof cfg.viewers==='number')?cfg.viewers:0;"
"      var conn=(cfg.state==='CONNECTING'||cfg.state==='RECONNECTING');"
"      var lbl=conn?'LIVE...':('LIVE'+(vc>0?' \\u00b7 '+vc:''));"
"      var pill=J.jsx(View,{"
"        style:{flexDirection:'row',alignItems:'center',backgroundColor:'rgba(17,18,20,0.84)',"
"               borderRadius:14,paddingHorizontal:10,paddingVertical:5,marginBottom:8,"
"               borderWidth:1,borderColor:conn?'rgba(240,178,50,0.6)':'rgba(242,63,66,0.75)'},"
"        children:["
"          IconPS?J.jsx(IconPS,{iconId:'broadcast_live',style:{width:16,height:16,marginRight:6,tintColor:conn?'#f0b232':'#f23f42'}},'d')"
"                :J.jsx(View,{style:{width:8,height:8,borderRadius:4,backgroundColor:conn?'#f0b232':'#f23f42',marginRight:6}},'d'),"
"          J.jsx(Text,{style:{color:'#fff',fontSize:fsSm},children:lbl},'l')"
"        ]"
"      },'bng_pill');"
"      var cards=[];"
"      if(cfg.enabled&&cfg.messages&&cfg.messages.length){"
"        for(var i=0;i<cfg.messages.length;i++){"
"          var m=cfg.messages[i];if(!m||!m.t)continue;"
"          var isYt=(m.p==='youtube'),isFb=(m.p==='facebook');"
"          var col=isYt?'#ff3b30':(isFb?'#1877f2':'#9146ff');"
"          var nameCol=isYt?'#ff8a80':(isFb?'#70b0ff':'#c49bff');"
"          var ic=J.jsx(View,{style:{width:26,height:26,borderRadius:13,backgroundColor:col,justifyContent:'center',alignItems:'center'},"
"            children:(IconPS&&!isFb)?J.jsx(IconPS,{iconId:isYt?'3rd_party_youtube':'3rd_party_twitch',style:{width:15,height:15}})"
"                                   :J.jsx(Text,{style:{color:'#fff',fontSize:fsSm},children:isYt?'Y':(isFb?'f':'T')})},'ic');"
"          cards.push(J.jsx(View,{"
"            style:{maxWidth:380,flexDirection:'row',alignItems:'flex-start',backgroundColor:'rgba(17,18,20,0.86)',"
"                   borderRadius:12,paddingHorizontal:10,paddingVertical:8,marginBottom:8,"
"                   borderWidth:1,borderColor:isYt?'rgba(255,59,48,0.45)':(isFb?'rgba(24,119,242,0.45)':'rgba(145,70,255,0.45)')},"
"            children:["
"              ic,"
"              J.jsx(View,{style:{marginLeft:8,flexShrink:1},children:["
"                J.jsx(Text,{style:{color:nameCol,fontSize:fsSm},numberOfLines:1,children:m.a||'Viewer'},'a'),"
"                J.jsx(Text,{style:{color:'#f2f3f5',fontSize:fsMd||fsSm,marginTop:2},numberOfLines:2,children:m.t},'t')"
"              ]},'b')"
"            ]"
"          },'m_'+(m.id||i)));"
"        }"
"      }"
"      var rows=[];"
"      if(isBottom){for(var k=0;k<cards.length;k++)rows.push(cards[k]);rows.push(pill);}"
"      else{rows.push(pill);for(var k=0;k<cards.length;k++)rows.push(cards[k]);}"
"      var useA=!!(yRef&&yRef.current&&AView);"
"      var boxStyle=posStyle(pos,useA?yRef.current:wantTop);"
"      return J.jsx(View,{pointerEvents:'none',style:{position:'absolute',top:0,left:0,right:0,bottom:0},"
"        children:J.jsx(useA?AView:View,{pointerEvents:'none',style:boxStyle,children:rows})});"
"    }catch(e){return null;}"
"  };"
"}"
"function hookAR(ar){"
"  if(!ar||ar.__bngOv||typeof ar.registerComponent!=='function')return;"
"  ar.__bngOv=1;AR=ar;"
"  if(typeof ar.setWrapperComponentProvider==='function'){"
"    var origSW=ar.setWrapperComponentProvider;"
"    function applyWrap(prevProv){"
"      origSW.call(ar,function(appParams){"
"        var Prev=prevProv?prevProv(appParams):null;"
"        var BngOv=makeOverlay();"
"        return function BngOvWrap(p){"
"          var inner=Prev?J.jsx(Prev,p,'p'):(p&&p.children);"
"          return J?J.jsxs(J.Fragment,{children:[inner,BngOv?J.jsx(BngOv,{},'b'):null]}):inner;"
"        };"
"      });"
"    }"
"    applyWrap(null);"
"    ar.setWrapperComponentProvider=function(fn){"
"      dbg('intercepted setWrapperComponentProvider');"
"      return applyWrap(fn);"
"    };"
"    dbg('installed setWrapperComponentProvider');"
"  }"
"}"
"function inspect(x){"
"  if(!x||(typeof x!=='object'&&typeof x!=='function'))return;"
"  var d=x['default']||x;"
"  if(!R&&d&&typeof d.useState==='function'&&typeof d.useEffect==='function')R=d;"
"  if(!J&&typeof x.jsx==='function'&&typeof x.jsxs==='function'&&('Fragment' in x))J=x;"
"  if(!RN&&x.View&&x.Text)RN=x;"
"  if(!RN&&d&&d.View&&d.Text)RN=d;"
"  if(x.AppRegistry&&typeof x.AppRegistry.registerComponent==='function')hookAR(x.AppRegistry);"
"  if(d&&d.AppRegistry&&typeof d.AppRegistry.registerComponent==='function')hookAR(d.AppRegistry);"
"  if(typeof x.registerComponent==='function'&&typeof x.runApplication==='function')hookAR(x);"
"  if(d&&typeof d.registerComponent==='function'&&typeof d.runApplication==='function')hookAR(d);"
"  if(x.AppRegistryPS&&typeof x.AppRegistryPS.registerComponent==='function')hookAR(x.AppRegistryPS);"
"}"
"function hookReq(req){"
"  try{var M=req.m;if(!M)return;for(var id in M){(function(orig){if(typeof orig!=='function')return;"
"    M[id]=function(mod,exp,r){"
"      var wr=function(depId){var dep=r(depId);try{inspect(dep);}catch(e){}return dep;};"
"      for(var k in r)wr[k]=r[k];"
"      var res=orig.call(this,mod,exp,wr);"
"      try{inspect(mod&&mod.exports);}catch(e){}"
"      return res;"
"    };})(M[id]);}}catch(e){}"
"}"
"try{"
"  var prevDesc=Object.getOwnPropertyDescriptor(Function.prototype,'s');"
"  Object.defineProperty(Function.prototype,'s',{"
"    configurable:true,"
"    get:function(){return prevDesc&&prevDesc.get?prevDesc.get.call(this):undefined;},"
"    set:function(v){"
"      if(prevDesc&&prevDesc.set){try{prevDesc.set.call(this,v);}catch(e){}}"
"      else{Object.defineProperty(this,'s',{value:v,writable:true,enumerable:true,configurable:true});}"
"      if(typeof this==='function'&&this.m&&this.c&&!globalThis.__bngOvReq){"
"        globalThis.__bngOvReq=this;"
"        dbg('webpack req captured');"
"        hookReq(this);"
"      }"
"    }"
"  });"
"}catch(e){}"
"try{"
"  var _dVal=globalThis.__d;"
"  Object.defineProperty(globalThis,'__d',{"
"    configurable:true,"
"    get:function(){return _dVal;},"
"    set:function(fn){"
"      if(typeof fn!=='function'){_dVal=fn;return;}"
"      dbg('metro __d captured');"
"      _dVal=function(factory,modId,depMap){"
"        if(typeof factory==='function'){"
"          var origF=factory;"
"          factory=function(g,r,i,a,m,e,d){"
"            var res=origF.call(this,g,r,i,a,m,e,d);"
"            try{inspect(m&&m.exports);}catch(ex){}"
"            return res;"
"          };"
"        }"
"        return fn.call(this,factory,modId,depMap);"
"      };"
"    }"
"  });"
"}catch(e){}"
"})();";

static inline void put64(uint8_t *p, uint64_t v) { memcpy(p, &v, 8); }

static void fmt_hash_short(const uint8_t h[20], char out[17]) {
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 8; i++) {
        out[2 * i]     = hex[h[i] >> 4];
        out[2 * i + 1] = hex[h[i] & 0xf];
    }
    out[16] = '\0';
}

static intptr_t find_unique(const uint8_t *buf, size_t n,
                            const uint8_t *pat, const uint8_t *msk, size_t plen) {
    intptr_t found = -1;
    if (plen == 0 || n < plen) return -1;
    for (size_t i = 0; i + plen <= n; i++) {
        size_t k = 0;
        for (; k < plen; k++) if (msk[k] && buf[i + k] != pat[k]) break;
        if (k == plen) {
            if (found >= 0) return -2;
            found = (intptr_t)i;
        }
    }
    return found;
}

static intptr_t find_pair(const uint8_t *buf, size_t n, uint64_t a, uint64_t b) {
    uint8_t pair[16];
    memcpy(pair, &a, 8);
    memcpy(pair + 8, &b, 8);
    intptr_t found = -1;
    if (n < 16) return -1;
    for (size_t i = 0; i + 16 <= n; i++) {
        if (memcmp(buf + i, pair, 16) == 0) {
            if (found >= 0) return -2;
            found = (intptr_t)i;
        }
    }
    return found;
}

static int discover_vslot(pid_t pid, uintptr_t base, fn_remote_read_t r_read, uintptr_t *slot_out) {
    uintptr_t p = base, text_end = 0;
    while (p - base < 0x800000u) {
        int pr = kernel_get_vmem_protection(pid, p, 1);
        if (pr < 0) break;
        if (!text_end && !(pr & PROT_EXEC)) text_end = p;
        p += 0x1000u;
    }
    size_t imglen = p - base;
    size_t textlen = (text_end ? text_end : p) - base;
    if (imglen < 0x10000u || textlen < 0x1000u) {
        slog("[hermes_ui] discover_vslot: bad bounds base=%#lx imglen=%#zx\n",
             (unsigned long)base, imglen);
        return -1;
    }

    uint8_t *mod = malloc(imglen);
    if (!mod) return -1;
    for (size_t o = 0; o < imglen; ) {
        size_t chunk = imglen - o;
        if (chunk > 0x40000u) chunk = 0x40000u;
        if (r_read(pid, base + o, mod + o, chunk) != 0) {
            free(mod);
            return -1;
        }
        o += chunk;
    }

    intptr_t ev = find_unique(mod, textlen, SIG_EVAL_P, SIG_EVAL_M, sizeof(SIG_EVAL_P));
    intptr_t pr = find_unique(mod, textlen, SIG_PREP_P, SIG_PREP_M, sizeof(SIG_PREP_P));
    intptr_t ep = find_unique(mod, textlen, SIG_EPREP_P, SIG_EPREP_M, sizeof(SIG_EPREP_P));
    if (ev < 0 || pr < 0 || ep < 0) {
        slog("[hermes_ui] discover_vslot: sig miss ev=%ld pr=%ld ep=%ld\n",
             (long)ev, (long)pr, (long)ep);
        free(mod);
        return -1;
    }

    intptr_t pair_off = find_pair(mod + textlen, imglen - textlen,
                                  (uint64_t)(base + (uintptr_t)pr),
                                  (uint64_t)(base + (uintptr_t)ep));
    free(mod);
    if (pair_off < 8) {
        slog("[hermes_ui] discover_vslot: pair miss (%ld)\n", (long)pair_off);
        return -1;
    }
    *slot_out = base + textlen + (uintptr_t)pair_off - 8;
    return 0;
}

static int overlay_app_present(void) {
    return access("/system_ex/rnps/apps/NPXS40297/manifest.json", F_OK) == 0;
}

static void enable_active_speaker_overlay(pid_t pid, fn_remote_read_t r_read, fn_remote_write_t r_write) {
    if (!overlay_app_present()) {
        slog("[hermes_ui] overlay: NPXS40297 not present on this FW — skipping\n");
        return;
    }
    uintptr_t base = kernel_dynlib_mapbase_addr(pid, 0);
    if (!base) return;

    uintptr_t p = base, text_end = 0, ro_end = 0, data_end = 0;
    const uintptr_t limit = base + 0x2000000u;
    while (p < limit) {
        int pr = kernel_get_vmem_protection(pid, p, 1);
        if (pr < 0) {
            if (!ro_end) { p += 0x4000u; continue; }
            break;
        }
        if (!text_end && !(pr & PROT_EXEC)) text_end = p;
        else if (text_end && !ro_end && (pr & PROT_WRITE)) ro_end = p;
        if (ro_end) data_end = p + 0x4000u;
        p += 0x4000u;
    }
    if (!text_end || !ro_end || data_end <= ro_end) return;

    const char needle[] = "sceVoiceChatGetIsFeatureEnabled";
    const size_t nlen = sizeof(needle);
    const size_t chunk_sz = 0x40000u;
    uint8_t *buf = malloc(chunk_sz + nlen);
    if (!buf) return;

    uintptr_t str_va = 0;
    for (uintptr_t a = text_end; a < ro_end && !str_va; a += chunk_sz) {
        size_t len = (ro_end - a > chunk_sz + nlen) ? (chunk_sz + nlen) : (size_t)(ro_end - a);
        if (r_read(pid, a, buf, len) != 0) continue;
        for (size_t i = 0; i + nlen <= len; i++) {
            if (buf[i] == 's' && memcmp(buf + i, needle, nlen) == 0) {
                str_va = a + i;
                break;
            }
        }
    }
    if (!str_va) { free(buf); return; }

    uintptr_t fn_va = 0;
    uint64_t want = (uint64_t)str_va;
    for (uintptr_t a = text_end; a < data_end && !fn_va; a += chunk_sz) {
        size_t len = (data_end - a > chunk_sz + 16) ? (chunk_sz + 16) : (size_t)(data_end - a);
        if (r_read(pid, a, buf, len) != 0) continue;
        for (size_t i = 0; i + 16 <= len; i += 8) {
            uint64_t v = 0;
            memcpy(&v, buf + i, 8);
            if (v == want) {
                uint64_t f = 0;
                memcpy(&f, buf + i + 8, 8);
                if (f >= base && f < text_end) { fn_va = (uintptr_t)f; break; }
            }
        }
    }
    free(buf);
    if (!fn_va) return;

    uint8_t cur[6] = {0};
    const uint8_t patch[6] = { 0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3 }; /* mov eax, 1; ret */
    if (r_read(pid, fn_va, cur, sizeof(cur)) != 0) return;
    if (memcmp(cur, patch, sizeof(patch)) == 0) {
        slog("[hermes_ui] overlay: sceVoiceChatGetIsFeatureEnabled already enabled @%#lx\n", (unsigned long)fn_va);
        return;
    }
    if (cur[0] != 0x55 || cur[1] != 0x48 || cur[2] != 0x89 || cur[3] != 0xe5) return;

    int prot = kernel_get_vmem_protection(pid, fn_va, sizeof(patch));
    kernel_set_vmem_protection(pid, fn_va, sizeof(patch), PROT_READ | PROT_WRITE | PROT_EXEC);
    int ok = (r_write(pid, fn_va, patch, sizeof(patch)) == 0);
    if (prot >= 0) kernel_set_vmem_protection(pid, fn_va, sizeof(patch), prot);
    slog("[hermes_ui] overlay: %s sceVoiceChatGetIsFeatureEnabled @%#lx\n",
         ok ? "ENABLED" : "FAILED to patch", (unsigned long)fn_va);
}

int hermes_ui_install(pid_t shell_pid, uintptr_t gadget,
                      fn_remote_mmap_rwx_t r_mmap,
                      fn_remote_read_t r_read,
                      fn_remote_write_t r_write) {
    uint32_t h_hermes = 0;
    if (kernel_dynlib_handle(shell_pid, "libhermes-0.11.sprx", &h_hermes) != 0) {
        slog("[hermes_ui] libhermes-0.11.sprx not loaded in SceShellUI\n");
        return -1;
    }
    uintptr_t h_base = kernel_dynlib_mapbase_addr(shell_pid, h_hermes);
    if (!h_base) return -1;

    uintptr_t vslot = 0;
    int vrc = -1;
    for (int attempt = 0; attempt < 3 && vrc != 0; attempt++) {
        if (attempt > 0) usleep(50000);
        vrc = discover_vslot(shell_pid, h_base, r_read, &vslot);
    }
    if (vrc != 0) {
        slog("[hermes_ui] failed to discover evaluateJavaScript vtable slot\n");
        return -1;
    }

    uint64_t cur_slot = 0;
    if (r_read(shell_pid, vslot, &cur_slot, 8) != 0 || !cur_slot) return -1;

    /* Walk existing chain (ps5-wh-widgets / ps5-discord-ng / ourselves) so we
     * never double-hook our own BNGHRMS1 cave on payload reload. */
    uint64_t walk = cur_slot;
    for (int depth = 0; depth < 6 && walk >= HB_SYM_HOOK_EVAL_JS; depth++) {
        uint8_t probe[8] = {0};
        uintptr_t cand = (uintptr_t)(walk - HB_SYM_HOOK_EVAL_JS);
        if (r_read(shell_pid, cand, probe, 8) == 0 && memcmp(probe, "BNGHRMS2", 8) == 0) {
            g_cave_addr = cand;
            int diff = 0;
            struct { const char *src; size_t len; uint32_t off; uint32_t sz_off; const char *name; } pres[2] = {
                { PRELUDE_CC, sizeof(PRELUDE_CC) - 1, PRE_CC_OFF, CTX_PRE_SZ, "PRELUDE_CC" },
                { PRELUDE_OV, sizeof(PRELUDE_OV) - 1, PRE_OV_OFF, CTX_OV_SZ,  "PRELUDE_OV" },
            };
            for (int pi = 0; pi < 2; pi++) {
                uint64_t cur_len = 0;
                char *cur_pre = malloc(pres[pi].len + 1);
                int pdiff = 1;
                if (cur_pre && r_read(shell_pid, g_cave_addr + pres[pi].sz_off, &cur_len, 8) == 0 &&
                    cur_len == (uint64_t)pres[pi].len &&
                    r_read(shell_pid, g_cave_addr + pres[pi].off, cur_pre, pres[pi].len) == 0 &&
                    memcmp(cur_pre, pres[pi].src, pres[pi].len) == 0) {
                    pdiff = 0;
                }
                free(cur_pre);
                if (pdiff) {
                    uint64_t nlen = (uint64_t)pres[pi].len;
                    r_write(shell_pid, g_cave_addr + pres[pi].off, pres[pi].src, pres[pi].len + 1);
                    r_write(shell_pid, g_cave_addr + pres[pi].sz_off, &nlen, 8);
                    slog("[hermes_ui] refreshed %s (%zu B) at %#lx\n",
                         pres[pi].name, pres[pi].len, (unsigned long)(g_cave_addr + pres[pi].off));
                    diff = 1;
                }
            }
            g_was_fresh = diff;
            slog("[hermes_ui] already hooked at %#lx (re-attached, prelude_%s)\n",
                 (unsigned long)g_cave_addr, diff ? "updated" : "unchanged");
            return 0;
        }
        /* Check if this link is another compatible cave (e.g. DSCNGHB2) and follow orig_eval */
        uint64_t next_fn = 0;
        if (r_read(shell_pid, cand + 8, &next_fn, 8) != 0 || next_fn == walk || next_fn < 0x10000u)
            break;
        walk = next_fn;
    }

    uintptr_t cave = r_mmap(shell_pid, gadget, CAVE_SZ);
    if (!cave) {
        slog("[hermes_ui] remote_mmap_rwx failed\n");
        return -1;
    }

    uint8_t *img = calloc(1, CAVE_SZ);
    if (!img) return -1;
    memcpy(img, hermes_cave_bin, sizeof(hermes_cave_bin));

    size_t plen = sizeof(PRELUDE_CC) - 1;
    size_t ovlen = sizeof(PRELUDE_OV) - 1;
    if (PRE_CC_OFF + plen + 1 > PRE_OV_OFF || PRE_OV_OFF + ovlen + 1 > CAVE_SZ) {
        slog("[hermes_ui] prelude too large (cc=%zu ov=%zu)\n", plen, ovlen);
        free(img);
        return -1;
    }
    memcpy(img + PRE_CC_OFF, PRELUDE_CC, plen + 1);
    memcpy(img + PRE_OV_OFF, PRELUDE_OV, ovlen + 1);

    /* Populate g_ctx */
    memcpy(img + CTX_MAGIC, "BNGHRMS2", 8);
    put64(img + CTX_ORIG_EVAL, cur_slot);

    /* Synthetic jsi::Buffer vtable: [dtor, dtor, size, data] */
    put64(img + CTX_BUF_VT + 0x00, cave + HB_SYM_BNG_BUF_DTOR);
    put64(img + CTX_BUF_VT + 0x08, cave + HB_SYM_BNG_BUF_DTOR);
    put64(img + CTX_BUF_VT + 0x10, cave + HB_SYM_BNG_BUF_SIZE);
    put64(img + CTX_BUF_VT + 0x18, cave + HB_SYM_BNG_BUF_DATA);

    /* Immortal shared_ptr control block */
    put64(img + CTX_CTRL + 0x00, cave + CTX_BUF_VT);
    put64(img + CTX_CTRL + 0x08, 0x40000000ULL);
    put64(img + CTX_CTRL + 0x10, 0x40000000ULL);

    /* pre_buf + pre_sh (Control Center) */
    put64(img + CTX_PRE_BUF + 0x00, cave + CTX_BUF_VT);
    put64(img + CTX_PRE_BUF + 0x08, (uint64_t)plen);
    put64(img + CTX_PRE_BUF + 0x10, cave + PRE_CC_OFF);
    put64(img + CTX_PRE_SH  + 0x00, cave + CTX_PRE_BUF);
    put64(img + CTX_PRE_SH  + 0x08, cave + CTX_CTRL);

    /* ov_buf + ov_sh (NPXS40297 overlay) */
    put64(img + CTX_OV_BUF + 0x00, cave + CTX_BUF_VT);
    put64(img + CTX_OV_BUF + 0x08, (uint64_t)ovlen);
    put64(img + CTX_OV_BUF + 0x10, cave + PRE_OV_OFF);
    put64(img + CTX_OV_SH  + 0x00, cave + CTX_OV_BUF);
    put64(img + CTX_OV_SH  + 0x08, cave + CTX_CTRL);

    /* libc++ SSO string "bng" (len=3 -> byte0 = 3<<1 = 6) */
    img[CTX_URL_STR + 0] = 6;
    img[CTX_URL_STR + 1] = 'b';
    img[CTX_URL_STR + 2] = 'n';
    img[CTX_URL_STR + 3] = 'g';
    img[CTX_URL_STR + 4] = 0;

    if (r_write(shell_pid, cave, img, CAVE_SZ) != 0) {
        slog("[hermes_ui] failed writing cave to %#lx\n", (unsigned long)cave);
        free(img);
        return -1;
    }
    free(img);

    /* Atomic-style vtable slot swap (chains cleanly onto previous hook) */
    uint64_t hook_va = (uint64_t)(cave + HB_SYM_HOOK_EVAL_JS);
    int prot = kernel_get_vmem_protection(shell_pid, vslot, 8);
    kernel_set_vmem_protection(shell_pid, vslot, 8, PROT_READ | PROT_WRITE);
    int ok = (r_write(shell_pid, vslot, &hook_va, 8) == 0);
    if (prot >= 0) kernel_set_vmem_protection(shell_pid, vslot, 8, prot);
    if (!ok) {
        slog("[hermes_ui] failed patching vslot %#lx\n", (unsigned long)vslot);
        return -1;
    }

    g_cave_addr = cave;
    g_was_fresh = 1;
    slog("[hermes_ui] hooked evaluateJavaScript vslot=%#lx -> %#lx (chained orig=%#lx)\n",
         (unsigned long)vslot, (unsigned long)hook_va, (unsigned long)cur_slot);
    enable_active_speaker_overlay(shell_pid, r_read, r_write);
    return 0;
}

static int buf_contains(const uint8_t *hay, size_t hay_len, const char *needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0 || nlen > hay_len) return 0;
    const uint8_t *p = hay;
    size_t rem = hay_len;
    while (rem >= nlen) {
        const uint8_t *m = memchr(p, needle[0], rem - nlen + 1);
        if (!m) return 0;
        if (memcmp(m, needle, nlen) == 0) return 1;
        rem -= (size_t)(m - p) + 1;
        p = m + 1;
    }
    return 0;
}

void hermes_ui_poll(pid_t shell_pid, fn_remote_read_t r_read, fn_remote_write_t r_write) {
    if (!g_cave_addr || shell_pid <= 0) return;

    uint64_t req_status = 0;
    if (r_read(shell_pid, g_cave_addr + CTX_REQ_STATUS, &req_status, 8) != 0) return;
    if (req_status != 1) return;

    uint64_t src_ptr = 0, src_sz = 0;
    if (r_read(shell_pid, g_cave_addr + CTX_REQ_SRC_PTR, &src_ptr, 8) != 0 ||
        r_read(shell_pid, g_cave_addr + CTX_REQ_SRC_SZ, &src_sz, 8) != 0 ||
        !src_ptr || src_sz < 0x100000u || src_sz > 24u * 1024u * 1024u) {
        uint64_t st = 3;
        r_write(shell_pid, g_cave_addr + CTX_REQ_STATUS, &st, 8);
        return;
    }

    uint8_t *buf = malloc((size_t)src_sz);
    if (!buf) {
        uint64_t st = 3;
        r_write(shell_pid, g_cave_addr + CTX_REQ_STATUS, &st, 8);
        return;
    }

    int ok = 1;
    for (size_t o = 0; o < (size_t)src_sz; ) {
        size_t chunk = (size_t)src_sz - o;
        if (chunk > 0x40000u) chunk = 0x40000u;
        if (r_read(shell_pid, (uintptr_t)src_ptr + o, buf + o, chunk) != 0) {
            ok = 0;
            break;
        }
        o += chunk;
    }

    uint8_t shash[20] = {0};
    char hshort[17] = {0};
    if (ok) {
        memcpy(shash, buf + 12, 20);
        fmt_hash_short(shash, hshort);
    }

    int is_cc = ok &&
                buf_contains(buf, (size_t)src_sz, "Broadcast-FC") &&
                buf_contains(buf, (size_t)src_sz, "msgid_broadcast_cc_description");
    int is_ov = ok && !is_cc && src_sz >= 0x200000u &&
                (buf_contains(buf, (size_t)src_sz, "rnps-notification-overlay") ||
                 (buf_contains(buf, (size_t)src_sz, "ActiveSpeakersChannelWrapper") &&
                  buf_contains(buf, (size_t)src_sz, "ChannelMemberContext")));
    free(buf);

    if (is_cc) {
        uint64_t one = 1, st = 2;
        r_write(shell_pid, g_cave_addr + CTX_CC_HASH, shash, 20);
        r_write(shell_pid, g_cave_addr + CTX_CC_MATCHED, &one, 8);
        r_write(shell_pid, g_cave_addr + CTX_REQ_STATUS, &st, 8);
        slog("[hermes_ui] matched Control Center HBC (%llu B, hash=%s) -> injected Broadcast-FC prelude\n",
             (unsigned long long)src_sz, hshort);
    } else if (is_ov) {
        uint64_t one = 1, st = 4;
        r_write(shell_pid, g_cave_addr + CTX_OV_HASH, shash, 20);
        r_write(shell_pid, g_cave_addr + CTX_OV_MATCHED, &one, 8);
        r_write(shell_pid, g_cave_addr + CTX_REQ_STATUS, &st, 8);
        slog("[hermes_ui] matched Overlay HBC (%llu B, hash=%s) -> injected Live Chat overlay prelude\n",
             (unsigned long long)src_sz, hshort);
    } else {
        uint32_t sc = 0;
        if (r_read(shell_pid, g_cave_addr + CTX_SKIP_COUNT, &sc, 4) == 0 && sc < SKIP_MAX && ok) {
            r_write(shell_pid, g_cave_addr + CTX_SKIP_HASHES + sc * 20u, shash, 20);
            sc++;
            r_write(shell_pid, g_cave_addr + CTX_SKIP_COUNT, &sc, 4);
        }
        uint64_t st = 3;
        r_write(shell_pid, g_cave_addr + CTX_REQ_STATUS, &st, 8);
        slog("[hermes_ui] skipped non-CC HBC (%llu B, hash=%s)\n",
             (unsigned long long)src_sz, hshort);
    }
}
