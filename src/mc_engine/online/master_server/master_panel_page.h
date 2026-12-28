// Admin page of the master server: relays, activity, nicks and a details column, in the
// same look as the relay page. Served by the loopback-only admin listener
// (master_admin.h) and nowhere else. Text from relays and nicks is only ever set with
// textContent or DOM attributes, never as markup.
#pragma once

#include <string>

#include "../admin_ui.h"

namespace larecomp::master_admin {

namespace page_detail {

// Master-only style.
inline const std::string& Css() {
  static const std::string text =
      std::string(R"PG(.ovg{display:grid;grid-template-columns:minmax(0,1.25fr) minmax(0,1fr);gap:14px;align-items:start}
.col{display:grid;gap:14px;min-width:0}
.rows{display:grid;gap:0}
.rr{display:grid;grid-template-columns:minmax(0,200px) minmax(0,1fr) 64px;gap:10px;align-items:center;padding:5px 0;border-bottom:1px solid var(--ln)}
.rr:last-child{border-bottom:0}
.rr .nm{overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.rr .tr{height:6px;background:var(--s3);border-radius:2px;overflow:hidden}
.rr .tr i{display:block;height:100%;background:var(--c1)}
.rr.bad .tr i{background:var(--bad)}
.rr .v{text-align:right;font-family:var(--mono)}
.sect{color:var(--t2);margin:10px 0 2px;font-weight:500}
.sect:first-child{margin-top:0}
.pd{display:flex;align-items:flex-end;gap:3px;height:110px}
.pd div{flex:1;min-width:3px;display:flex;flex-direction:column;justify-content:flex-end;height:100%}
.pd i{display:block;background:var(--t3);border-radius:2px 2px 0 0;min-height:1px}
.pd .today i{background:var(--c1)}
.pd .ax{font-size:11px;color:var(--t3);text-align:center;margin-top:4px;font-family:var(--mono)}
.pdw{display:flex;gap:3px}
.pdw div{flex:1;min-width:3px;text-align:center;font-size:10.5px;color:var(--t3);font-family:var(--mono);overflow:hidden}
td.addr{font-family:var(--mono)}
.insp .big{padding:12px 14px;display:flex;gap:6px;flex-direction:column}
.insp .big .nm{font-size:16px;font-weight:600;overflow-wrap:anywhere}
@media(max-width:1180px){.ovg{grid-template-columns:minmax(0,1fr)}}
@media(max-width:760px){.rr{grid-template-columns:minmax(0,110px) minmax(0,1fr) 54px}}
)PG");
  return text;
}

// Master page body.
inline const std::string& Body() {
  static const std::string text =
      std::string(R"PG(<div class="app" id="app">
<aside class="side">
 <div class="brand"><b>Master server</b><span id="subline">admin panel</span></div>
 <nav class="nav" aria-label="Sections">
  <button type="button" data-v="ov" data-i="ov">Overview</button>
  <button type="button" data-v="rl" data-i="rl">Relays<span class="n" id="nRl"></span></button>
  <button type="button" data-v="ac" data-i="tr">Activity</button>
  <button type="button" data-v="nk" data-i="nk">Nicks</button>
 </nav>
 <div class="foot">
  <span class="st conn" id="conn" data-s="off">Connecting</span>
  <button type="button" class="btn sm ipt" id="ipToggle" aria-pressed="false">Addresses hidden</button>
 </div>
</aside>
<main class="center">
 <header class="top"><h1 id="vTitle">Overview</h1><span class="sub" id="why"></span>
  <div class="r"><button type="button" class="btn sm ipt ponly" aria-pressed="false">Addresses hidden</button><div class="seg" id="winSeg" role="group" aria-label="Chart window"><button type="button" data-w="900" aria-pressed="false">15 min</button><button type="button" data-w="3600" aria-pressed="true">1 hour</button></div></div></header>
 <div class="view">
  <div class="banner" id="banner" hidden></div>
  <div id="gate"></div>
  <div id="live" hidden>
   <section data-view="ov" class="view" style="padding:0">
    <div class="card"><div class="strip" id="kpis"></div></div>
    <div class="ovg">
     <div class="col">
      <div class="card flat"><div class="hd"><h2>Listed relays</h2><div class="r leg" id="lgRelays"></div></div><div class="bd" id="cRelays"></div></div>
      <div class="card flat"><div class="hd"><h2>Players on listed relays</h2><div class="r leg" id="lgPlayers"></div></div><div class="bd" id="cPlayers"></div></div>
     </div>
     <div class="col">
      <div class="card flat"><div class="hd"><h2>Requests per second</h2><div class="r leg" id="lgLoad"></div></div><div class="bd" id="cLoad"></div></div>
      <div class="card dark"><div class="hd"><h2>Relay freshness</h2><span class="sub" id="freshHint"></span></div><div class="bd"><div class="sqs" id="fresh" role="img" aria-label="One square per listed relay, by age of its last proof"></div>
       <div class="leg" style="margin-top:8px"><span><i class="sq" style="background:var(--c1)"></i>Fresh</span><span><i class="sq" style="background:var(--c2)"></i>Expiring</span><span><i class="sq" style="background:var(--t3)"></i>Hidden</span></div></div></div>
     </div>
    </div>
   </section>
   <section data-view="rl" hidden><div class="card tbl-cards flat"><div class="hd"><h2>Listed relays</h2><span class="sub" id="rlHint"></span><div class="r"><input type="search" id="q" placeholder="Search name or address" aria-label="Search relays" style="width:220px;max-width:100%"></div></div>
    <div class="tw" id="tw"><table><thead><tr id="thead"></tr></thead><tbody id="tbody"></tbody></table></div><div id="rlEmpty"></div></div></section>
   <section data-view="ac" hidden>
    <div class="ovg">
     <div class="card dark"><div class="hd"><h2>Announces and probes</h2><span class="sub" id="acHint"></span></div><div class="bd" id="bAnn"></div></div>
     <div class="card dark"><div class="hd"><h2>Nick registry replies</h2><span class="sub" id="rpHint"></span></div><div class="bd" id="bRep"></div></div>
    </div>
   </section>
   <section data-view="nk" hidden>
    <div class="ovg">
     <div class="col">
      <div class="card flat"><div class="hd"><h2>New nicks per day</h2><span class="sub" id="pdHint"></span></div><div class="bd"><div id="perDay"></div><div class="leg" id="capLine" style="margin-top:10px"></div></div></div>
      <div class="card"><div class="strip" id="nkStrip"></div></div>
     </div>
     <div class="card dark"><div class="hd"><h2>Look up a nick</h2><span class="sub">Read only</span></div>
      <form class="bd" id="nickForm" style="display:flex;gap:8px;flex-wrap:wrap"><label for="nickIn" class="sr">Nick</label><input type="text" id="nickIn" maxlength="48" placeholder="Nick" autocomplete="off" style="flex:1;min-width:140px"><button class="btn pri" type="submit">Look up</button></form>
      <dl class="kv" id="nickRes" style="padding-top:4px"></dl></div>
    </div>
   </section>
  </div>
 </div>
</main>
<aside class="insp idle" id="insp" aria-label="Details"></aside>
</div>
<dialog id="dlg" aria-labelledby="dlgT"><div class="in"><h2 id="dlgT"></h2><div id="dlgB"></div><div class="row"><button type="button" class="btn" id="dlgNo">Cancel</button><button type="button" class="btn" id="dlgYes"></button></div></div></dialog>
<div class="toast" id="toast" role="status" aria-live="polite"></div>
)PG");
  return text;
}

// Master page script.
inline const std::string& Script() {
  static const std::string text =
      std::string(R"PG((function(){
var $=UI.$,E=UI.E,T=UI.T,A=UI.A,clamp=UI.clamp,dur=UI.dur,num=UI.num,rate=UI.rate,MASK=UI.MASK;
var KEY=UI.key('masterKey');
function H(){return{'X-Panel-Key':KEY}}
var S={d:null,hist:[],win:3600,showIp:false,sel:null,sort:{k:'players',dir:-1},q:'',conn:'loading',lastOk:0,relays:[],lookup:null};
var FRESH=0.6;
function when(t){return t?new Date(t*1000).toISOString().slice(0,16).replace('T',' ')+' UTC':'-'}
function day(t){return new Date(t*1000).toISOString().slice(5,10)}
function stateOf(r){return r.hidden?'hidden':r.age_s>S.d.ttl_s*FRESH?'expiring':'listed'}
function relayLabel(r){return r.name||'(no name)'}
function addr(s){return S.showIp?s:MASK}

function ingest(d){
 S.d=d;S.relays=d.relays||[];
 S.hist=(d.samples||[]).map(function(s){return{t:s[0]*1000,relays:s[1],players:s[2],rooms:s[3],http:s[4],reg:s[5]}});
}

/* ---------- header, kpis ---------- */
var kdefs=[['rel','Listed relays'],['pl','Players'],['rm','Rooms'],['pp','Probes pending'],['nk','Nicks'],['tf','Transfers pending']];
function buildKpis(){var b=$('#kpis');kdefs.forEach(function(k){var c=E('div');c.id='k_'+k[0];var v=E('div','v');v.append(E('span'),E('small'));if(SPK[k[0]]){c._sp=UI.spark(56,20);v.appendChild(c._sp)}c.append(E('div','k',k[1]),v,E('div','s'));b.appendChild(c)})}
var SPK={rel:'relays',pl:'players',rm:'rooms'};
function setK(id,v,sub){var c=$('#k_'+id);T(c.querySelector('.v span'),v);T(c.querySelector('.s'),sub||'')}
function renderHeader(){
 var d=S.d,c=$('#conn'),s='off',txt='Connecting',w='';
 if(S.conn==='key'){s='bad';txt='Key rejected';w='The admin key is missing or wrong.'}
 else if(S.conn==='offline'){s='bad';txt='Offline';w=d?'No answer for '+dur(Date.now()-S.lastOk)+'. Retrying.':''}
 else if(d){s='ok';txt='Running';w=S.relays.length+' relay'+(S.relays.length===1?'':'s')+' listed.'}
 A(c,'data-s',s);T(c,txt);T($('#why'),w);
 if(d){T($('#subline'),'up '+dur(d.uptime_s*1000)+', v'+d.version);document.title='Master server - admin panel'}
 T($('#nRl'),d?S.relays.length:'')}
function renderKpis(){
 var d=S.d;if(!d)return;var pl=0,rm=0,hid=0;S.relays.forEach(function(r){pl+=r.players;rm+=r.rooms;if(r.hidden)hid++});
 setK('rel',S.relays.length,hid+' hidden from the public list');setK('pl',pl,'across '+S.relays.length+' relays');setK('rm',rm,'live rooms');
 setK('pp',d.pending,d.to_resolve+' waiting for a name lookup');setK('nk',num(d.registry.nicks),num(d.registry.requests)+' requests since start');
 setK('tf',d.registry.pending_transfers,'recovery holds running');
 for(var id in SPK){var sp=$('#k_'+id)._sp;if(sp)UI.sparkSet(sp,S.hist.slice(-90).map(function(x){return x[SPK[id]]}),4)}}

/* ---------- charts ---------- */
var CH=[
 {host:'#cRelays',lg:'#lgRelays',title:'Listed relays',fmt:function(v){return String(Math.round(v))},step:true,int:true,min:4,h:110,series:[{k:'relays',l:'Relays',c:UI.C1}]},
 {host:'#cPlayers',lg:'#lgPlayers',title:'Players',fmt:function(v){return String(Math.round(v))},step:true,int:true,min:8,h:110,series:[{k:'players',l:'Players',c:UI.C2}]},
 {host:'#cLoad',lg:'#lgLoad',title:'Requests per second',fmt:function(v){return rate(v)+'/s'},min:1,h:110,series:[{k:'http',l:'HTTP',c:UI.C1},{k:'reg',l:'Registry',c:UI.C2,dash:true}]}
];
function buildCharts(){CH.forEach(function(c){var lg=$(c.lg);
 c.vals=c.series.map(function(s){var sp=E('span'),sw=E('i','sw'+(s.dash?' d':''));sw.style.borderTopColor=s.c;var b=E('b','','-');sp.append(sw,document.createTextNode(s.l+' '),b);lg.appendChild(sp);return b});
 c.o=UI.lineChart($(c.host),{title:c.title,series:c.series,fmt:c.fmt,step:c.step,int:c.int,min:c.min,h:c.h,padl:44,onDraw:function(p){c.series.forEach(function(s,i){T(c.vals[i],p?c.fmt(p[s.k]):'-')})}})})}
function drawCharts(){if($('[data-view=ov]').hidden)return;CH.forEach(function(c){c.o.draw(S.hist,S.win*1000)})}

function renderFresh(){
 var L=S.relays.slice().sort(function(a,b){return a.age_s-b.age_s});
 UI.squares($('#fresh'),L,{color:function(r){var s=stateOf(r);return s==='hidden'?'var(--t3)':s==='expiring'?'var(--c2)':'var(--c1)'},flag:function(r){return r.hidden},label:function(r){return relayLabel(r)+': '+r.players+' players, proof '+r.age_s+' s ago'}});
 T($('#freshHint'),L.length?'proof must repeat within '+S.d.ttl_s+' s':'No relays listed')}

/* ---------- relays table ---------- */
var COLS=[{k:'name',l:'Relay',cls:'f'},{k:'addr',l:'Address',ns:1},{k:'players',l:'Players',r:1},{k:'rooms',l:'Rooms',r:1},{k:'age',l:'Last proof'},{k:'state',l:'State'},{k:'from',l:'Announced from',ns:1}];
function buildHead(){var tr=$('#thead');COLS.forEach(function(c){var th=E('th',c.r?'r':'');th.scope='col';
 if(c.ns)th.textContent=c.l;else{var b=E('button','',c.l);b.type='button';b.addEventListener('click',function(){S.sort=S.sort.k===c.k?{k:c.k,dir:-S.sort.dir}:{k:c.k,dir:1};renderRelays()});th.appendChild(b)}c.th=th;tr.appendChild(th)})}
function metric(r,k){switch(k){case'name':return relayLabel(r).toLowerCase();case'players':return r.players;case'rooms':return r.rooms;case'age':return r.age_s;case'state':return stateOf(r)}return 0}
function visibleRelays(){var q=S.q.trim().toLowerCase(),L=S.relays.slice();
 if(q)L=L.filter(function(r){return relayLabel(r).toLowerCase().indexOf(q)>=0||(S.showIp&&r.k.toLowerCase().indexOf(q)>=0)});
 var k=S.sort.k,dir=S.sort.dir;L.sort(function(a,b){var x=metric(a,k),y=metric(b,k);return(x<y?-1:x>y?1:0)*dir||(a.k<b.k?-1:1)});return L}
function renderRelays(){
 var L=visibleRelays();COLS.forEach(function(c){if(c.th&&!c.ns)A(c.th,'aria-sort',S.sort.k===c.k?(S.sort.dir>0?'ascending':'descending'):'none')});
 T($('#rlHint'),L.length===S.relays.length?S.relays.length+' listed':L.length+' of '+S.relays.length+' shown');
 var emp=$('#rlEmpty');emp.replaceChildren();$('#tw').hidden=!L.length;
 if(!S.relays.length){var n=E('div','note');n.append(E('h3','','No relays listed'),E('p','','A relay is listed after it announces here and answers the master probe with its proof. Relays need their master address set in server.toml.'));emp.appendChild(n)}
 else if(!L.length){var n2=E('div','note');n2.append(E('h3','','No relays match'),E('p','','Clear the search to see every relay.'));emp.appendChild(n2)}
 UI.syncList($('#tbody'),L,function(r){return r.k},function(r){
  var tr=E('tr');tr.c={};COLS.forEach(function(c){var td=E('td',(c.r?'r mono ':'')+(c.cls||'')+(c.k==='addr'||c.k==='from'?' mono':''));td.dataset.l=c.l;tr.c[c.k]=td;tr.appendChild(td)});
  tr.nb=E('button','lk');tr.c.name.appendChild(tr.nb);tr.sp=E('span');tr.bar=E('span','bar');tr.bar.style.marginLeft='8px';tr.bar.appendChild(E('i'));tr.c.age.append(tr.sp,tr.bar);tr.st=E('span','st');tr.c.state.appendChild(tr.st);
  tr.addEventListener('click',function(){pick(tr._k)});tr.nb.addEventListener('click',function(e){e.stopPropagation();pick(tr._k)});return tr},
  function(tr,r){tr._k=r.k;var s=stateOf(r);A(tr,'aria-selected',S.sel===r.k);
   T(tr.nb,relayLabel(r));T(tr.c.addr,addr(r.k));T(tr.c.players,r.players);T(tr.c.rooms,r.rooms);T(tr.sp,r.age_s+' s');
   tr.bar.firstChild.style.width=clamp(100*r.age_s/S.d.ttl_s,0,100)+'%';
   tr.st.dataset.s=s==='listed'?'ok':s==='expiring'?'warn':'off';T(tr.st,s==='listed'?'Listed':s==='expiring'?'Expiring':'Hidden');T(tr.c.from,addr(r.from))})}

/* ---------- inspector ---------- */
var insp={key:null,grp:{}};
function kvSync(dl,rows){if(dl._n!==rows.length){dl.replaceChildren();rows.forEach(function(){dl.append(E('dt'),E('dd'))});dl._n=rows.length}
 rows.forEach(function(r,i){T(dl.children[i*2],r[0]);var dd=dl.children[i*2+1];T(dd,r[1]);dd.className=r[2]||''})}
function group(id,title,open){var d=E('details','grp');d.open=insp.grp[id]!==undefined?insp.grp[id]:open;d.addEventListener('toggle',function(){insp.grp[id]=d.open});d.append(E('summary','',title));return d}
function buildInsp(kind){
 var el=$('#insp');el.replaceChildren();insp.dl={};
 var h=E('header'),t=E('h2'),x=E('button','btn sm','Close');x.type='button';x.addEventListener('click',function(){S.sel=null;renderAll()});h.append(t,x);el.appendChild(h);insp.t=t;insp.x=x;
 var b=E('div','big');insp.nm=E('div','nm');insp.sub=E('div','mut');b.append(insp.nm,insp.sub);el.appendChild(b);
 if(kind==='r'){
  var g1=group('rl1','Listing',true);insp.dl.a=E('dl','kv');g1.appendChild(insp.dl.a);
  var g2=group('rl2','Network',true);insp.dl.b=E('dl','kv');g2.appendChild(insp.dl.b);
  var ac=E('div','acts');insp.hide=E('button','btn dng');insp.hide.type='button';insp.hide.addEventListener('click',hideClick);ac.appendChild(insp.hide);
  var p=E('p','mut','Hiding removes the relay from the public list only. It keeps announcing and can be shown again here.');p.style.cssText='margin:0;padding:0 14px 14px';
  el.append(g1,g2,ac,p)}
 else{
  var g3=group('m1','This master',true);insp.dl.m=E('dl','kv');g3.appendChild(insp.dl.m);
  var g4=group('m2','Counters since start',true);insp.dl.c=E('dl','kv');g4.appendChild(insp.dl.c);
  var q=E('p','mut','Select a relay in the table or on the freshness squares to see it here.');q.style.cssText='margin:0;padding:8px 14px 14px';el.append(g3,g4,q)}
 insp.key=kind}
function selRelay(){return S.sel?S.relays.filter(function(r){return r.k===S.sel})[0]:null}
function renderInsp(){
 var d=S.d;if(!d)return;var r=selRelay();
 if(S.sel&&!r){UI.toast('That relay is no longer listed.');S.sel=null}
 var kind=S.sel?'r':'x';$('#insp').classList.toggle('idle',!S.sel);
 if(insp.key!==kind)buildInsp(kind);insp.x.hidden=!S.sel;
 if(kind==='r'){var s=stateOf(r);T(insp.t,'Relay');T(insp.nm,relayLabel(r));insp.sub.className='st';insp.sub.dataset.s=s==='listed'?'ok':s==='expiring'?'warn':'off';T(insp.sub,s==='listed'?'Listed':s==='expiring'?'Expiring':'Hidden from the public list');
  kvSync(insp.dl.a,[['Players',r.players,'mono'],['Rooms',r.rooms,'mono'],['Last proof',r.age_s+' s ago (limit '+d.ttl_s+' s)','mono']]);
  kvSync(insp.dl.b,[['Address',addr(r.k),'mono'],['Announced from',addr(r.from),'mono']]);
  T(insp.hide,r.hidden?'Show in the public list':'Hide from the public list');insp.hide.className=r.hidden?'btn':'btn dng'}
 else{T(insp.t,'Master');T(insp.nm,'Master server');T(insp.sub,'Up '+dur(d.uptime_s*1000));
  var a=d.announce;kvSync(insp.dl.m,[['Version',d.version,'mono'],['Relays listed',S.relays.length,'mono'],['Hidden',d.hidden_total,'mono'],['Probes pending',d.pending,'mono']]);
  kvSync(insp.dl.c,[['Announces received',num(a.received),'mono'],['Probe answers accepted',num(a.answers_accepted),'mono'],['HTTP requests',num(a.http_requests),'mono'],['Registry requests',num(d.registry.requests),'mono']])}
}
function pick(k){S.sel=S.sel===k?null:k;renderAll()}
function hideClick(){var r=selRelay();if(!r)return;var hide=!r.hidden;
 UI.confirm({title:hide?'Hide this relay?':'Show this relay again?',yes:hide?'Hide relay':'Show relay',danger:hide,
  lines:[hide?['',relayLabel(r),' disappears from the public server list within a moment. It keeps announcing and stays here, so you can show it again.']:['',relayLabel(r),' goes back into the public server list.'],'Address: '+addr(r.k)],
)PG")+
      std::string(R"PG(  ok:function(){fetch('/api/'+(hide?'hide':'unhide'),{method:'POST',headers:{'X-Panel-Key':KEY,'Content-Type':'text/plain'},body:'relay='+r.k,cache:'no-store'}).then(function(x){if(!x.ok)throw x.status;UI.toast(hide?'Relay hidden.':'Relay shown.');P.soon()}).catch(function(e){UI.toast('The master refused ('+e+').',true)})}})}

/* ---------- activity ---------- */
var OKS={ok:1,pending:1,already_yours:1,nothing_pending:1};
function rows(host,items,max){
 var key=items.map(function(i){return i[0]}).join('|');
 if(host._key!==key){host.replaceChildren();host._key=key;items.forEach(function(i){var r=E('div','rr'),n=E('span','nm'),t=E('span','tr'),v=E('span','v');t.appendChild(E('i'));r.append(n,t,v);host.appendChild(r)})}
 items.forEach(function(i,j){var r=host.children[j];T(r.children[0],i[0]);r.children[1].firstChild.style.width=(max?clamp(100*i[1]/max,0,100):0)+'%';T(r.children[2],num(i[1]));r.className='rr'+(i[2]?' bad':'')})}
function section(host,title,items,max,idx){var s=host.children[idx*2];if(!s||!s._isSect){}}
function renderActivity(){
 var d=S.d,a=d.announce,bA=$('#bAnn'),bR=$('#bRep');
 if(!bA._built){bA._built=true;bA.append(E('div','sect','Announces'),E('div','rows'),E('div','sect','Probes'),E('div','rows'),E('div','sect','Load'),E('div','rows'))}
 var mx=Math.max(1,a.received);
 rows(bA.children[1],[['Received',a.received],['Refused: source not allowed',a.refused_allowlist,1],['Refused: malformed address',a.refused_malformed,1],['Refused: too many from one source',a.refused_rate,1],['Refused: list is full',a.refused_list_full,1],['Refused: too many relays from one source',a.refused_source_cap,1],['No answer to the check',a.probe_timeouts,1]],mx);
 var px=Math.max(1,a.answers_accepted+a.answers_unmatched+a.answers_bad_proof);
 rows(bA.children[3],[['Answers accepted',a.answers_accepted],['Unmatched or late answers',a.answers_unmatched,1],['Wrong proof',a.answers_bad_proof,1],['In flight now',d.pending],['Waiting for a name lookup',d.to_resolve]],Math.max(px,d.pending,d.to_resolve,1));
 rows(bA.children[5],[['HTTP requests',a.http_requests]],Math.max(1,a.http_requests));
 T($('#acHint'),'counted since the master started');
 var ok=[],bad=[],tot=0;d.registry.replies.forEach(function(r){tot+=r[1];(OKS[r[0]]?ok:bad).push([r[0].replace(/_/g,' '),r[1],OKS[r[0]]?0:1])});
 if(!bR._built){bR._built=true;bR.append(E('div','sect','Accepted'),E('div','rows'),E('div','sect','Refused'),E('div','rows'))}
 rows(bR.children[1],ok.length?ok:[['none yet',0]],Math.max(1,tot));rows(bR.children[3],bad.length?bad:[['none yet',0]],Math.max(1,tot));
 T($('#rpHint'),num(tot)+' answered since start')}

/* ---------- nicks ---------- */
function renderNicks(){
 var d=S.d,g=d.registry,pd=g.per_day||[],host=$('#perDay'),mx=1;pd.forEach(function(x){if(x[1]>mx)mx=x[1]});
 if(host._n!==pd.length){host.replaceChildren();var bars=E('div','pd'),ax=E('div','pdw');pd.forEach(function(){var c=E('div');c.appendChild(E('i'));bars.appendChild(c);ax.appendChild(E('div'))});host.append(bars,ax);host._n=pd.length}
 pd.forEach(function(x,i){var c=host.children[0].children[i];c.firstChild.style.height=(100*x[1]/mx)+'%';c.title=day(x[0])+': '+x[1]+' new nicks';c.className=i===pd.length-1?'today':'';
  T(host.children[1].children[i],i%2===(pd.length-1)%2?day(x[0]).slice(3):'')});
 T($('#pdHint'),'last '+pd.length+' days, busiest '+mx);
 var l=$('#capLine');l.replaceChildren();
 [['Rolling day',g.day_count+' of '+(g.day_cap||'no cap')],['Per address',g.ip_cap+' per day'],['Addresses tracked',g.tracked_ips],['Reserved names',g.reserved||0]].forEach(function(a){var s=E('span');s.append(document.createTextNode(a[0]+' '),E('b','',a[1]));l.appendChild(s)});
 var st=$('#nkStrip');if(!st.children.length){['Nicks','Transfers pending','New in window'].forEach(function(k){var c=E('div'),v=E('div','v');v.append(E('span'));c.append(E('div','k',k),v,E('div','s'));st.appendChild(c)})}
 function sk(i,v,s){T(st.children[i].querySelector('.v span'),v);T(st.children[i].querySelector('.s'),s||'')}
 sk(0,num(g.nicks),'registered');sk(1,g.pending_transfers,'recovery holds running');sk(2,g.day_count,g.day_cap?'of '+g.day_cap+' allowed':'no global cap')}
function renderLookup(){
 var dl=$('#nickRes'),r=S.lookup;dl.replaceChildren();dl._n=undefined;if(!r)return;
 var rows=r.error?[['Result',r.error]]:!r.found?[['Result',r.reserved?'Reserved name':'No such nick']]:[['Nick',r.display],['Key fingerprint',r.fingerprint,'mono'],['Registered',when(r.created)],['Last seen',when(r.last_seen)],['Transfer pending',r.pending_until?'until '+when(r.pending_until):'no'],['State',r.reserved?'Reserved':r.expired?'Expired (can be taken again)':'Active']];
 rows.forEach(function(x){dl.append(E('dt','',x[0]));var dd=E('dd',x[2]||'',x[1]);dl.appendChild(dd)})}

/* ---------- orchestration ---------- */
function renderAll(){renderHeader();renderKpis();drawCharts();renderFresh();renderRelays();renderActivity();renderNicks();renderInsp();
 [].forEach.call(document.querySelectorAll('.ipt'),function(ib){A(ib,'aria-pressed',S.showIp);T(ib,S.showIp?'Addresses visible':'Addresses hidden')})}
function setConn(c){
 S.conn=c;var gate=$('#gate'),bn=$('#banner');var showGate=c==='key'||(c==='offline'&&!S.d)||c==='loading';
 bn.hidden=!(c==='offline'&&S.d);bn.className='banner';if(c==='offline'&&S.d)T(bn,'Lost contact with the master. These numbers are from '+dur(Date.now()-S.lastOk)+' ago and the page keeps retrying.');
 gate.hidden=!showGate;$('#live').hidden=showGate;$('#insp').hidden=showGate;
 if(showGate){gate.replaceChildren();var st=E('div','card'),n=E('div','note');
  if(c==='key'){n.append(E('h3','','This address needs the admin key'),E('p','','Open the link with ?key= and the token stored in master_admin.key in the master data folder.'));var bt=E('button','btn pri','Try again');bt.type='button';bt.addEventListener('click',function(){location.reload()});n.appendChild(bt)}
  else if(c==='offline')n.append(E('h3','','The master is not answering'),E('p','','The panel could not reach the master admin port. Check that the master is running with --admin-port. The page retries on its own.'));
  else{st.className='skel';n.append(E('h3','','Reading the master'),E('p','','Waiting for the first snapshot.'))}
  st.appendChild(n);gate.appendChild(st)}
 renderHeader()}
var P=UI.poller({every:2000,url:function(){return '/api/state'},headers:H,onKey:function(){setConn('key')},onData:function(d){S.lastOk=Date.now();ingest(d);setConn('live');renderAll()},onOffline:function(){setConn('offline')}});
function wire(){
 UI.navIcons();buildKpis();buildCharts();buildHead();UI.wireDialog();
 UI.nav('ov',function(v){$('#winSeg').hidden=v!=='ov';if(innerWidth<=1180&&S.sel){S.sel=null;renderAll()}if(S.d)drawCharts()});
 if(window.ResizeObserver)new ResizeObserver(function(){drawCharts()}).observe($('#cRelays'));
 [].forEach.call(document.querySelectorAll('.ipt'),function(b){b.addEventListener('click',function(){S.showIp=!S.showIp;renderAll()})});
 $('#winSeg').addEventListener('click',function(e){var b=e.target.closest('button');if(!b)return;S.win=+b.dataset.w;[].forEach.call($('#winSeg').children,function(x){A(x,'aria-pressed',x===b)});drawCharts()});
 $('#q').addEventListener('input',function(e){S.q=e.target.value;renderRelays()});
 $('#nickForm').addEventListener('submit',function(e){e.preventDefault();var v=$('#nickIn').value.trim();if(!v)return;
  fetch('/api/nick?name='+encodeURIComponent(v),{headers:H(),cache:'no-store'}).then(function(r){if(!r.ok)throw r.status;return r.json()}).then(function(j){S.lookup=j;renderLookup()}).catch(function(x){UI.toast('Lookup failed ('+x+').',true)})});
 document.addEventListener('keydown',function(e){if(e.key==='Escape'&&!document.querySelector('dialog[open]')&&S.sel&&!/INPUT/.test(document.activeElement.tagName)){S.sel=null;renderAll()}});
 setConn('loading');P.start()}
wire();
})();
)PG");
  return text;
}

}  // namespace page_detail

inline const std::string& PanelHtml() {
  static const std::string html = online::admin_ui::Page(
      "Master server - admin panel", page_detail::Css(), page_detail::Body(), page_detail::Script());
  return html;
}

}  // namespace larecomp::master_admin
