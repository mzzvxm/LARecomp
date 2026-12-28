// Admin page of the relay: sidebar, overview ring, tables, traffic charts and a details
// column. Served as-is to the loopback panel; it reads /api/state and calls the kick,
// ban, unban, name and say routes. Text from players is only ever set with textContent or
// DOM attributes, never as markup.
#pragma once

#include <string>

#include "../admin_ui.h"

namespace larecomp::relay {

namespace dashboard_detail {

// Relay-only style.
inline const std::string& Css() {
  static const std::string text =
      std::string(R"PG(.ovg{display:grid;grid-template-columns:minmax(0,1.35fr) minmax(0,1fr);gap:14px;align-items:start}
.col{display:grid;gap:14px;min-width:0}
.trg{display:grid;grid-template-columns:repeat(2,minmax(0,1fr));gap:14px}
.trg .card:first-child{grid-column:1/-1}
#topo{display:block;width:100%}
.arc{fill:none;stroke-linecap:butt;cursor:pointer}
.arc.k-mesh,.arc.k-direct{stroke:var(--ok)}.arc.k-star{stroke:var(--bad)}.arc.k-partial{stroke:var(--warn)}.arc.k-wait,.arc.k-quiet{stroke:var(--t3)}
.arc.dim{opacity:.35}
.arc:hover,.arc.on{stroke-width:9}
.e1,.e2,.es{fill:none;stroke-linecap:round}
.e2{stroke:#8a8a8a;opacity:.55}.e1{stroke:#8a8a8a;opacity:.55;stroke-dasharray:3 4}
.es{stroke:var(--c1);opacity:1}
#topo.has-sel .e1,#topo.has-sel .e2{opacity:.14}
.nd{cursor:pointer}
.nd .body{fill:var(--bg);stroke-width:2}
.nd .ring{fill:none;stroke:transparent;stroke-width:2}
.nd.sel .ring{stroke:var(--tx)}
.nd.dim{opacity:.3}
.nd.idle .body{stroke-dasharray:2 2}
.nd text{fill:var(--t2);font-size:11px;pointer-events:none}
.nd:hover text,.nd.sel text{fill:var(--tx)}
.nd:focus-visible .ring{stroke:#fff}
#topo.snap .nd{transition:none}
.nd{transition:transform .5s}
.hubn{fill:var(--tx);font:500 30px var(--mono);text-anchor:middle}
.hubs{fill:var(--t2);font-size:12px;text-anchor:middle}
.rtt-g{color:var(--ok)}.rtt-y{color:var(--warn)}.rtt-r{color:var(--bad)}
td .hostg{display:inline-block;width:7px;height:7px;background:var(--c1);transform:rotate(45deg);margin-right:8px;vertical-align:middle}
td .gap{display:inline-block;width:7px;margin-right:8px}
.insp .big{padding:12px 14px;display:flex;gap:6px;flex-direction:column}
.insp .big .nm{font-size:16px;font-weight:600;overflow-wrap:anywhere}
.mem{display:grid;gap:0;padding:0 0 8px}
.mem button{display:flex;align-items:center;gap:8px;width:100%;text-align:left;background:none;border:0;padding:5px 14px}
.mem button:hover{background:var(--s2)}
.mem .r{margin-left:auto}
.rttbox{padding:2px 14px 12px}
.rttbox svg{width:100%;height:70px;display:block}
.rttbox polyline{fill:none;stroke:var(--c1);stroke-width:1.6;stroke-linejoin:round}
.rttbox .grid{stroke:var(--ln)}
ul.bans{list-style:none;margin:0;padding:0}
ul.bans li{display:flex;align-items:center;justify-content:space-between;padding:6px 0;border-bottom:1px solid var(--ln)}
ul.bans li:last-child{border-bottom:0}
@media(max-width:1180px){.ovg{grid-template-columns:minmax(0,1fr)}}
.say{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.say input{flex:1 1 100%}
.say select{flex:1;min-width:0;background:var(--s1);border:1px solid var(--ln2);border-radius:6px;padding:3px 6px}
#sayCount.over{color:var(--bad)}
.sayhint{font-size:12px;margin-top:-6px;padding-bottom:6px}
@media(max-width:760px){.trg{grid-template-columns:minmax(0,1fr)}.strip{grid-template-columns:repeat(2,minmax(0,1fr))}}

.talk{display:flex;align-items:flex-end;gap:3px;height:120px}
.talk i{flex:1;min-width:4px;max-width:28px;background:var(--t3);border-radius:2px 2px 0 0;min-height:2px;cursor:pointer}
.talk i.h{background:var(--c1)}
.talk i.s{background:var(--tx)}
.talk i:hover{background:var(--c2)}

.ph{fill:none;stroke:var(--ln2);stroke-width:1.5;stroke-dasharray:3 7}
)PG");
  return text;
}

// Relay page body.
inline const std::string& Body() {
  static const std::string text =
      std::string(R"PG(<div class="app" id="app">
<aside class="side">
 <div class="brand"><b id="srvName">Relay</b><span id="subline">relay panel</span></div>
 <nav class="nav" aria-label="Sections">
  <button type="button" data-v="ov" data-i="ov">Overview</button>
  <button type="button" data-v="se" data-i="se">Sessions<span class="n" id="nSe"></span></button>
  <button type="button" data-v="pl" data-i="pl">Players<span class="n" id="nPl"></span></button>
  <button type="button" data-v="tr" data-i="tr">Traffic</button>
  <button type="button" data-v="bn" data-i="bn">Bans<span class="n" id="nBn"></span></button>
 </nav>
 <div class="foot">
  <span class="st conn" id="conn" data-s="off">Connecting</span>
  <button type="button" class="btn sm ipt" id="ipToggle" aria-pressed="false">Addresses hidden</button>
 </div>
</aside>
<main class="center">
 <header class="top">
  <h1 id="vTitle">Overview</h1><span class="sub" id="why"></span>
  <div class="r">
   <div class="seg" id="winSeg" role="group" aria-label="Chart window"><button type="button" data-w="60" aria-pressed="false">1 min</button><button type="button" data-w="300" aria-pressed="true">5 min</button><button type="button" data-w="900" aria-pressed="false">15 min</button></div>
   <button type="button" class="btn sm ipt ponly" aria-pressed="false">Addresses hidden</button><button type="button" class="btn sm" id="renameBtn">Rename relay</button>
  </div>
 </header>
 <form class="top" id="nameForm" hidden>
  <label for="nameIn" class="mut">Relay name</label>
  <input type="text" id="nameIn" maxlength="47" autocomplete="off" style="flex:1;max-width:320px">
  <button class="btn pri sm" type="submit">Save</button><button class="btn sm" type="button" id="nameCancel">Cancel</button>
 </form>
 <div class="view">
  <div class="banner" id="banner" hidden></div>
  <div id="gate"></div>
  <div id="live" hidden>
   <section data-view="ov" class="view" style="padding:0">
    <div class="card"><div class="strip" id="kpis"></div></div>
    <div class="ovg">
     <div class="card dark"><div class="hd"><h2>Sessions on the ring</h2><span class="sub" id="ringHint"></span><div class="r leg" id="ringLeg"></div></div>
      <div class="bd" id="topoBox"><svg id="topo" role="group" aria-label="Players grouped by session, with the links between them"></svg></div></div>
     <div class="col">
      <form class="card flat" id="sayForm"><div class="hd"><h2>Message players</h2><span class="sub">Shown in chat as SERVER</span><span class="r mono dim" id="sayCount">0 / 240</span></div>
       <div class="bd say"><input type="text" id="sayIn" aria-label="Message" autocomplete="off"><select id="sayTo" aria-label="Send to"><option value="">Everyone</option></select><button type="submit" class="btn pri sm" id="sayGo" disabled>Send</button></div>
       <div class="dim sayhint">Letters, numbers and simple punctuation only: the game's font has nothing else.</div>
       <div class="mut" id="sayOut" role="status" aria-live="polite"></div></form>
      <div class="card flat"><div class="hd"><h2>Players</h2><div class="r leg" id="lgPlayers"></div></div><div class="bd" id="cPlayers"></div></div>
      <div class="card flat"><div class="hd"><h2>Recent events</h2><span class="sub" id="evHint"></span></div>
       <div class="bd"><div class="sqs" id="events" role="img" aria-label="Recent joins, leaves and drop bursts, oldest first"></div>
       <div class="leg" style="margin-top:8px"><span><i class="sq" style="background:var(--c1)"></i>Join</span><span><i class="sq" style="background:var(--c2)"></i>Leave</span><span><i class="sq" style="background:var(--bad)"></i>Drop burst</span></div></div></div>
     </div>
    </div>
   </section>
   <section data-view="se" hidden><div class="card tbl-cards flat"><div class="hd"><h2>Sessions</h2><span class="sub" id="roomHint"></span></div><div class="tw"><table><thead><tr><th scope="col">Session</th><th scope="col">Players</th><th scope="col">Link</th><th scope="col">Game</th><th scope="col">Host</th></tr></thead><tbody id="rooms"></tbody></table></div><div id="roomEmpty"></div></div></section>
   <section data-view="pl" hidden><div class="card tbl-cards flat"><div class="hd"><h2>Players</h2><span class="sub" id="plHint"></span>
    <div class="r"><button type="button" class="btn sm" id="roomChip" hidden></button><input type="search" id="q" placeholder="Search name, XUID, session" aria-label="Search players" style="width:230px;max-width:100%"></div></div>
    <div class="tw" id="tw"><table><thead><tr id="thead"></tr></thead><tbody id="tbody"></tbody></table></div><div id="plEmpty"></div></div></section>
   <section data-view="tr" hidden><div class="trg" id="charts"></div><div class="card flat" style="grid-column:1/-1"><div class="hd"><h2>Throughput per player</h2><span class="sub" id="talkHint"></span><div class="r"><button type="button" class="btn sm" id="tableBtn">View charts as table</button></div></div><div class="bd"><div class="talk" id="talk" role="img" aria-label="Combined in and out rate of each player, busiest first"></div></div></div></section>
   <section data-view="bn" hidden>
    <div class="card"><div class="hd"><h2>Banned and kicked</h2><span class="sub">A kick ends by itself. A banned player stays out until you unban them, their address for a week</span></div><div class="bd" id="banList"></div>
     <div class="bd" style="border-top:1px solid var(--ln);display:flex;gap:8px;flex-wrap:wrap;align-items:center"><label for="banIn" class="mut">Ban an address</label><input type="text" id="banIn" placeholder="203.0.113.7" autocomplete="off" inputmode="decimal" style="width:170px"><button type="button" class="btn dng sm" id="banAdd">Ban...</button></div></div>
   </section>
  </div>
 </div>
</main>
<aside class="insp idle" id="insp" aria-label="Details"></aside>
</div>
<dialog id="dlg" aria-labelledby="dlgT"><div class="in"><h2 id="dlgT"></h2><div id="dlgB"></div><div class="row"><button type="button" class="btn" id="dlgNo">Cancel</button><button type="button" class="btn" id="dlgYes"></button></div></div></dialog>
<dialog id="tdlg" class="wide" aria-labelledby="tdT"><div class="in"><h2 id="tdT">Last 40 samples</h2><div class="tw" style="max-height:60vh"><table><thead><tr id="tdh"></tr></thead><tbody id="tdb"></tbody></table></div><div class="row"><button type="button" class="btn" id="tdClose">Close</button></div></div></dialog>
<div class="toast" id="toast" role="status" aria-live="polite"></div>
)PG");
  return text;
}

// Relay page script.
inline const std::string& Script() {
  static const std::string text =
      std::string(R"PG((function(){
var $=UI.$,E=UI.E,V=UI.V,T=UI.T,A=UI.A,clamp=UI.clamp,dur=UI.dur,num=UI.num,rate=UI.rate,bps=UI.bps,pps=UI.pps,MASK=UI.MASK;
var KEY=UI.key('relayKey');
function api(p,q){var u=p+'?key='+encodeURIComponent(KEY);for(var k in q)u+='&'+k+'='+encodeURIComponent(q[k]);return u}
function rttc(r){return r<0?'u':r<80?'g':r<160?'y':'r'}
var RTTCOL={g:'#4cc38a',y:'#e0b341',r:'#ef5b53',u:'#7a7a7a'};

var S={d:null,prev:null,hist:[],pl:new Map(),win:300,showIp:false,sel:null,room:null,sort:{k:'room',dir:1},q:'',conn:'loading',lastOk:0,peers:[],roomInfo:new Map(),edges:new Set(),dirs:new Set(),draining:false,stale:false,events:[],sids:null,hov:null};
var HMAX=900,EMAX=160;

/* ---------- ingest ---------- */
function ingest(d){
 var prev=S.d,u=d.uptime_ms;S.stale=!!d.stale;
 var L=d.list||[];S.peers=L;S.draining=!!d.draining;
 var rooms=new Map();
 L.forEach(function(p){var r=rooms.get(p.room);if(!r){r={id:p.room,mem:[]};rooms.set(p.room,r)}r.mem.push(p)});
 var edgeAny=new Set(),dirs=new Set();
 (d.edges||[]).forEach(function(e){dirs.add(e.f+'>'+e.t);edgeAny.add(e.f<e.t?e.f+'|'+e.t:e.t+'|'+e.f)});
 S.edges=edgeAny;S.dirs=dirs;
 var info=new Map();
 rooms.forEach(function(r){
  var live=r.mem.filter(function(p){return p.host_state==='active'});
  var h=live[0]||r.mem.find(function(p){return p.is_host})||r.mem[0];
  var n=r.mem.length,pairs=0,cov=0,gp=0,gc=0,hp=0,hc=0;
  for(var i=0;i<n;i++)for(var j=i+1;j<n;j++){var a=r.mem[i],b=r.mem[j];
   var k=a.vip<b.vip?a.vip+'|'+b.vip:b.vip+'|'+a.vip,c=edgeAny.has(k)?1:0;
   var ah=a.host_state==='active',bh=b.host_state==='active';pairs++;cov+=c;
   if(!ah&&!bh){gp++;gc+=c}else{hp++;hc+=c}}
  var st,s,txt;
  if(n<2){st='wait';s='off';txt='Waiting for players'}
  else if(!cov){st='quiet';s='off';txt='No game data yet'}
  else if(n===2){st='direct';s='ok';txt='Direct link'}
  else if(cov/pairs>=.8){st='mesh';s='ok';txt='Full mesh'}
  else if(gp&&gc/gp<.25&&hc/Math.max(hp,1)>=.5){st='star';s='bad';txt='Star: guests cannot see each other'}
  else{st='partial';s='warn';txt='Partial mesh '+Math.round(100*cov/pairs)+'%'}
  info.set(r.id,{id:r.id,mem:r.mem,live:live,host:h,n:n,max:h?h.max:0,st:st,s:s,txt:txt,name:h?(h.is_host&&h.name?h.name:h.gamertag):'?'})});
 S.roomInfo=info;
 var dt=prev&&u>prev.uptime_ms?(u-prev.uptime_ms)/1000:0,live=new Set();
 L.forEach(function(p){live.add(p.sid);var m=S.pl.get(p.sid);
  if(!m){m={rtt:[],u:u,rxb:p.rx_bytes||0,txb:p.tx_bytes||0,rxp:p.rx_pkts,txp:p.tx_pkts,inB:0,outB:0,inP:0,outP:0};S.pl.set(p.sid,m)}
  if(u>m.u){var q=(u-m.u)/1000;
   if(p.rx_pkts>=m.rxp&&p.tx_pkts>=m.txp){m.inB=((p.rx_bytes||0)-m.rxb)/q;m.outB=((p.tx_bytes||0)-m.txb)/q;m.inP=(p.rx_pkts-m.rxp)/q;m.outP=(p.tx_pkts-m.txp)/q}
   m.u=u;m.rxb=p.rx_bytes||0;m.txb=p.tx_bytes||0;m.rxp=p.rx_pkts;m.txp=p.tx_pkts;
   m.rtt.push(p.rtt);if(m.rtt.length>120)m.rtt.shift()}
  else if(!m.rtt.length)m.rtt.push(p.rtt)});
 // events come from the difference between two snapshots
 var sids=new Map();L.forEach(function(p){sids.set(p.sid,p.gamertag)});
 if(prev&&u>=prev.uptime_ms&&S.sids){
  sids.forEach(function(g,sid){if(!S.sids.has(sid))S.events.push({t:u,k:'join',l:g+' joined'})});
  S.sids.forEach(function(g,sid){if(!sids.has(sid))S.events.push({t:u,k:'leave',l:g+' left'})});
  var dd=(d.drop_src||0)+(d.drop_dst||0)+(d.drop_rate||0)+(d.sendfail||0)-((prev.drop_src||0)+(prev.drop_dst||0)+(prev.drop_rate||0)+(prev.sendfail||0));
  if(dd>0)S.events.push({t:u,k:'drop',l:dd+' packet'+(dd>1?'s':'')+' dropped'});
  if(S.events.length>EMAX)S.events.splice(0,S.events.length-EMAX)}
 else if(prev&&u<prev.uptime_ms)S.events.length=0;
 S.sids=sids;
 S.pl.forEach(function(m,k){if(!live.has(k))S.pl.delete(k)});
 if(prev&&u<prev.uptime_ms){S.hist.length=0}
 else if(prev&&dt>0){
  var s={t:u,players:d.peers,rx:(d.rx-prev.rx)/dt,rel:(d.relayed-prev.relayed)/dt,
   bin:((d.bytes_in||0)-(prev.bytes_in||0))/dt,bout:((d.bytes_out||0)-(prev.bytes_out||0))/dt,
   dRoute:((d.drop_src||0)+(d.drop_dst||0)-(prev.drop_src||0)-(prev.drop_dst||0))/dt,
   dRate:((d.drop_rate||0)-(prev.drop_rate||0))/dt,fail:(d.sendfail-prev.sendfail)/dt,gap:dt>6};
  ['rx','rel','bin','bout','dRoute','dRate','fail'].forEach(function(k){if(s[k]<0)s[k]=0});
  S.hist.push(s);if(S.hist.length>HMAX)S.hist.shift()}
 else if(!prev){S.hist.push({t:u,players:d.peers,rx:0,rel:0,bin:0,bout:0,dRoute:0,dRate:0,fail:0,gap:false,seed:true})}
 S.d=d;
}

/* ---------- header and strip ---------- */
function last(){return S.hist.length?S.hist[S.hist.length-1]:null}
function medianRtt(){var r=S.peers.map(function(p){return p.rtt}).filter(function(x){return x>=0}).sort(function(a,b){return a-b});return r.length?{med:r[r.length>>1],max:r[r.length-1]}:null}
function renderHeader(){
 var d=S.d,c=$('#conn'),why=$('#why'),s='off',txt='Connecting',w='';
 if(S.conn==='key'){s='bad';txt='Key rejected';w='The admin key in the address is missing or wrong.'}
 else if(S.conn==='offline'){s='bad';txt='Offline';w=d?'No answer for '+dur(Date.now()-S.lastOk)+'. Retrying.':''}
 else if(d){var h=last(),m=medianRtt(),pr=[];
  if(S.draining){s='warn';txt='Draining';w='Not listed any more; the relay exits when the last player leaves.'}
  else{if(h&&h.fail>0.5)pr.push('send failures');if(h&&h.dRate>5)pr.push('rate-limited packets');if(m&&m.med>=160)pr.push('high round trip');if(S.stale)pr.push('slow snapshots');
   if(pr.length){s='warn';txt='Degraded';w='Watch: '+pr.join(', ')+'.'}else{s='ok';txt='Healthy';w=S.peers.length?'Relaying '+S.peers.length+(S.peers.length>1?' players.':' player.'):'Waiting for players.'}}}
 A(c,'data-s',s);T(c,txt);T(why,w);
 if(d){var nm=d.name||'';T($('#srvName'),nm||'Unnamed relay');T($('#subline'),'up '+dur(d.uptime_ms));
  document.title=(S.peers.length?'('+S.peers.length+') ':'')+(nm||'Relay')+' - relay panel'}else document.title='Relay panel';
 T($('#nPl'),d?S.peers.length:'');
 var ns=0;S.roomInfo.forEach(function(r){if(r.n>1||r.live.length)ns++});T($('#nSe'),d?ns:'');T($('#nBn'),d&&d.banned&&d.banned.length?d.banned.length:'');
}
var kdefs=[['players','Players'],['rooms','Sessions'],['pps','Packets relayed'],['tp','Throughput'],['rtt','Round trip'],['drops','Drops']];
function buildKpis(){var b=$('#kpis');kdefs.forEach(function(k){var c=E('div');c.id='k_'+k[0];var v=E('div','v');v.append(E('span'),E('small'));if(SPK[k[0]]){c._sp=UI.spark(56,20);v.appendChild(c._sp)}c.append(E('div','k',k[1]),v,E('div','s'));b.appendChild(c)})}
var SPK={players:['players'],pps:['rel'],tp:['bin','bout'],drops:['dRoute','dRate']};
function setK(id,v,u,sub){var c=$('#k_'+id);T(c.querySelector('.v span'),v);T(c.querySelector('.v small'),u||'');T(c.querySelector('.s'),sub||'')}
function renderKpis(){
 var d=S.d;if(!d)return;var h=last()||{},shown=0,act=0;
 S.roomInfo.forEach(function(r){if(r.live.length)act++;if(r.n>1||r.live.length)shown++});
 setK('players',d.peers,'',d.hosts_active+' hosting, '+(d.pending||0)+' joining');
 setK('rooms',shown,'',act+' with a live host');
 setK('pps',rate(h.rel||0),'/s',num(d.relayed)+' since start');
 var tp=bps((h.bin||0)+(h.bout||0)).split(' ');setK('tp',tp[0],tp[1]||'','in '+bps(h.bin||0)+', out '+bps(h.bout||0));
 var m=medianRtt();setK('rtt',m?m.med:'-',m?'ms':'',m?'worst '+m.max+' ms':'no samples');
 setK('drops',rate((h.dRoute||0)+(h.dRate||0)),'/s','send failures '+d.sendfail);
 for(var id in SPK){var sp=$('#k_'+id)._sp;if(sp)UI.sparkSet(sp,S.hist.slice(-60).map(function(x){return SPK[id].reduce(function(a,k){return a+(x[k]||0)},0)}),id==='players'?4:id==='drops'?4:20)}
}

/* ---------- charts ---------- */
var CH=[
 {id:'players',host:'#cPlayers',title:'Players',fmt:function(v){return String(Math.round(v))},step:true,int:true,min:4,h:110,series:[{k:'players',l:'Players',c:UI.C1}]},
 {id:'pps',title:'Packets per second',fmt:function(v){return pps(v)},min:20,series:[{k:'rx',l:'Received',c:UI.C1},{k:'rel',l:'Relayed',c:UI.C2,dash:true}]},
 {id:'tp',title:'Throughput',fmt:bps,min:4096,series:[{k:'bin',l:'In',c:UI.C1},{k:'bout',l:'Out',c:UI.C2,dash:true}]},
 {id:'drops',title:'Dropped packets per second',fmt:function(v){return pps(v)},min:4,series:[{k:'dRoute',l:'No route',c:UI.C1},{k:'dRate',l:'Rate limited',c:UI.C2,dash:true}]}
];
function buildCharts(){
 var box=$('#charts');
 CH.forEach(function(c){
  var host;
  if(c.host){host=$(c.host)}else{var card=E('div','card flat'),hd=E('div','hd'),lg=E('div','r leg');hd.append(E('h2','',c.title),lg);host=E('div','bd');card.append(hd,host);box.appendChild(card);c.lg=lg}
  if(!c.lg)c.lg=$('#lgPlayers');
  c.vals=c.series.map(function(s){var sp=E('span'),sw=E('i','sw'+(s.dash?' d':''));sw.style.borderTopColor=s.c;var b=E('b','','-');sp.append(sw,document.createTextNode(s.l+' '),b);c.lg.appendChild(sp);return b});
  c.o=UI.lineChart(host,{title:c.title,series:c.series,fmt:c.fmt,step:c.step,int:c.int,min:c.min,h:c.h,padl:c.id==='tp'?58:46,onDraw:function(p){c.series.forEach(function(s,i){T(c.vals[i],p?c.fmt(p[s.k]):'-')})}})});
}
function drawCharts(){var v=$('[data-view=ov]').hidden&&$('[data-view=tr]').hidden;if(v)return;CH.forEach(function(c){var hv=c.host?!$('[data-view=ov]').hidden:!$('[data-view=tr]').hidden;if(hv)c.o.draw(S.hist,S.win*1000)})}

/* ---------- events ---------- */
function renderEvents(){
 var ev=S.events.slice(-120);
 UI.squares($('#events'),ev,{color:function(e){return e.k==='join'?'var(--c1)':e.k==='leave'?'var(--c2)':'var(--bad)'},flag:function(e){return e.k==='drop'},label:function(e){return Math.round((S.d.uptime_ms-e.t)/1000)+' s ago: '+e.l}});
 T($('#evHint'),ev.length?ev.length+' since this page opened':'Nothing yet. Joins, leaves and drops appear here.')
}

/* ---------- ring ---------- */
var topo={built:false,nodes:new Map(),lastW:0};
function buildTopo(){
 var svg=$('#topo');topo.gArc=V('g');topo.gE=V('g');topo.e2=V('path',{'class':'e2'});topo.e1=V('path',{'class':'e1'});topo.es=V('path',{'class':'es'});
 topo.gE.append(topo.e2,topo.e1,topo.es);topo.gN=V('g');topo.hn=V('text',{'class':'hubn'});topo.hs=V('text',{'class':'hubs'});topo.empty=V('text',{'class':'hubs'});topo.ph=V('circle',{'class':'ph'});
 svg.append(topo.ph,topo.gArc,topo.gE,topo.hn,topo.hs,topo.gN,topo.empty);topo.built=true;
 if(window.ResizeObserver){new ResizeObserver(function(){drawTopo();drawCharts()}).observe($('#topoBox'))}
}
function nodeEl(){
 var g=V('g',{'class':'nd',tabindex:'0',role:'button'});
 var ring=V('circle',{'class':'ring',r:14}),body=V('circle',{'class':'body',r:7}),dia=V('rect',{'class':'body',x:-7,y:-7,width:14,height:14,transform:'rotate(45)'});
 var lab=V('text'),ttl=V('title');g.append(ring,body,dia,lab,ttl);g._r={body:body,dia:dia,lab:lab,ttl:ttl};
 g.addEventListener('click',function(){pick('p',g._sid)});
 g.addEventListener('keydown',function(e){if(e.key==='Enter'||e.key===' '){e.preventDefault();pick('p',g._sid)}});
 g.addEventListener('pointerenter',function(){S.hov=g._sid;drawTopo()});g.addEventListener('pointerleave',function(){S.hov=null;drawTopo()});
)PG")+
      std::string(R"PG( g.addEventListener('focus',function(){S.hov=g._sid;drawTopo()});g.addEventListener('blur',function(){S.hov=null;drawTopo()});return g}
function drawTopo(){
 if(!topo.built||$('[data-view=ov]').hidden)return;var box=$('#topoBox'),L=S.peers,svg=$('#topo');
 var W=box.clientWidth||600,n=L.length,snap=W!==topo.lastW;topo.lastW=W;if(snap)svg.classList.add('snap');var fresh=[];
 var rot=n>14&&W>=520,H=Math.round(clamp(W*(rot?.95:.8),300,rot?600:480));if(W<520)H=Math.round(clamp(W,300,420));if(!n)H=240;
 A(svg,'viewBox','0 0 '+W+' '+H);svg.style.height=H+'px';
 topo.empty.textContent=n?'':'A session appears here when a host starts a game.';A(topo.empty,'x',W/2);A(topo.empty,'y',H/2+50);
 var showLab=W>=520||n<=8,mL=showLab?(W>=520?112:70):26,mV=showLab?26:24;if(rot)mL=mV=100;
 var R=Math.max(40,Math.min(W/2-mL,H/2-mV)),cx=W/2,cy=H/2;
 var groups=Array.from(S.roomInfo.values()).sort(function(a,b){return b.n-a.n||(a.id<b.id?-1:1)});
 var order=groups.map(function(g){return{g:g,m:g.mem.slice().sort(function(a,b){var ha=a.host_state==='active'?0:1,hb=b.host_state==='active'?0:1;return ha-hb||(a.vip<b.vip?-1:1)})}});
 var gap=n>1?.9:0,slots=n+gap*order.length,pos=new Map(),arcs=[],k=0;
 order.forEach(function(o){var a0=k;o.m.forEach(function(p){var ang=2*Math.PI*(k+.5+gap/2)/slots-Math.PI/2;if(n===1)ang=-Math.PI/2;pos.set(p.vip,{x:cx+Math.cos(ang)*R,y:cy+Math.sin(ang)*R,a:ang,p:p});k++});
  arcs.push({g:o.g,a0:2*Math.PI*(a0+gap/2)/slots-Math.PI/2-.012,a1:2*Math.PI*(k+gap/2)/slots-Math.PI/2+.012});k+=gap});
 topo.gArc.replaceChildren();
 arcs.forEach(function(r){var rr=R-24,a0=r.a0,a1=r.a1;if(n===1){a0=-Math.PI/2-.2;a1=-Math.PI/2+.2}
  var x0=cx+Math.cos(a0)*rr,y0=cy+Math.sin(a0)*rr,x1=cx+Math.cos(a1)*rr,y1=cy+Math.sin(a1)*rr,large=(a1-a0)>Math.PI?1:0;
  var on=S.sel&&S.sel.t==='r'&&S.sel.id===r.g.id,dim=S.room!=null&&S.room!==r.g.id;
  var p=V('path',{'class':'arc k-'+r.g.st+(on?' on':'')+(dim?' dim':''),'stroke-width':6,d:'M'+x0.toFixed(1)+' '+y0.toFixed(1)+'A'+rr+' '+rr+' 0 '+large+' 1 '+x1.toFixed(1)+' '+y1.toFixed(1),tabindex:'0',role:'button','aria-label':'Session '+r.g.name+', '+r.g.n+' players, '+r.g.txt});
  var t=V('title');t.textContent=r.g.name+': '+r.g.n+(r.g.max?'/'+r.g.max:'')+' players, '+r.g.txt;p.appendChild(t);
  p.addEventListener('click',function(){pick('r',r.g.id)});p.addEventListener('keydown',function(e){if(e.key==='Enter'||e.key===' '){e.preventDefault();pick('r',r.g.id)}});
  topo.gArc.appendChild(p)});
 var selP=S.sel&&S.sel.t==='p'?S.sel.id:null,focus=S.hov||selP,fp=focus?S.peers.find(function(p){return p.sid===focus}):null;
 var d2='',d1='',ds='',seen=new Set();
 (S.d?S.d.edges||[]:[]).forEach(function(e){var a=pos.get(e.f),b=pos.get(e.t);if(!a||!b||a===b)return;
  var key=e.f<e.t?e.f+'|'+e.t:e.t+'|'+e.f;if(seen.has(key))return;seen.add(key);
  var two=S.dirs.has(e.f+'>'+e.t)&&S.dirs.has(e.t+'>'+e.f),mx=(a.x+b.x)/2,my=(a.y+b.y)/2,bend=n<=8?.85:.3,qx=cx+(mx-cx)*bend,qy=cy+(my-cy)*bend;
  var seg='M'+a.x.toFixed(1)+' '+a.y.toFixed(1)+'Q'+qx.toFixed(1)+' '+qy.toFixed(1)+' '+b.x.toFixed(1)+' '+b.y.toFixed(1);
  if(fp&&(a.p===fp||b.p===fp))ds+=seg;else if(two)d2+=seg;else d1+=seg});
 var sw=n>=20?1:n>=10?1.3:1.7;
 A(topo.e2,'d',d2||'M0 0');A(topo.e1,'d',d1||'M0 0');A(topo.es,'d',ds||'M0 0');A(topo.e2,'stroke-width',sw);A(topo.e1,'stroke-width',sw);A(topo.es,'stroke-width',sw+1.2);
 svg.classList.toggle('has-sel',!!fp);
 var seenN=new Set();
 L.forEach(function(p){var o=pos.get(p.vip);if(!o)return;seenN.add(p.sid);
  var g=topo.nodes.get(p.sid);if(!g){g=nodeEl();g.style.transition='none';fresh.push(g);topo.nodes.set(p.sid,g);topo.gN.appendChild(g)}
  g._sid=p.sid;var host=p.host_state==='active',idle=p.host_state==='idle';
  var tr='translate('+o.x.toFixed(1)+' '+o.y.toFixed(1)+')';if(g.getAttribute('transform')!==tr)g.setAttribute('transform',tr);
  var cls='nd'+(host?' host':'')+(idle?' idle':'')+(selP===p.sid?' sel':'')+(S.room!=null&&S.room!==p.room?' dim':'');if(g.getAttribute('class')!==cls)g.setAttribute('class',cls);
  var col=RTTCOL[rttc(p.rtt)],r=g._r;r.body.style.display=(host||idle)?'none':'';r.dia.style.display=(host||idle)?'':'none';A(r.body,'stroke',col);A(r.dia,'stroke',col);
  var show=showLab&&n<=40,cs=Math.cos(o.a),sn=Math.sin(o.a),off=15;
  r.lab.style.display=(show||selP===p.sid||S.hov===p.sid)?'':'none';
  var lim=rot?13:15,txt=p.gamertag.length>lim?p.gamertag.slice(0,lim-1)+'\u2026':p.gamertag;T(r.lab,txt);
  if(rot){var dg=o.a*180/Math.PI;A(r.lab,'transform','rotate('+(cs>=0?dg:dg+180).toFixed(1)+')');A(r.lab,'x',cs>=0?off:-off);A(r.lab,'y',4);A(r.lab,'text-anchor',cs>=0?'start':'end')}
  else{if(r.lab.hasAttribute('transform'))r.lab.removeAttribute('transform');A(r.lab,'x',cs>.25?off:cs<-.25?-off:0);A(r.lab,'y',Math.abs(cs)<=.25?(sn>0?off+8:-off):4);A(r.lab,'text-anchor',cs>.25?'start':cs<-.25?'end':'middle')}
  T(r.ttl,p.gamertag+(host?' (host)':'')+', round trip '+(p.rtt>=0?p.rtt+' ms':'unknown'));
  A(g,'aria-label',p.gamertag+(host?', host':'')+', round trip '+(p.rtt>=0?p.rtt+' milliseconds':'unknown')+'. Select for details.')});
 topo.nodes.forEach(function(g,sid){if(!seenN.has(sid)){g.remove();topo.nodes.delete(sid)}});
 if(snap||fresh.length){void svg.getBoundingClientRect();svg.classList.remove('snap');fresh.forEach(function(g){g.style.transition=''})}
 var rooms=0;S.roomInfo.forEach(function(r){if(r.n>1||r.live.length)rooms++});
 T(topo.hn,n);T(topo.hs,n?(n===1?'player':'players')+' in '+rooms+(rooms===1?' session':' sessions'):'players connected');
 A(topo.ph,'cx',W/2);A(topo.ph,'cy',H/2);A(topo.ph,'r',n?0:Math.min(W/2-24,90));
 A(topo.hn,'x',cx);A(topo.hn,'y',cy+4);A(topo.hs,'x',cx);A(topo.hs,'y',cy+24);
 T($('#ringHint'),n?'Arc length is player count':'');
}
function buildRingLegend(){var l=$('#ringLeg');[['ok','Mesh'],['warn','Partial'],['bad','Star'],['off','Waiting']].forEach(function(a){var s=E('span','st',a[1]);s.dataset.s=a[0];l.appendChild(s)});
 var h=E('span','st','Host');h.dataset.s='host';l.appendChild(h)}

/* ---------- sessions table ---------- */
function pick(t,id){S.sel=S.sel&&S.sel.t===t&&S.sel.id===id?null:{t:t,id:id};renderAll()}
function renderRooms(){
 var list=Array.from(S.roomInfo.values()).filter(function(r){return r.n>1||r.live.length}).sort(function(a,b){return b.n-a.n||(a.id<b.id?-1:1)});
 var solo=S.peers.filter(function(p){var r=S.roomInfo.get(p.room);return!(r.n>1||r.live.length)});
 T($('#roomHint'),list.length?list.length+' running':'');
 var emp=$('#roomEmpty');emp.replaceChildren();
 if(!list.length&&!solo.length){var n=E('div','note');n.append(E('h3','','No sessions running'),E('p','','A session appears when a host starts a game, or when players start trading game data.'));emp.appendChild(n)}
 var items=list.map(function(r){return{k:r.id,r:r}});if(solo.length)items.push({k:'_solo',solo:solo});
 UI.syncList($('#rooms'),items,function(i){return i.k},function(i){
  var tr=E('tr');tr.c=[];for(var j=0;j<5;j++){var td=E('td');td.dataset.l=['Session','Players','Link','Game','Host'][j];tr.c.push(td);tr.appendChild(td)}tr.c[0].className='f';
  tr.c[1].className='mono';tr.c[2].appendChild(E('span','st'));tr.c[0].appendChild(E('button','lk'));tr.c[1].appendChild(E('span'));tr.c[1].appendChild(E('span','bar'));tr.c[1].lastChild.appendChild(E('i'));tr.c[1].lastChild.style.marginLeft='8px';
  tr.addEventListener('click',function(){if(tr._rid!=null)pick('r',tr._rid)});tr.c[0].firstChild.addEventListener('keydown',function(){});return tr},
  function(tr,i){
   if(i.solo){tr._rid=null;tr.style.cursor='default';A(tr,'aria-selected','false');T(tr.c[0].firstChild,'Not in a session');tr.c[0].firstChild.disabled=true;T(tr.c[1].firstChild,i.solo.length);tr.c[1].lastChild.hidden=true;
    var st=tr.c[2].firstChild;st.dataset.s='off';T(st,'-');T(tr.c[3],'');T(tr.c[4],i.solo.slice(0,4).map(function(p){return p.gamertag}).join(', ')+(i.solo.length>4?' +'+(i.solo.length-4):''));return}
   var r=i.r;tr._rid=r.id;tr.style.cursor='';tr.c[0].firstChild.disabled=false;A(tr,'aria-selected',!!(S.sel&&S.sel.t==='r'&&S.sel.id===r.id));
   tr.c[0].firstChild.onclick=function(e){e.stopPropagation();pick('r',r.id)};
   T(tr.c[0].firstChild,r.name);T(tr.c[1].firstChild,r.n+(r.max?'/'+r.max:''));tr.c[1].lastChild.hidden=false;tr.c[1].lastChild.firstChild.style.width=(r.max?clamp(100*r.n/r.max,0,100):100)+'%';
   var st=tr.c[2].firstChild;st.dataset.s=r.s;T(st,r.txt+(r.live.length>1?' ('+r.live.length+' hosts)':''));
   var h=r.host;T(tr.c[3],h&&h.is_host?'Map '+h.map+', mode '+h.gamemode:'');T(tr.c[4],h?h.gamertag:'')})
}

/* ---------- players table ---------- */
var COLS=[{k:'name',l:'Player',cls:'f'},{k:'room',l:'Session'},{k:'rtt',l:'Round trip'},{k:'in',l:'To relay',r:1},{k:'out',l:'From relay',r:1},{k:'age',l:'Connected',r:1},{k:'ip',l:'Address',ns:1}];
function buildHead(){var tr=$('#thead');COLS.forEach(function(c){var th=E('th',c.r?'r':'');th.scope='col';
 if(c.ns)th.textContent=c.l;else{var b=E('button','',c.l);b.type='button';b.addEventListener('click',function(){S.sort=S.sort.k===c.k?{k:c.k,dir:-S.sort.dir}:{k:c.k,dir:1};renderPlayers()});th.appendChild(b)}c.th=th;tr.appendChild(th)})}
function metricOf(p,k){var m=S.pl.get(p.sid)||{};
 switch(k){case'name':return p.gamertag.toLowerCase();case'room':var r=S.roomInfo.get(p.room);return(r?r.name.toLowerCase():'')+'\u0000'+(p.host_state==='active'?'0':'1')+p.gamertag.toLowerCase();
  case'rtt':return p.rtt<0?1e9:p.rtt;case'in':return m.inB||0;case'out':return m.outB||0;case'age':return p.conn_ms}return 0}
function visible(){
 var q=S.q.trim().toLowerCase(),L=S.peers.slice();
 if(S.room!=null)L=L.filter(function(p){return p.room===S.room});
 if(q)L=L.filter(function(p){var r=S.roomInfo.get(p.room);return p.gamertag.toLowerCase().indexOf(q)>=0||p.xuid.toLowerCase().indexOf(q)>=0||p.vip.indexOf(q)>=0||(r&&r.name.toLowerCase().indexOf(q)>=0)||(S.showIp&&p.ip.indexOf(q)>=0)});
 var k=S.sort.k,dir=S.sort.dir;L.sort(function(a,b){var x=metricOf(a,k),y=metricOf(b,k);return(x<y?-1:x>y?1:0)*dir||(a.gamertag<b.gamertag?-1:1)});return L}
function renderPlayers(){
 var L=visible(),all=S.peers;
 COLS.forEach(function(c){if(c.th&&!c.ns)A(c.th,'aria-sort',S.sort.k===c.k?(S.sort.dir>0?'ascending':'descending'):'none')});
 T($('#plHint'),L.length===all.length?all.length+' connected':L.length+' of '+all.length+' shown');
 var rc=$('#roomChip');rc.hidden=S.room==null;if(S.room!=null){var ri=S.roomInfo.get(S.room);T(rc,'Session: '+(ri?ri.name:'gone')+'  x')}
 var emp=$('#plEmpty');emp.replaceChildren();$('#tw').hidden=!L.length;
 if(!all.length){var n=E('div','note');n.append(E('h3','','Nobody is connected'),E('p','','Players show up here as soon as their game registers with this relay. Check that the relay address in the game matches this server.'));emp.appendChild(n)}
 else if(!L.length){var n2=E('div','note');n2.append(E('h3','','No players match'),E('p','','Clear the search or the session filter to see everyone.'));emp.appendChild(n2)}
 UI.syncList($('#tbody'),L,function(p){return p.sid},function(p){
)PG")+
      std::string(R"PG(  var tr=E('tr');tr.dataset.sid=p.sid;tr.c={};
  COLS.forEach(function(c){var td=E('td',(c.r?'r mono ':'')+(c.cls||''));td.dataset.l=c.l;tr.c[c.k]=td;tr.appendChild(td)});
  tr.g=E('span','gap');tr.nb=E('button','lk');tr.c.name.append(tr.g,tr.nb);tr.tg=E('span','dim');tr.tg.style.marginLeft='8px';tr.c.name.appendChild(tr.tg);
  tr.rv=E('span','mono');tr.rs=UI.spark(44,18);tr.c.rtt.append(tr.rv,tr.rs);tr.c.ip.className='mono';
  tr.nb.addEventListener('click',function(e){e.stopPropagation();pick('p',p.sid)});return tr},
  function(tr,p){
   var m=S.pl.get(p.sid)||{rtt:[]},host=p.host_state==='active',r=S.roomInfo.get(p.room),ban=S.d&&(S.d.banned||[]).indexOf(p.ip)>=0;
   A(tr,'aria-selected',!!(S.sel&&S.sel.t==='p'&&S.sel.id===p.sid));
   tr.g.className=host?'hostg':'gap';T(tr.nb,p.gamertag);A(tr.nb,'aria-label','Open details for '+p.gamertag);
   var tag=host?'host':p.host_state==='idle'?'idle host':'';if(ban)tag+=(tag?', ':'')+'banned';T(tr.tg,tag);
   tr.onclick=function(){pick('p',p.sid)};
   T(tr.c.room,r?r.name:'');var c=rttc(p.rtt);tr.rv.className='mono rtt-'+c;T(tr.rv,p.rtt>=0?p.rtt+' ms':'-');UI.sparkSet(tr.rs,m.rtt,120);
   T(tr.c.in,m.inB!=null?bps(m.inB||0):'-');T(tr.c.out,m.outB!=null?bps(m.outB||0):'-');T(tr.c.age,dur(p.conn_ms));T(tr.c.ip,S.showIp?p.ip:MASK)})
}

/* ---------- inspector ---------- */
var insp={key:null,rows:null,grp:{}};
function kvSync(dl,rows){
 if(dl._n!==rows.length){dl.replaceChildren();rows.forEach(function(){dl.append(E('dt'),E('dd'))});dl._n=rows.length}
 rows.forEach(function(r,i){T(dl.children[i*2],r[0]);var dd=dl.children[i*2+1];T(dd,r[1]);dd.className=r[2]||''})}
function group(id,title,open){var d=E('details','grp');d.open=insp.grp[id]!==undefined?insp.grp[id]:open;d.addEventListener('toggle',function(){insp.grp[id]=d.open});d.append(E('summary','',title));return d}
function buildInsp(kind){
 var el=$('#insp');el.replaceChildren();insp.dl={};
 var h=E('header'),t=E('h2');t.id='iT';var x=E('button','btn sm','Close');x.type='button';x.addEventListener('click',function(){S.sel=null;renderAll()});h.append(t,x);el.appendChild(h);insp.t=t;insp.x=x;
 if(kind==='p'){
  var b=E('div','big');insp.nm=E('div','nm');insp.sub=E('div','mut');b.append(insp.nm,insp.sub);el.appendChild(b);
  var g1=group('plink','Link',true),rb=E('div','rttbox');insp.svg=V('svg',{viewBox:'0 0 300 70',preserveAspectRatio:'none','aria-label':'Round trip over the last two minutes',role:'img'});rb.appendChild(insp.svg);g1.appendChild(rb);insp.dl.link=E('dl','kv');g1.appendChild(insp.dl.link);
  var g2=group('pid','Identity',true);insp.dl.id=E('dl','kv');g2.appendChild(insp.dl.id);
  var g3=group('pses','Session',false);insp.dl.ses=E('dl','kv');g3.appendChild(insp.dl.ses);
  var ac=E('div','acts');insp.kick=E('button','btn dng','Kick');insp.ban=E('button','btn dng','Ban player');insp.kick.type=insp.ban.type='button';
  insp.min=E('select','btn');insp.min.setAttribute('aria-label','Kick for');[[5,'5 min'],[30,'30 min'],[120,'2 hours'],[1440,'1 day'],[10080,'7 days']].forEach(function(o){var x=E('option','',o[1]);x.value=o[0];insp.min.appendChild(x)});
  ac.append(insp.kick,insp.min,insp.ban);
  insp.kick.addEventListener('click',function(){var p=selPeer();if(p)confirmPlayer('kick',p,+insp.min.value,insp.min.selectedOptions[0].textContent)});insp.ban.addEventListener('click',function(){var p=selPeer();if(p)confirmPlayer('ban',p)});
  el.append(g1,g2,g3,ac)}
 else if(kind==='r'){
  var b2=E('div','big');insp.nm=E('div','nm');insp.sub=E('div');b2.append(insp.nm,insp.sub);el.appendChild(b2);
  var g4=group('rmem','Members',true);insp.mem=E('div','mem');g4.appendChild(insp.mem);
  var g5=group('rinfo','Session',true);insp.dl.ri=E('dl','kv');g5.appendChild(insp.dl.ri);
  var ac2=E('div','acts');insp.flt=E('button','btn','Show only these players');insp.flt.type='button';insp.flt.addEventListener('click',function(){S.room=S.sel.id;UI.navTo('pl');renderAll()});ac2.appendChild(insp.flt);
  el.append(g4,g5,ac2)}
 else{
  var b3=E('div','big');insp.nm=E('div','nm');insp.sub=E('div','mut');b3.append(insp.nm,insp.sub);el.appendChild(b3);
  var g6=group('rel','This relay',true);insp.dl.rel=E('dl','kv');g6.appendChild(insp.dl.rel);
  var g7=group('cnt','Counters since start',true);insp.dl.cnt=E('dl','kv');g7.appendChild(insp.dl.cnt);
  var g8=group('hl','Select something',false);g8.open=true;var q=E('p','mut','Click a player or a session arc on the ring, or a row in the tables, to inspect it here.');q.style.cssText='margin:0;padding:2px 14px 14px';g8.appendChild(q);
  el.append(g6,g7,g8)}
 insp.key=kind}
function selPeer(){return S.sel&&S.sel.t==='p'?S.peers.find(function(p){return p.sid===S.sel.id}):null}
function renderInsp(){
 var el=$('#insp'),d=S.d;if(!d)return;
 var kind=S.sel?S.sel.t:'x';
 if(S.sel&&S.sel.t==='p'&&!selPeer()){UI.toast('That player has left.');S.sel=null;kind='x'}
 if(S.sel&&S.sel.t==='r'&&!S.roomInfo.get(S.sel.id)){UI.toast('That session has ended.');S.sel=null;kind='x'}
 el.classList.toggle('idle',!S.sel);
 if(insp.key!==kind)buildInsp(kind);insp.x.hidden=!S.sel;
 if(kind==='p'){var p=selPeer(),m=S.pl.get(p.sid)||{rtt:[]},host=p.host_state==='active',r=S.roomInfo.get(p.room);
  T(insp.t,'Player');T(insp.nm,p.gamertag);T(insp.sub,host?'Hosting '+(r?r.name:''):p.host_state==='idle'?'Idle host':'Guest in '+(r?r.name:'no session'));
  var v=m.rtt.slice(-120),known=v.filter(function(x){return x>=0}),sv=insp.svg;sv.replaceChildren();var mx=Math.max(120,Math.max.apply(null,known.concat([0])));
  [80,160].forEach(function(th){if(th<mx)sv.appendChild(V('line',{'class':'grid',x1:0,x2:300,y1:68-th/mx*64,y2:68-th/mx*64,'vector-effect':'non-scaling-stroke'}))});
  if(v.length>1){var pts=[];v.forEach(function(x,i){if(x>=0)pts.push((i/(v.length-1)*300).toFixed(1)+','+(68-clamp(x/mx,0,1)*64).toFixed(1))});sv.appendChild(V('polyline',{points:pts.join(' '),'vector-effect':'non-scaling-stroke'}))}
  var avg=known.length?Math.round(known.reduce(function(a,c){return a+c},0)/known.length):-1;
  var links=0;S.peers.forEach(function(o){if(o!==p&&S.edges.has(p.vip<o.vip?p.vip+'|'+o.vip:o.vip+'|'+p.vip))links++});
  kvSync(insp.dl.link,[['Round trip',p.rtt>=0?p.rtt+' ms':'unknown','mono'],['Average, min, max',known.length?avg+', '+Math.min.apply(null,known)+', '+Math.max.apply(null,known)+' ms':'-','mono'],
   ['To relay',bps(m.inB||0)+', '+pps(m.inP||0),'mono'],['From relay',bps(m.outB||0)+', '+pps(m.outP||0),'mono'],['Packets total',num(p.rx_pkts)+' in, '+num(p.tx_pkts)+' out','mono'],['Busiest second',p.peak_pps+' pkt/s','mono'],['Talks to',links+' of '+(S.peers.length-1)+' players']]);
  var same=S.peers.filter(function(o){return o.ip===p.ip}).length;
  kvSync(insp.dl.id,[['Gamertag',p.gamertag],['XUID',p.xuid,'mono'],['Virtual IP',p.vip,'mono'],['Verified nick',p.verified?'yes':'no'],['Address',S.showIp?p.ip+':'+p.port:MASK,'mono'],['Same address',same>1?same+' players':'only this player'],['Connected',dur(p.conn_ms)]]);
  kvSync(insp.dl.ses,r?[['Name',r.name],['Players',r.n+(r.max?'/'+r.max:'')],['Link',r.txt],['Host',r.host?r.host.gamertag:'-']]:[['Name','Not in a session']]);
  }
 else if(kind==='r'){var r2=S.roomInfo.get(S.sel.id);
  T(insp.t,'Session');T(insp.nm,r2.name);insp.sub.className='st';insp.sub.dataset.s=r2.s;T(insp.sub,r2.txt);
  syncMem(r2);
  var h2=r2.host;kvSync(insp.dl.ri,[['Players',r2.n+(r2.max?'/'+r2.max:'')],['Live hosts',r2.live.length],['Map',h2&&h2.is_host?h2.map:'-'],['Game mode',h2&&h2.is_host?h2.gamemode:'-'],['Session id',r2.id,'mono']]);
  insp.flt.hidden=false}
 else{
  T(insp.t,'Relay');T(insp.nm,d.name||'Unnamed relay');T(insp.sub,'Up '+dur(d.uptime_ms));
  var h=last()||{};
  kvSync(insp.dl.rel,[['Players',d.peers,'mono'],['Hosts',d.hosts_active+' live, '+(d.pending||0)+' joining','mono'],['Next virtual IP',d.next_vip||'-','mono'],['Banned addresses',(d.banned||[]).length,'mono'],['Snapshot',S.stale?'slow':'fresh']]);
  kvSync(insp.dl.cnt,[['Received',num(d.rx),'mono'],['Relayed',num(d.relayed),'mono'],['In',fmtB(d.bytes_in||0),'mono'],['Out',fmtB(d.bytes_out||0),'mono'],['No route',num((d.drop_src||0)+(d.drop_dst||0)),'mono'],['Rate limited',num(d.drop_rate||0),'mono'],['Send failures',num(d.sendfail||0),'mono']])}
}
function fmtB(b){return b>=1073741824?(b/1073741824).toFixed(2)+' GB':b>=1048576?(b/1048576).toFixed(1)+' MB':b>=1024?(b/1024).toFixed(0)+' kB':b+' B'}
function syncMem(r){UI.syncList(insp.mem,r.mem.slice().sort(function(a,b){return(a.host_state==='active'?0:1)-(b.host_state==='active'?0:1)||(a.gamertag<b.gamertag?-1:1)}),function(p){return p.sid},function(p){
  var b=E('button');b.type='button';b.append(E('span','gap'),E('span'),E('span','r mono'));b.addEventListener('click',function(){pick('p',b._sid)});return b},
  function(b,p){b._sid=p.sid;var host=p.host_state==='active';b.children[0].className=host?'hostg':'gap';b.children[0].style.cssText='display:inline-block;width:7px;height:7px;'+(host?'background:var(--c1);transform:rotate(45deg)':'');T(b.children[1],p.gamertag);T(b.children[2],p.rtt>=0?p.rtt+' ms':'-');b.children[2].className='r mono rtt-'+rttc(p.rtt)})}

/* ---------- bans and actions ---------- */
var banSig='';
function renderBans(){
 var box=$('#banList'),b=(S.d&&S.d.banned)||[],w=(S.d&&S.d.sent_away)||[],sig=b.join(',')+'|'+w.map(function(x){return x.id+':'+Math.ceil(x.left_ms/60000)+':'+Math.ceil(x.address_ms/60000)}).join(',')+'|'+S.showIp;if(sig===banSig)return;banSig=sig;box.replaceChildren();
 if(!b.length&&!w.length){var n=E('div','note');n.style.padding='6px 0';n.appendChild(E('p','','Nobody is banned or kicked.'));box.appendChild(n);return}
 var ul=E('ul','bans');w.forEach(function(x){var ban=x.left_ms<0,li=E('li'),t=E('span','',x.nick+(ban?', banned'+(x.address_ms>0?', address for another '+dur(x.address_ms):''):', kicked, '+dur(x.left_ms)+' left')+(S.showIp?' ('+x.ip+')':'')),bt=E('button','btn sm',ban?'Unban':'Let back in');bt.type='button';bt.setAttribute('aria-label',(ban?'Unban ':'Let back in ')+x.nick);
  bt.addEventListener('click',function(){post('unban',{id:x.id},ban?'Player unbanned':'Player may come back')});li.append(t,bt);ul.appendChild(li)});
 b.forEach(function(ip,i){var li=E('li'),t=E('span','mono',S.showIp?ip:MASK),bt=E('button','btn sm','Unban');bt.type='button';bt.setAttribute('aria-label','Unban address '+(i+1));
  bt.addEventListener('click',function(){doAct('unban',ip,'Address unbanned')});li.append(t,bt);ul.appendChild(li)});box.appendChild(ul)}
function confirmAct(kind,ip,label){
 var ps=S.peers.filter(function(p){return p.ip===ip}),names=ps.map(function(p){return p.gamertag});
 UI.confirm({title:(kind==='ban'?'Ban ':'Kick ')+(label||'this address')+'?',yes:kind==='ban'?'Ban address':'Kick',danger:true,
  lines:[kind==='ban'?'This disconnects everyone on the address and blocks it from reconnecting until you unban it.':'This disconnects everyone on the address now. They can reconnect right away.',
   ps.length?['Affects '+ps.length+' connected player'+(ps.length>1?'s':'')+': ',names.slice(0,8).join(', ')+(names.length>8?' and '+(names.length-8)+' more':'')]:'Nobody on that address is connected right now.',
   'Address: '+(S.showIp?ip:MASK)],
  ok:function(){doAct(kind,ip,kind==='ban'?'Address banned':'Kicked')}})}
function confirmPlayer(kind,p,min,label){
 var ban=kind==='ban',same=S.peers.filter(function(o){return o.ip===p.ip&&o!==p}).map(function(o){return o.gamertag}),lines=[ban?'This disconnects the player and keeps them out until you unban them. Their address is blocked too, for a week.':'This disconnects the player and keeps them off this relay for '+label+'.'];
 if(ban&&!p.verified)lines[0]='This player has no verified identity here, so the ban is on the address only and ends after a week.';
 if(ban&&same.length)lines.push('On the same address, and out for that week too: '+same.slice(0,8).join(', ')+(same.length>8?' and '+(same.length-8)+' more':''));
 lines.push('The game shows them why.');
 UI.confirm({title:(ban?'Ban ':'Kick ')+p.gamertag+'?',yes:ban?'Ban player':'Kick',danger:true,lines:lines,ok:function(){var q={sid:p.sid};if(!ban)q.min=min;post(kind,q,ban?'Player banned':'Player kicked')}})}
function doAct(kind,ip,msg){post(kind,{ip:ip},msg)}
function post(kind,q,msg){fetch(api('/api/'+kind,q),{method:'POST',cache:'no-store'}).then(function(r){if(!r.ok)throw r.status;UI.toast(msg);P.soon()}).catch(function(e){UI.toast('The relay refused: '+e,true)})}

/* ---------- message to players ---------- */
var saySig='',sayBusy=false;
// everything the game's chat font cannot show (assets/fonts, and the '|' the game adds to it)
var SAYNOT=/[^\x20-\x7E\u00BF-\u00C3\u00C6\u00C7\u00C9\u00CA\u00CD\u00D1\u00D3-\u00D5\u00D8\u00DA\u00DC\u00E0-\u00E3\u00E6\u00E7\u00E9\u00EA\u00ED\u00F1\u00F3-\u00F5\u00F8\u00FA\u00FC\u2018\u2019\u201C\u201D\u2122]/g;
function sayClean(e){
 var i=$('#sayIn');if(!(e&&e.isComposing)){var v=i.value.normalize('NFC'),c=v.replace(SAYNOT,'');
  if(c!==i.value){var at=v.slice(0,i.selectionStart).replace(SAYNOT,'').length;i.value=c;i.setSelectionRange(at,at)}}
 sayState()}
function renderSay(){
 var list=Array.from(S.roomInfo.values()).filter(function(r){return r.n>1||r.live.length}).sort(function(a,b){return b.n-a.n||(a.id<b.id?-1:1)});
 var sel=$('#sayTo'),cur=sel.value,items=list.map(function(r){return[r.id,r.name+' ('+r.n+')']});
 // a chosen session that ended stays chosen: falling back to Everyone would widen the message
 if(cur&&!items.some(function(i){return i[0]===cur}))items.push([cur,'Ended session']);
 var sig=JSON.stringify(items);if(sig===saySig)return;saySig=sig;
 sel.replaceChildren();[['','Everyone']].concat(items).forEach(function(i){var o=E('option','',i[1]);o.value=i[0];sel.appendChild(o)});sel.value=cur}
function sayState(){
 var v=$('#sayIn').value.trim(),n=new TextEncoder().encode(v).length,c=$('#sayCount');
 T(c,n+' / 240');c.classList.toggle('over',n>240);$('#sayGo').disabled=sayBusy||!n||n>240}
function sendSay(e){
 e.preventDefault();sayClean();var v=$('#sayIn').value.trim(),out=$('#sayOut');if($('#sayGo').disabled)return;
 sayBusy=true;sayState();T(out,'Sending...');
 fetch(api('/api/say',{text:v,room:$('#sayTo').value}),{method:'POST',cache:'no-store'}).then(function(r){
  // 409 and 503 say for themselves what became of the message; any other refusal means it was not sent.
  // A 503 with no text is the panel's own, sent before the request was read
  if(!r.ok)return r.text().then(function(t){T(out,r.status===409||(r.status===503&&t)?t:t?'Not sent: '+t:'Not sent')});
  return r.json().then(function(j){
   T(out,'Sent to '+j.players+(j.players===1?' player, ':' players, ')+j.in_sessions+' in a session.'+(j.players>j.in_sessions?' Players in the menus miss it.':''));
   $('#sayIn').value=''})
 }).catch(function(){T(out,'No answer yet. The message may still go out.')}).then(function(){sayBusy=false;sayState()})}

/* ---------- table dialog ---------- */
function openTable(){
 var h=$('#tdh'),b=$('#tdb');h.replaceChildren();b.replaceChildren();
 ['Time','Players','Recv pkt/s','Relayed pkt/s','In','Out','No route/s','Rate limited/s'].forEach(function(t,i){h.appendChild(E('th',i?'r':'',t))});
 var rows=S.hist.filter(function(p){return!p.seed}).slice(-40).reverse(),now=rows.length?rows[0].t:0;
)PG")+
      std::string(R"PG( rows.forEach(function(p){var tr=E('tr');[Math.round((now-p.t)/1000)+' s ago',p.players,rate(p.rx),rate(p.rel),bps(p.bin),bps(p.bout),rate(p.dRoute),rate(p.dRate)].forEach(function(v,i){tr.appendChild(E('td',i?'r mono':'',v))});b.appendChild(tr)});
 $('#tdlg').showModal()}

/* ---------- traffic per player ---------- */
function renderTalk(){
 if($('[data-view=tr]').hidden)return;
 var L=S.peers.map(function(p){var m=S.pl.get(p.sid)||{};return{p:p,v:(m.inB||0)+(m.outB||0)}}).sort(function(a,b){return b.v-a.v}),mx=Math.max(1,L.length?L[0].v:1),box=$('#talk');
 T($('#talkHint'),L.length?'busiest '+bps(L[0].v)+', hosts in orange':'');
 UI.syncList(box,L,function(x){return x.p.sid},function(x){var i=E('i');i.addEventListener('click',function(){pick('p',i._sid)});return i},function(i,x){
  i._sid=x.p.sid;i.style.height=Math.max(2,100*x.v/mx)+'%';i.className=(S.sel&&S.sel.t==='p'&&S.sel.id===x.p.sid)?'s':x.p.host_state==='active'?'h':'';i.title=x.p.gamertag+': '+bps(x.v)})}

/* ---------- orchestration ---------- */
function renderAll(){
 renderHeader();renderKpis();drawCharts();drawTopo();renderEvents();renderTalk();renderRooms();renderPlayers();renderInsp();renderBans();renderSay();
 [].forEach.call(document.querySelectorAll('.ipt'),function(ib){A(ib,'aria-pressed',S.showIp);T(ib,S.showIp?'Addresses visible':'Addresses hidden')})}
function setConn(c){
 S.conn=c;var gate=$('#gate'),bn=$('#banner');
 var showGate=c==='key'||(c==='offline'&&!S.d)||c==='loading';
 bn.hidden=!((c==='offline'&&S.d)||(c==='live'&&S.draining));bn.className='banner'+(c==='live'?' w':'');
 if(c==='offline'&&S.d)T(bn,'Lost contact with the relay. These numbers are from '+dur(Date.now()-S.lastOk)+' ago and the page keeps retrying.');
 else if(S.draining)T(bn,'This relay is draining: it is not listed any more and exits when the last player leaves.');
 gate.hidden=!showGate;$('#live').hidden=showGate;$('#insp').hidden=showGate;
 if(showGate){gate.replaceChildren();var st=E('div','card');var n=E('div','note');
  if(c==='key'){n.append(E('h3','','This address needs the admin key'),E('p','','Open the link the relay printed when it started; it ends with ?key= and a long token. The same key is stored in the file relay_admin.key next to the relay.'));var bt=E('button','btn pri','Try again');bt.type='button';bt.addEventListener('click',function(){location.reload()});n.appendChild(bt)}
  else if(c==='offline'){n.append(E('h3','','The relay is not answering'),E('p','','The panel could not reach the relay admin port. Check that the relay is running on this machine. The page retries on its own.'))}
  else{st.className='skel';n.append(E('h3','','Reading the relay'),E('p','','Waiting for the first snapshot.'));st.setAttribute('aria-busy','true')}
  if(c!=='loading'||true)st.appendChild(n);gate.appendChild(st)}
 renderHeader()}
var P=UI.poller({every:1000,url:function(){return api('/api/state')},onKey:function(){setConn('key')},
 onData:function(d){S.lastOk=Date.now();ingest(d);setConn('live');renderAll()},onOffline:function(){setConn('offline')}});

function wire(){
 UI.navIcons();buildKpis();buildCharts();buildTopo();buildRingLegend();buildHead();UI.wireDialog();
 var nv=UI.nav('ov',function(v){$('#winSeg').hidden=v!=='ov'&&v!=='tr';if(innerWidth<=1180&&S.sel){S.sel=null;renderAll()}if(S.d){drawCharts();drawTopo();renderTalk()}});UI.navTo=nv.show;
 [].forEach.call(document.querySelectorAll('.ipt'),function(b){b.addEventListener('click',function(){S.showIp=!S.showIp;renderAll()})});
 $('#winSeg').addEventListener('click',function(e){var b=e.target.closest('button');if(!b)return;S.win=+b.dataset.w;[].forEach.call($('#winSeg').children,function(x){A(x,'aria-pressed',x===b)});drawCharts()});
 $('#tableBtn').addEventListener('click',openTable);$('#tdClose').addEventListener('click',function(){$('#tdlg').close()});
 $('#q').addEventListener('input',function(e){S.q=e.target.value;renderPlayers()});
 $('#roomChip').addEventListener('click',function(){S.room=null;renderAll()});
 $('#banAdd').addEventListener('click',function(){var v=$('#banIn').value.trim();if(!/^\d{1,3}(\.\d{1,3}){3}$/.test(v)){UI.toast('Enter an IPv4 address like 203.0.113.7.',true);$('#banIn').focus();return}confirmAct('ban',v,'this address');$('#banIn').value=''});
 $('#banIn').addEventListener('keydown',function(e){if(e.key==='Enter')$('#banAdd').click()});
 document.addEventListener('keydown',function(e){if(e.key==='Escape'&&!document.querySelector('dialog[open]')&&S.sel&&!/INPUT/.test(document.activeElement.tagName)){S.sel=null;renderAll()}});
 $('#sayIn').addEventListener('input',sayClean);$('#sayIn').addEventListener('compositionend',function(){sayClean()});$('#sayForm').addEventListener('submit',sendSay);
 $('#renameBtn').addEventListener('click',function(){$('#nameForm').hidden=false;var i=$('#nameIn');i.value=S.d&&S.d.name||'';i.focus();i.select()});
 function endEdit(){$('#nameForm').hidden=true;$('#renameBtn').focus()}
 $('#nameCancel').addEventListener('click',endEdit);
 $('#nameIn').addEventListener('keydown',function(e){if(e.key==='Escape'){e.stopPropagation();endEdit()}});
 $('#nameForm').addEventListener('submit',function(e){e.preventDefault();var v=$('#nameIn').value.trim();
  if(new TextEncoder().encode(v).length>47){UI.toast('Names are 47 bytes at most.',true);return}
  fetch(api('/api/name',{name:v}),{method:'POST',cache:'no-store'}).then(function(r){if(!r.ok)throw r.status;return r.json()}).then(function(j){
   endEdit();if(S.d)S.d.name=j.name;T($('#srvName'),j.name||'Unnamed relay');UI.toast(j.name===v?'Name saved. Players see it within a few seconds.':'Saved, but server.toml sets the name and takes precedence.');P.soon()}).catch(function(x){UI.toast('Could not save the name ('+x+').',true)})});
 setConn('loading');P.start()}
wire();
})();
)PG");
  return text;
}

}  // namespace dashboard_detail

inline const std::string& DashboardHtml() {
  static const std::string html = online::admin_ui::Page(
      "Relay panel", dashboard_detail::Css(), dashboard_detail::Body(), dashboard_detail::Script());
  return html;
}

}  // namespace larecomp::relay
