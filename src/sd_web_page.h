#pragma once
#include <Arduino.h>
// The web page served by sd_web_screen.cpp (plain HTML + JS, nothing from the internet).
static const char SD_WEB_PAGE[] PROGMEM = R"PAGE(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>T-Watch SD</title><link rel="icon" href="data:,">
<style>
:root{color-scheme:dark}*{box-sizing:border-box}
body{margin:0 auto;max-width:820px;padding:16px;background:#0b0b0b;color:#eee;font:16px/1.4 system-ui,sans-serif}
h1{font-size:18px;margin:0 0 12px;color:#3c6;letter-spacing:2px}
button,label.b{display:inline-block;min-height:40px;padding:8px 14px;border:1px solid #444;border-radius:8px;background:#1c1c1c;color:#eee;font:inherit;cursor:pointer}
button:hover,label.b:hover{background:#2a2a2a}button:disabled{opacity:.5}
:focus-visible{outline:2px solid #3c6}
.row{display:flex;flex-wrap:wrap;gap:8px;margin:10px 0;align-items:center}
#crumbs button,.name{border:0;background:none;padding:8px 4px;color:#7cf;text-align:left;overflow-wrap:anywhere}
ul{list-style:none;margin:0;padding:0}li{display:flex;gap:8px;align-items:center;border-top:1px solid #2a2a2a;padding:4px 0}
.name{flex:1;min-width:0}.size{color:#999;font-size:14px;white-space:nowrap}
#msg{min-height:24px;color:#3c6}#msg.err{color:#f66}
#note{background:#430;padding:10px;border-radius:8px}
textarea{width:100%;height:60vh;background:#111;color:#eee;border:1px solid #444;border-radius:8px;padding:10px;font:15px/1.5 ui-monospace,Consolas,monospace;white-space:pre;overflow:auto}
body.drop{outline:3px dashed #3c6}[hidden]{display:none!important}
</style></head><body>
<h1>T-WATCH SD</h1><p id="note" hidden></p><div id="msg" role="status"></div>
<div id="browse">
 <div class="row" id="quick"></div>
 <div class="row" id="crumbs"></div>
 <div class="row"><label class="b">Upload files<input id="up" type="file" multiple hidden></label><button id="new">New text file</button></div>
 <ul id="list"></ul>
</div>
<div id="edit" hidden>
 <div class="row"><b id="ename"></b></div>
 <textarea id="txt" spellcheck="false" autocapitalize="off" autocomplete="off" aria-label="File content"></textarea>
 <div class="row"><button id="save">Save</button><button id="close">Close</button></div>
</div>
<script>
const $=id=>document.getElementById(id),MAX_EDIT=65536;
const QUICK=['/HttpRequests/config.txt','/HttpRequests/requests.txt','/Settings/wifi_passwords.txt'];
let dir='/HttpRequests',files=[],ed=null;
const url=(a,p,x='')=>'/api/'+a+'?path='+encodeURIComponent(p)+x;
const join=n=>(dir==='/'?'':dir)+'/'+n;
function msg(t,err){$('msg').textContent=t;$('msg').className=err?'err':''}
function btn(t,f,c){const b=document.createElement('button');b.textContent=t;b.onclick=f;if(c)b.className=c;return b}
const size=n=>n<1024?n+' B':n<1048576?(n/1024).toFixed(1)+' KB':(n/1048576).toFixed(1)+' MB';
async function call(u,o){
  let r;try{r=await fetch(u,o)}catch(e){throw Error('The watch does not answer. Is "SD over WiFi" still open on it?')}
  if(!r.ok)throw Error(await r.text()||'error '+r.status);return r}
async function go(d){
  try{const j=await(await call(url('ls',d))).json();dir=d;files=j.files;
    $('note').textContent=j.note;$('note').hidden=!j.note;draw();if(j.more)msg('Only the first '+files.length+' entries are shown')
  }catch(e){if(d!=='/'&&e.message==='no such folder')return go('/');msg(e.message,1)}}
function draw(){
  const c=$('crumbs');c.replaceChildren(btn('SD card',()=>go('/')));let p='';
  for(const s of dir.split('/').filter(Boolean)){p+='/'+s;const t=p;c.append('/',btn(s,()=>go(t)))}
  files.sort((a,b)=>(b.d||0)-(a.d||0)||a.n.localeCompare(b.n));
  $('list').replaceChildren(...files.map(f=>{
    const li=document.createElement('li'),p=join(f.n);
    if(f.d){li.append(btn(f.n+'/',()=>go(p),'name'));return li}
    const s=document.createElement('span');s.className='size';s.textContent=size(f.s);
    li.append(btn(f.n,()=>open_(p,f.s),'name'),s,btn('Download',()=>load(p)),btn('Delete',()=>del(p)));return li}));
}
function load(p){const a=document.createElement('a');a.href=url('get',p);a.download=p.split('/').pop();a.click()}
async function open_(p,s){
  if(s>MAX_EDIT)return msg('Too big to edit here, use Download',1);
  msg('Opening...');
  try{const b=await(await call(url('get',p))).arrayBuffer();let t;
    try{t=new TextDecoder('utf-8',{fatal:true,ignoreBOM:true}).decode(b);if(t.includes('\0'))throw 0}
    catch(e){return msg('Not a UTF-8 text file, use Download',1)}
    edit(p,t);msg('')
  }catch(e){msg(e.message,1)}}
function edit(p,t){
  const bom=t.startsWith('\uFEFF');if(bom)t=t.slice(1);
  ed={p,bom,crlf:t.includes('\r\n')};$('ename').textContent=p;$('txt').value=t;ed.was=$('txt').value;
  $('browse').hidden=true;$('edit').hidden=false;$('txt').focus()}
const dirty=()=>ed&&$('txt').value!==ed.was;
function close_(){if(dirty()&&!confirm('Close without saving?'))return;ed=null;$('edit').hidden=true;$('browse').hidden=false;msg('');go(dir)}
function put(p,blob,force){return new Promise((ok,no)=>{
  const x=new XMLHttpRequest(),d=new FormData();d.append('f',blob,'f');
  x.open('POST',url('put',p,force?'&force=1':''));x.setRequestHeader('X-Watch','1');
  x.upload.onprogress=e=>{if(e.lengthComputable)msg('Sending '+p.split('/').pop()+' '+Math.round(e.loaded*100/e.total)+'%')};
  x.onload=()=>x.status===200?ok(true):x.status===422&&!force?
    (confirm('The watch may not get online with this file:\n'+x.responseText+'\n\nSave anyway?')?put(p,blob,1).then(ok,no):ok(false)):
    no(Error(x.responseText||'error '+x.status));
  x.onerror=()=>no(Error('The connection broke off, the file on the watch was not changed'));x.send(d)})}
async function save(){
  const raw=$('txt').value;let t=raw;if(ed.crlf)t=t.replace(/\n/g,'\r\n');if(ed.bom)t='\uFEFF'+t;
  $('save').disabled=true;
  try{if(await put(ed.p,new Blob([t]))){ed.was=raw;msg('Saved '+ed.p)}else msg('Not saved')}catch(e){msg(e.message,1)}
  $('save').disabled=false}
async function upload(list){
  let n=0;try{for(const f of list){
    if(files.some(x=>x.n.toLowerCase()===f.name.toLowerCase())&&!confirm('Replace '+f.name+'?'))continue;
    if(await put(join(f.name),f))n++}
    await go(dir);msg(n+' file(s) uploaded')
  }catch(e){await go(dir);msg(e.message,1)}}
async function del(p){
  if(!confirm('Delete '+p+'?'))return;
  try{await call(url('del',p),{method:'POST',headers:{'X-Watch':'1'}});await go(dir);msg('Deleted '+p)}catch(e){msg(e.message,1)}}
QUICK.forEach(p=>$('quick').append(btn(p.split('/').pop(),()=>open_(p,0))));
$('up').onchange=async e=>{await upload([...e.target.files]);e.target.value=''};
$('new').onclick=()=>{const n=prompt('File name','new.txt');if(!n)return;
  if(files.some(x=>x.n.toLowerCase()===n.toLowerCase()))return msg('This name is taken',1);edit(join(n),'');ed.was=null};
$('save').onclick=save;$('close').onclick=close_;
$('txt').onkeydown=e=>{if((e.ctrlKey||e.metaKey)&&e.key==='s'){e.preventDefault();save()}};
ondragover=e=>{e.preventDefault();if(!ed)document.body.classList.add('drop')};
ondragleave=()=>document.body.classList.remove('drop');
ondrop=e=>{e.preventDefault();document.body.classList.remove('drop');if(!ed&&e.dataTransfer.files.length)upload([...e.dataTransfer.files])};
onbeforeunload=e=>{if(dirty())e.preventDefault()};
go(dir);
</script></body></html>)PAGE";
