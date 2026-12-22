// Shared look and helpers of the relay and master admin pages: one stylesheet and one
// script library, so both pages read as one tool. Pages are self-contained (no external
// request) and set untrusted text only with textContent or DOM attributes.
// Each text is kept as adjacent raw literals because one string literal may not pass
// about 16 KB on MSVC.
#pragma once

#include <string>

namespace larecomp::online::admin_ui {

// Stylesheet shared by both panels.
inline const std::string& Css() {
  static const std::string text =
      std::string(R"PG(:root{color-scheme:dark;
--bg:#121212;--s1:#181818;--s2:#1f1f1f;--s3:#272727;--ln:#2b2b2b;--ln2:#3a3a3a;
--tx:#ececec;--t2:#a3a3a3;--t3:#7a7a7a;
--c1:#e0752a;--c2:#8b7cf0;
--ok:#4cc38a;--warn:#e0b341;--bad:#ef5b53;
--ui:"Segoe UI Variable Text","Segoe UI",system-ui,-apple-system,Roboto,"Helvetica Neue",Arial,sans-serif;
--mono:ui-monospace,"Cascadia Mono","SF Mono",Consolas,Menlo,monospace;
--r:8px}
*{box-sizing:border-box}
html,body{height:100%}
body{margin:0;background:var(--bg);color:var(--tx);font:13px/1.4 var(--ui);overflow-x:hidden}
button,input,select{font:inherit;color:inherit}
button{cursor:pointer}
:focus{outline:none}
:focus-visible{outline:2px solid #fff;outline-offset:1px;border-radius:3px}
[hidden]{display:none!important}
.sr{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0 0 0 0);white-space:nowrap}
.mono,.num{font-family:var(--mono);font-variant-numeric:tabular-nums}
.mut{color:var(--t2)}.dim{color:var(--t3)}

.app{display:grid;grid-template-columns:208px minmax(0,1fr) 316px;min-height:100vh}
.side{border-right:1px solid var(--ln);padding:14px 10px;display:flex;flex-direction:column;gap:2px;position:sticky;top:0;height:100vh;background:var(--bg)}
.brand{padding:2px 8px 12px;min-width:0}
.brand b{display:block;font-size:14px;font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.brand span{color:var(--t3);font-size:12px}
.nav{display:flex;flex-direction:column;gap:1px}
.nav button{display:flex;align-items:center;gap:8px;width:100%;text-align:left;background:none;border:0;padding:6px 8px;border-radius:6px;color:var(--t2)}
.nav button:hover{background:var(--s2);color:var(--tx)}
.nav button[aria-current=page]{background:var(--s3);color:var(--tx)}
.nav .n{margin-left:auto;font-family:var(--mono);font-size:12px;color:var(--t3)}
.nav svg{width:15px;height:15px;stroke:currentColor;fill:none;stroke-width:1.5;flex:none}
.side .foot{margin-top:auto;padding:8px;border-top:1px solid var(--ln);display:grid;gap:8px;color:var(--t2);font-size:12px}
.conn{display:flex;align-items:center;gap:7px}
.center{min-width:0;display:flex;flex-direction:column}
.top{display:flex;align-items:center;gap:12px;padding:10px 20px;border-bottom:1px solid var(--ln);min-height:48px;flex-wrap:wrap}
.top h1{font-size:15px;font-weight:600;margin:0}
.top .sub{color:var(--t2);font-size:12.5px}
.ponly{display:none}
.top .r{margin-left:auto;display:flex;gap:8px;align-items:center;flex-wrap:wrap}
.view{padding:16px 20px 48px;display:grid;gap:14px;align-content:start;min-width:0}
.insp{border-left:1px solid var(--ln);position:sticky;top:0;height:100vh;overflow:auto;background:var(--bg);z-index:5}
.insp>header{display:flex;align-items:center;gap:8px;padding:12px 14px;border-bottom:1px solid var(--ln);position:sticky;top:0;background:var(--bg);z-index:2}
.insp>header h2{margin:0;font-size:13px;font-weight:600;flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.grp{border-bottom:1px solid var(--ln)}
.grp>summary{list-style:none;padding:9px 14px;color:var(--t2);cursor:pointer;display:flex;align-items:center;gap:6px}
.grp>summary::-webkit-details-marker{display:none}
.grp>summary::after{content:"";margin-left:auto;width:6px;height:6px;border-right:1.5px solid var(--t3);border-bottom:1.5px solid var(--t3);transform:rotate(45deg);transition:transform .15s}
.grp[open]>summary::after{transform:rotate(-135deg)}
.grp>summary:hover{color:var(--tx)}
.kv{display:grid;grid-template-columns:96px minmax(0,1fr);gap:7px 10px;padding:2px 14px 12px;margin:0}
.kv dt{color:var(--t3)}
.kv dd{margin:0;overflow-wrap:anywhere}
.kv dd.l{display:flex;gap:8px;align-items:center;flex-wrap:wrap}
.acts{display:flex;gap:8px;padding:2px 14px 14px;flex-wrap:wrap}
.empty-i{padding:18px 14px;color:var(--t2)}

.card{background:var(--s1);border:1px solid var(--ln);border-radius:6px;min-width:0}
.card.dark{background:#0b0b0b;border-color:#262626}
.card.flat{background:transparent;border:0;border-top:1px solid var(--ln2);border-radius:0}
.card.flat>.hd{padding-left:0;padding-right:0;border-bottom:0;padding-bottom:4px}
.card.flat>.bd{padding-left:0;padding-right:0}
.card.flat th{background:var(--bg)}
.card.flat th:first-child,.card.flat td:first-child{padding-left:0}
.card.flat .note{padding-left:0}
.card>.hd{display:flex;align-items:center;gap:10px;padding:10px 14px;border-bottom:1px solid var(--ln);flex-wrap:wrap}
.card>.hd h2,.card>.hd h3{margin:0;font-size:13px;font-weight:600}
.card>.hd .sub{color:var(--t2);font-size:12.5px}
.card>.hd .r{margin-left:auto;display:flex;gap:8px;align-items:center}
.card>.bd{padding:12px 14px}
.strip{display:grid;grid-auto-flow:column;grid-auto-columns:minmax(0,1fr);border-top:1px solid var(--ln)}
.strip>div{padding:10px 14px;border-left:1px solid var(--ln);min-width:0}
.strip>div:first-child{border-left:0}
.strip .k{color:var(--t2);font-size:12px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.strip .v{font-family:var(--mono);font-size:19px;margin-top:2px;white-space:nowrap}
.strip .v small{font-size:12px;color:var(--t2);margin-left:3px}
.strip .s{color:var(--t3);font-size:12px;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}

.seg{display:inline-flex;background:var(--s2);border:1px solid var(--ln);border-radius:7px;padding:2px;gap:2px}
.seg button{background:none;border:0;padding:3px 10px;border-radius:5px;color:var(--t2)}
.seg button:hover{color:var(--tx)}
.seg button[aria-pressed=true]{background:var(--s3);color:var(--tx)}
.btn{background:var(--s2);border:1px solid var(--ln2);border-radius:6px;padding:4px 11px;line-height:1.3}
.btn:hover{background:var(--s3)}
.btn.sm{padding:2px 8px;font-size:12px}
.btn.pri{background:#ececec;border-color:#ececec;color:#161616;font-weight:600}
.btn.pri:hover{background:#fff}
.btn.dng{border-color:#6b2f2b;color:#ff9a94}
.btn.dng:hover{background:#2c1716}
.btn.sd{background:var(--bad);border-color:var(--bad);color:#210a08;font-weight:600}
.btn[aria-pressed=true]{background:var(--s3);border-color:var(--t3)}
.btn[disabled]{opacity:.45;cursor:not-allowed}
input[type=text],input[type=search]{background:var(--s1);border:1px solid var(--ln2);border-radius:6px;padding:4px 9px;min-width:0}
input::placeholder{color:var(--t3)}

/* state glyphs: the shape differs as well as the colour */
.st{display:inline-flex;align-items:center;gap:6px;white-space:nowrap}
.st::before{content:"";width:8px;height:8px;flex:none;background:var(--t3)}
.st[data-s=ok]::before{background:var(--ok);border-radius:50%}
.st[data-s=warn]::before{background:var(--warn);clip-path:polygon(50% 0,100% 100%,0 100%);width:9px;height:8px}
.st[data-s=bad]::before{background:var(--bad);border-radius:1px}
.st[data-s=off]::before{background:none;border:1.5px solid var(--t3);border-radius:50%;width:8px;height:8px}
.st[data-s=host]::before{background:var(--c1);transform:rotate(45deg);width:7px;height:7px}

.tw{overflow:auto}
table{border-collapse:collapse;width:100%}
th,td{text-align:left;padding:0 10px;height:32px;border-bottom:1px solid var(--ln);white-space:nowrap}
th{font-weight:500;color:var(--t2);height:30px;position:sticky;top:0;background:var(--s1);z-index:1}
th button{background:none;border:0;padding:0;color:inherit;font-weight:inherit;display:inline-flex;gap:4px;align-items:center}
th button:hover{color:var(--tx)}
th[aria-sort=ascending] button::after{content:"\2191";color:var(--tx)}
th[aria-sort=descending] button::after{content:"\2193";color:var(--tx)}
td.r,th.r{text-align:right}
tbody tr{cursor:pointer}
tbody tr:hover td{background:var(--s2)}
tbody tr[aria-selected=true] td{background:var(--s3)}
tbody tr:last-child td{border-bottom:0}
td.cut{max-width:26ch;overflow:hidden;text-overflow:ellipsis}
td .lk{background:none;border:0;padding:0;text-align:left;font-weight:500}
td .lk:hover{text-decoration:underline}
.spark{width:64px;height:18px;vertical-align:middle;margin-left:8px}
.spark polyline{fill:none;stroke:var(--t2);stroke-width:1.4;stroke-linejoin:round}
.bar{display:inline-block;width:56px;height:6px;background:var(--s3);border-radius:2px;vertical-align:middle;overflow:hidden}
.bar i{display:block;height:100%;background:var(--c1)}

.plot{position:relative;touch-action:pan-y}
.plot:focus-visible{outline-offset:2px}
.plot svg{display:block;width:100%}
.plot .tip{position:absolute;top:4px;pointer-events:none;background:var(--s3);border:1px solid var(--ln2);border-radius:6px;padding:5px 8px;font-size:12px;white-space:nowrap;z-index:3}
.tip .tr{display:flex;gap:10px;justify-content:space-between}
.tip .tt{color:var(--t2)}
svg .grid{stroke:var(--ln);stroke-width:1}
svg .axl{fill:var(--t3);font-size:11px;font-family:var(--mono)}
svg .ln{fill:none;stroke-width:1.8;stroke-linejoin:round}
svg .cur{stroke:var(--t2);stroke-width:1;stroke-dasharray:2 3}
.leg{display:flex;gap:12px;color:var(--t2);font-size:12px;flex-wrap:wrap}
.leg span{display:inline-flex;gap:6px;align-items:center}
.leg b{font-family:var(--mono);color:var(--tx);font-weight:500}
.sw{display:inline-block;width:14px;height:0;border-top:2px solid}
.sw.d{border-top-style:dashed}
.sq{display:inline-block;width:9px;height:9px}

.note{padding:22px 16px;color:var(--t2);text-align:left}
.note h3{margin:0 0 4px;color:var(--tx);font-size:14px}
.note p{margin:3px 0;max-width:62ch}
.note code{font-family:var(--mono);background:var(--s3);padding:0 5px;border-radius:4px;color:var(--tx)}
.banner{background:#2a1a19;border:1px solid #5a2a27;border-radius:8px;padding:8px 12px;color:#ffc2bd}
.banner.w{background:#2a2414;border-color:#5a4a1d;color:#f1dc9b}
.skel{height:84px;border-radius:10px;background:linear-gradient(90deg,var(--s1),var(--s2),var(--s1));background-size:200% 100%;animation:sh 1.4s linear infinite}
@keyframes sh{to{background-position:-200% 0}}

dialog{background:var(--s2);color:var(--tx);border:1px solid var(--ln2);border-radius:10px;padding:0;width:min(440px,calc(100vw - 24px))}
dialog::backdrop{background:rgba(0,0,0,.65)}
dialog .in{padding:16px 18px}
dialog h2{margin:0 0 8px;font-size:15px}
dialog p{margin:5px 0;color:var(--t2)}
dialog p b{color:var(--tx);font-weight:600}
dialog .row{display:flex;gap:8px;justify-content:flex-end;margin-top:14px}
dialog.wide{width:min(700px,calc(100vw - 24px))}
.toast{position:fixed;left:50%;transform:translateX(-50%);bottom:16px;z-index:60;display:grid;gap:6px;pointer-events:none;max-width:calc(100vw - 24px)}
.toast div{background:var(--s3);border:1px solid var(--ln2);padding:7px 12px;border-radius:7px}
.toast div.bad{border-color:var(--bad)}

@media(max-width:1180px){
 .app{grid-template-columns:184px minmax(0,1fr)}
 .insp{position:fixed;left:8px;right:8px;bottom:8px;top:auto;height:auto;max-height:58vh;z-index:20;border:1px solid var(--ln2);border-radius:8px;box-shadow:0 8px 30px rgba(0,0,0,.6)}
 .insp>header{border-radius:10px 10px 0 0}
 .insp.idle{display:none}
}
@media(max-width:760px){
 .app{grid-template-columns:minmax(0,1fr);grid-template-rows:auto 1fr}
)PG")+
      std::string(R"PG( .side{position:static;height:auto;flex-direction:row;align-items:center;border-right:0;border-bottom:1px solid var(--ln);padding:6px 8px;gap:8px;overflow:hidden}
 .brand{display:none}
 .nav{flex-direction:row;gap:2px;flex:1 1 auto;min-width:0;overflow-x:auto}
 .nav button{width:auto;white-space:nowrap}
 .nav svg{display:none}
 .side .foot{margin:0;border:0;padding:0;display:flex;align-items:center;white-space:nowrap;flex:none}
 .side .foot .conn{font-size:0;gap:0}
 .side .foot .btn{display:none}
 .ponly{display:inline-block}
 .top{padding:8px 12px}
 .view{padding:12px 12px 40px}
 .strip{grid-auto-flow:row;grid-template-columns:repeat(2,minmax(0,1fr))}
 .strip>div:nth-child(odd){border-left:0}
 .strip>div:nth-child(n+3){border-top:1px solid var(--ln)}
 .tbl-cards table,.tbl-cards tbody,.tbl-cards tr,.tbl-cards td{display:block}
 .tbl-cards thead{position:absolute;width:1px;height:1px;overflow:hidden;clip:rect(0 0 0 0)}
 .tbl-cards tbody tr{display:grid;grid-template-columns:1fr 1fr;gap:2px 10px;padding:8px 12px;border-bottom:1px solid var(--ln)}
 .tbl-cards td{height:auto;border:0;padding:1px 0;white-space:normal;max-width:none}
 .tbl-cards td::before{content:attr(data-l);display:block;color:var(--t3);font-size:11.5px}
 .tbl-cards td.f{grid-column:1/-1;font-weight:600}.tbl-cards td.f::before{display:none}
 .tbl-cards td.r{text-align:left}
 .tbl-cards tbody tr:hover td{background:none}
}
@media(prefers-reduced-motion:reduce){*{animation:none!important;transition:none!important}}
@media(forced-colors:active){.st::before{forced-color-adjust:none}}
.sqe{display:inline-block;width:10px;height:10px;margin:0 2px 2px 0;border-radius:1px;position:relative}
.sqe.fl::after{content:"";position:absolute;right:-2px;top:-2px;width:4px;height:4px;background:var(--tx);border-radius:50%}
.sqs{line-height:0}

.strip .v{display:flex;align-items:center;gap:4px}
.strip .v .spark{margin-left:auto;width:56px;height:20px}
.strip .v .spark polyline{stroke:var(--c1);stroke-width:1.3}

.center{min-width:0}
.center>section,.center>div{min-width:0;max-width:100%}
.view>*{min-width:0}
)PG");
  return text;
}

// Script library shared by both panels (the UI object).
inline const std::string& Lib() {
  static const std::string text =
      std::string(R"PG('use strict';
var UI=(function(){
var NS='http://www.w3.org/2000/svg';
function $(s,r){return(r||document).querySelector(s)}
function E(tag,cls,txt){var e=document.createElement(tag);if(cls)e.className=cls;if(txt!=null)e.textContent=txt;return e}
function V(tag,at){var e=document.createElementNS(NS,tag);if(at)for(var k in at)e.setAttribute(k,at[k]);return e}
function T(n,t){t=String(t);if(n.textContent!==t)n.textContent=t}
function A(n,k,v){v=String(v);if(n.getAttribute(k)!==v)n.setAttribute(k,v)}
function clamp(x,a,b){return x<a?a:x>b?b:x}
function dur(ms){var s=Math.max(0,ms/1000|0);if(s<60)return s+'s';var m=s/60|0;if(m<60)return m+'m '+(s%60)+'s';var h=m/60|0;if(h<48)return h+'h '+(m%60)+'m';return(h/24|0)+'d '+(h%24)+'h'}
function num(n){return n>=1e9?(n/1e9).toFixed(1)+'G':n>=1e6?(n/1e6).toFixed(1)+'M':n>=1e4?(n/1e3).toFixed(0)+'k':n>=1e3?(n/1e3).toFixed(1)+'k':String(Math.round(n))}
function rate(n){return n>=100?Math.round(n)+'':n>=10?n.toFixed(1):n.toFixed(2).replace(/0$/,'')}
function bps(b){return b>=1048576?(b/1048576).toFixed(1)+' MB/s':b>=1024?(b/1024).toFixed(b>=10240?0:1)+' kB/s':Math.round(b)+' B/s'}
function pps(n){return n>=1000?(n/1000).toFixed(1)+'k/s':(n>=100?Math.round(n):n.toFixed(n>=10?0:1))+'/s'}
var MASK='\u2022\u2022\u2022.\u2022\u2022\u2022.\u2022\u2022\u2022.\u2022\u2022\u2022';
var C1='#e0752a',C2='#8b7cf0';

/* the admin key lives in this tab only and leaves the address bar */
function key(name){var k=new URLSearchParams(location.search).get('key')||'';
 try{if(k)sessionStorage.setItem(name,k);else k=sessionStorage.getItem(name)||'';
  if(location.search)history.replaceState(null,'',location.pathname)}catch(e){}return k}

function toast(msg,bad){var t=$('#toast'),d=E('div',bad?'bad':'',msg);t.appendChild(d);setTimeout(function(){d.remove()},bad?6000:3500)}

function syncList(parent,items,keyOf,make,update){
 var old=parent._m||(parent._m=new Map()),seen=new Set(),prev=null;
 for(var i=0;i<items.length;i++){var it=items[i],k=keyOf(it),n=old.get(k);
  if(!n){n=make(it);old.set(k,n)}
  update(n,it);seen.add(k);
  var want=prev?prev.nextSibling:parent.firstChild;
  if(n!==want)parent.insertBefore(n,want);prev=n}
 old.forEach(function(n,k){if(!seen.has(k)){n.remove();old.delete(k)}})
}

/* polling: one request at a time, backoff on failure, paused while the tab is hidden */
function poller(opt){
 var timer=0,busy=false,fails=0,api={};
 function sched(ms){clearTimeout(timer);timer=setTimeout(run,ms)}
 function run(){
  if(document.hidden||busy)return;busy=true;
  var ctl=new AbortController(),to=setTimeout(function(){ctl.abort()},5000);
  fetch(opt.url(),{signal:ctl.signal,cache:'no-store',headers:opt.headers?opt.headers():{}}).then(function(r){
   clearTimeout(to);
   if(r.status===403||r.status===401){fails=0;opt.onKey();return 'stop'}
   if(!r.ok)throw r.status;
   return r.json().then(function(d){fails=0;opt.onData(d);return 'ok'})
  }).catch(function(){clearTimeout(to);fails++;opt.onOffline(fails)}).then(function(res){
   busy=false;if(res==='stop')return;sched(fails?Math.min(1000*Math.pow(2,Math.min(fails,3)),8000):opt.every)})
 }
 document.addEventListener('visibilitychange',function(){if(document.hidden)clearTimeout(timer);else{fails=0;run()}});
 api.start=run;api.soon=function(){sched(250)};api.hiddenPaused=function(){return document.hidden};
 return api}

/* confirmation dialog shared by every action */
function confirm(o){
 var d=$('#dlg');T($('#dlgT'),o.title);var b=$('#dlgB');b.replaceChildren();
 o.lines.forEach(function(l){var p=E('p');if(typeof l==='string')p.textContent=l;else{p.appendChild(document.createTextNode(l[0]));p.appendChild(E('b','',l[1]));if(l[2])p.appendChild(document.createTextNode(l[2]))}b.appendChild(p)});
 var y=$('#dlgYes');T(y,o.yes);y.className='btn '+(o.danger?'sd':'pri');
 UI._ok=o.ok;d.showModal();$('#dlgNo').focus()}
function wireDialog(){
 $('#dlgNo').addEventListener('click',function(){$('#dlg').close()});
 $('#dlgYes').addEventListener('click',function(){var f=UI._ok;$('#dlg').close();if(f)f()});
 document.querySelectorAll('dialog').forEach(function(d){d.addEventListener('click',function(e){if(e.target===d)d.close()})})}

/* views: the sidebar switches sections, the choice survives a reload */
function nav(def,onChange){
 var btns=[].slice.call(document.querySelectorAll('.nav button')),secs=[].slice.call(document.querySelectorAll('[data-view]'));
 function show(v){if(!secs.some(function(s){return s.dataset.view===v}))v=def;
  btns.forEach(function(b){if(b.dataset.v===v)b.setAttribute('aria-current','page');else b.removeAttribute('aria-current')});
  secs.forEach(function(s){s.hidden=s.dataset.view!==v});
  var b=btns.filter(function(x){return x.dataset.v===v})[0];if(b)T($('#vTitle'),b.dataset.t||b.textContent.replace(/\d+$/,'').trim());
  try{sessionStorage.setItem('view',v)}catch(e){}if(onChange)onChange(v)}
 btns.forEach(function(b){b.addEventListener('click',function(){show(b.dataset.v)})});
 var v=def;try{v=sessionStorage.getItem('view')||def}catch(e){}show(v);return{show:show}}

/* line chart: step or line, 1-3 series, crosshair, keyboard, one y axis */
function lineChart(host,o){
 var PADL=o.padl||50,PADR=8,PADT=8,PADB=20,H=o.h||130;
 var plot=E('div','plot');plot.tabIndex=0;plot.setAttribute('role','img');plot.setAttribute('aria-label',o.title+' over time. Arrow keys read values.');
 var svg=V('svg'),tip=E('div','tip');tip.hidden=true;plot.append(svg,tip);host.appendChild(plot);
 var gG=V('g'),gL=V('g'),gC=V('g');svg.append(gG,gL,gC);
 var paths=o.series.map(function(s){var p=V('path',{'class':'ln',stroke:s.c});if(s.dash)p.setAttribute('stroke-dasharray','6 4');gL.appendChild(p);return p});
 var cur=V('line',{'class':'cur'}),dots=o.series.map(function(s){return V('circle',{r:3.5,fill:s.c,stroke:'#181818','stroke-width':2})});
 gC.append(cur);dots.forEach(function(d){gC.appendChild(d)});gC.style.display='none';
 var nd=V('text',{'class':'axl','text-anchor':'middle'});nd.textContent='Collecting samples...';svg.appendChild(nd);
 var st={W:0,pts:[],t0:0,t1:1,top:1,ci:-1};
 function niceTop(m){if(m<o.min)m=o.min;if(o.int&&m<=40)return Math.max(4,Math.ceil(m/4)*4);var e=Math.pow(10,Math.floor(Math.log10(m))),f=m/e;return(f<=1?1:f<=2?2:f<=2.5?2.5:f<=5?5:10)*e}
 function xOf(t){return PADL+(t-st.t0)/(st.t1-st.t0||1)*(st.W-PADL-PADR)}
 function draw(pts,spanMs){
  var W=svg.clientWidth||400;st.W=W;st.pts=pts;A(svg,'viewBox','0 0 '+W+' '+H);
  nd.style.display=pts.length>1?'none':'';A(nd,'x',W/2);A(nd,'y',H/2);
  var t1=pts.length?pts[pts.length-1].t:1;st.t1=t1;st.t0=pts.length?Math.max(pts[0].t,t1-spanMs):0;if(t1-st.t0<10000)st.t0=t1-10000;
  var mx=0;pts.forEach(function(p){o.series.forEach(function(s){if(p[s.k]>mx)mx=p[s.k]})});
  var top=niceTop(mx*1.05);st.top=top;var gh=H-PADT-PADB,yOf=function(v){return PADT+gh-(v/top)*gh};st.yOf=yOf;
  gG.replaceChildren();
  [0,.5,1].forEach(function(f){var y=yOf(top*f);gG.appendChild(V('line',{'class':'grid',x1:PADL,x2:W-PADR,y1:y,y2:y}));
   var t=V('text',{'class':'axl',x:PADL-6,y:y+4,'text-anchor':'end'});t.textContent=o.fmt(top*f).replace(/\.0+(?=\D|$)/,'');gG.appendChild(t)});
  var l=V('text',{'class':'axl',x:PADL,y:H-5});l.textContent='-'+dur(st.t1-st.t0);gG.appendChild(l);
  var r=V('text',{'class':'axl',x:W-PADR,y:H-5,'text-anchor':'end'});r.textContent='now';gG.appendChild(r);
  o.series.forEach(function(s,si){var d='',pen=false;
   pts.forEach(function(p){if(p.t<st.t0||p.seed){pen=false;return}var x=xOf(p.t),y=yOf(p[s.k]);
    if(p.gap)pen=false;
    if(!pen){d+='M'+x.toFixed(1)+' '+y.toFixed(1);pen=true}else if(o.step)d+='H'+x.toFixed(1)+'V'+y.toFixed(1);else d+='L'+x.toFixed(1)+' '+y.toFixed(1)});
   A(paths[si],'d',d||'M0 0')});
  if(o.onDraw)o.onDraw(pts[pts.length-1]);
  drawCur()}
 function drawCur(){
  var p=st.ci>=0?st.pts[st.ci]:null;
  if(!p){gC.style.display='none';tip.hidden=true;return}
  var x=xOf(p.t);gC.style.display='';A(cur,'x1',x);A(cur,'x2',x);A(cur,'y1',PADT);A(cur,'y2',H-PADB);
  o.series.forEach(function(s,i){A(dots[i],'cx',x);A(dots[i],'cy',st.yOf(p[s.k]))});
  tip.hidden=false;tip.replaceChildren();var ago=Math.round((st.t1-p.t)/1000);
  tip.appendChild(E('div','tt',ago<=0?'Now':ago+' s ago'));
  o.series.forEach(function(s){var r=E('div','tr'),l=E('span'),sw=E('i','sw'+(s.dash?' d':''));sw.style.borderTopColor=s.c;l.append(sw,document.createTextNode(' '+s.l));r.append(l,E('b','mono',o.fmt(p[s.k])));tip.appendChild(r)});
  var tw=tip.offsetWidth;tip.style.left=(x>st.W/2?Math.max(4,x-tw-12):Math.min(st.W-tw-4,x+12))+'px'}
 function at(x){var t=st.t0+(x-PADL)/(st.W-PADL-PADR)*(st.t1-st.t0),b=-1,bd=1e18;st.pts.forEach(function(p,i){if(p.seed||p.t<st.t0)return;var d=Math.abs(p.t-t);if(d<bd){bd=d;b=i}});st.ci=b;drawCur()}
 plot.addEventListener('pointermove',function(e){at(e.clientX-svg.getBoundingClientRect().left)});
 plot.addEventListener('pointerleave',function(){st.ci=-1;drawCur()});
 plot.addEventListener('blur',function(){st.ci=-1;drawCur()});
 plot.addEventListener('keydown',function(e){if(e.key==='ArrowLeft'||e.key==='ArrowRight'){e.preventDefault();var d=e.key==='ArrowLeft'?-1:1,i=st.ci<0?(d<0?st.pts.length-1:0):clamp(st.ci+d,0,st.pts.length-1);st.ci=i;drawCur()}else if(e.key==='Escape'){st.ci=-1;drawCur()}});
 return{draw:draw,width:function(){return svg.clientWidth}}}

/* one square per event, oldest first, flagged kinds get a mark */
function squares(host,items,cfg){
 host.replaceChildren();
 items.forEach(function(it){var s=E('span','sqe');s.style.background=cfg.color(it);if(cfg.flag&&cfg.flag(it))s.classList.add('fl');s.title=cfg.label(it);host.appendChild(s)})}

function spark(w,h){var s=V('svg',{'class':'spark',viewBox:'0 0 '+w+' '+h,'aria-hidden':'true'});var p=V('polyline',{'vector-effect':'non-scaling-stroke'});s.appendChild(p);s._p=p;s._w=w;s._h=h;return s}
function sparkSet(s,arr,floor){var v=arr.slice(-40),w=s._w,h=s._h;if(v.length<2){A(s._p,'points','');return}
 var mx=Math.max(floor||1,Math.max.apply(null,v)),pts=[];
 v.forEach(function(r,i){if(r<0)return;pts.push((i/(v.length-1)*w).toFixed(1)+','+(h-1-clamp(r/mx,0,1)*(h-2)).toFixed(1))});A(s._p,'points',pts.join(' '))}

function icon(name){var p={ov:'M2 8.5 8 3l6 5.5V14H2z',se:'M2 3h12M2 8h12M2 13h12',pl:'M8 8a3 3 0 1 0 0-6 3 3 0 0 0 0 6zM2.5 14c.5-3 2.8-4.5 5.5-4.5s5 1.500 5.500 4.500',tr:'M2 12l4-5 3 3 5-7',bn:'M8 14A6 6 0 1 0 8 2a6 6 0 0 0 0 12zM3.800 3.800l8.400 8.400',rl:'M3 4h10v3H3zM3 9h10v3H3zM5 5.500h.01M5 10.500h.01',nk:'M3 3h10v10H3zM6 7h4M6 10h4'};
 var s=V('svg',{viewBox:'0 0 16 16','aria-hidden':'true'});s.appendChild(V('path',{d:p[name]||p.ov}));return s}
function navIcons(){document.querySelectorAll('.nav button[data-i]').forEach(function(b){b.insertBefore(icon(b.dataset.i),b.firstChild)})}

)PG")+
      std::string(R"PG(return{$:$,E:E,V:V,T:T,A:A,clamp:clamp,dur:dur,num:num,rate:rate,bps:bps,pps:pps,MASK:MASK,C1:C1,C2:C2,key:key,toast:toast,syncList:syncList,poller:poller,confirm:confirm,wireDialog:wireDialog,nav:nav,lineChart:lineChart,squares:squares,spark:spark,sparkSet:sparkSet,navIcons:navIcons}
})();
)PG");
  return text;
}

// Content-Security-Policy and the other headers an admin page is served with: no
// remote loads, no framing, no form posts, requests only to the page's own origin.
inline const char* SecurityHeaders() {
  return "Content-Security-Policy: default-src 'none'; script-src 'unsafe-inline'; "
         "style-src 'unsafe-inline'; img-src data:; connect-src 'self'; base-uri 'none'; "
         "form-action 'none'; frame-ancestors 'none'\r\n"
         "X-Content-Type-Options: nosniff\r\nCache-Control: no-store\r\n"
         "Referrer-Policy: no-referrer";
}

// One document: shared style, the page's own style and body, the shared library, the
// page script.
inline std::string Page(const char* title, const std::string& css, const std::string& body,
                        const std::string& script) {
  std::string doc = "<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
      "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">\n"
      "<meta name=\"color-scheme\" content=\"dark\">\n<title>";
  doc += title;
  doc += "</title>\n<style>\n" + Css() + css + "</style></head><body>\n" + body + "<script>\n" +
         Lib() + "</script>\n<script>\n" + script + "</script></body></html>\n";
  return doc;
}

}  // namespace larecomp::online::admin_ui
