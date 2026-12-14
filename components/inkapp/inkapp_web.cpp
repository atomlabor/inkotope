// Dateien per WLAN: http://<gerät>/dateien – Bücher, Bilder und Apps vom Handy oder Rechner auf die
// SD-Karte der Sticky laden, Ordner ansehen, löschen. Apps als ZIP nach /apps werden gleich installiert.
#include "inkapp.h"
#include "inkapp_sd.h"
#include "inkapp_web.h"

#include <algorithm>

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#if defined(USE_ESP32) && defined(USE_WEBSERVER)
#include "esphome/components/web_server_base/web_server_base.h"
#include <esp_heap_caps.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#define INK_WEB 1
#endif

namespace esphome {
namespace inkapp {

#ifdef INK_WEB
static const char *const TAG = "inkapp.web";

static const char SEITE[] = R"HTML(<!doctype html><html lang="de"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Inkotope · Dateien</title>
<style>
body{font:16px/1.45 system-ui,-apple-system,sans-serif;margin:0;background:#f4f4f2;color:#111}
header{background:#111;color:#fff;padding:14px 18px;display:flex;align-items:center;justify-content:space-between;gap:12px}
.mark{display:flex;align-items:center;gap:10px;font-weight:700;font-size:19px;letter-spacing:0.02em}
.badge{border:1px solid #fff;border-radius:7px;padding:2px 8px;font-size:12px;letter-spacing:0.08em}
.sub{font-size:13px;color:#d6d6d2;font-weight:400}
main{max-width:780px;margin:0 auto;padding:14px}
.k{background:#fff;border:2px solid #111;border-radius:12px;padding:14px;margin-bottom:14px}
.erk{margin:0 0 10px;font-size:14px;color:#333}
.pfad{font-weight:700;word-break:break-all}
.schnell button,.zeile button,#drop button,.opts button{font:inherit;border:2px solid #111;background:#fff;border-radius:10px;padding:6px 12px;cursor:pointer}
.schnell button{margin:4px 6px 4px 0}
button.voll{background:#111;color:#fff}
.opts{display:flex;flex-wrap:wrap;gap:14px;align-items:center;margin-top:12px;padding:10px 12px;background:#fafaf8;border:1px solid #bbb;border-radius:10px;font-size:14px}
.opts label{display:inline-flex;align-items:center;gap:6px;cursor:pointer}
.opts select{font:inherit;font-size:13px;padding:4px 8px;border:1px solid #111;border-radius:7px;background:#fff}
#prevBox{display:none;margin-top:12px;padding-top:12px;border-top:1px solid #ddd}
#prevBox.an{display:block}
#prevCanvas{max-width:100%;height:auto;border:1px solid #111;border-radius:8px;display:block;margin-top:8px}
.zeile{display:flex;align-items:center;gap:10px;padding:8px 2px;border-bottom:1px solid #ddd}
.zeile:last-child{border-bottom:0}.zeile .n{flex:1;word-break:break-all;cursor:default}.zeile .n.d{cursor:pointer;font-weight:600}
#todo .td{display:flex;align-items:center;gap:10px;padding:7px 2px;border-bottom:1px solid #ddd}
#todo .td input{width:22px;height:22px}
#todo .td span{flex:1;word-break:break-word}
#todo .td.fertig span{text-decoration:line-through;color:#777}
#todo .td button{font:inherit;border:2px solid #111;background:#fff;border-radius:10px;padding:2px 10px;cursor:pointer}
#todoNeu{display:flex;gap:8px;margin-top:10px}
#todoNeu input{flex:1;font:inherit;padding:7px 10px;border:2px solid #111;border-radius:10px}
#todoNeu button,#todoKn button{font:inherit;border:2px solid #111;background:#111;color:#fff;border-radius:10px;padding:6px 14px;cursor:pointer}
#todoKn{margin-top:10px;display:flex;gap:8px;flex-wrap:wrap}#todoKn button{background:#fff;color:#111}
.zeile .g{color:#666;font-size:14px;white-space:nowrap}
.kn{display:flex;gap:6px}.kn button,.kn .btn{min-width:38px;text-align:center;text-decoration:none;color:#111;border:2px solid #111;background:#fff;border-radius:10px;padding:6px 10px;font:inherit}
#drop{border:2px dashed #111;border-radius:12px;padding:22px;text-align:center}
#drop.an{background:#e8e8e2}
#log div{padding:4px 0;font-size:15px}.f{color:#b00}
progress{width:100%;height:14px}
small{color:#555}
</style></head><body>
<header>
  <div class="mark"><span class="badge">INKOTOPE</span><span data-i="title">Dateien auf der SD-Karte</span></div>
  <span class="sub">reTerminal Sticky · <a href="#" id="sprache" style="color:#fff"></a></span>
</header>
<main>
<div class="k">
  <p class="erk" data-i="intro"></p>
  <div class="pfad" id="pfad">/</div><small id="status"></small>
  <div class="schnell">
    <button onclick="geh('/')" data-i="card">Karte</button>
    <button onclick="geh('/buecher')" data-i="books">Bücher</button>
    <button onclick="geh('/bilder')" data-i="pics">Bilder</button>
    <button onclick="geh('/apps')">Apps</button>
    <button onclick="neuer()" data-i="newdir">+ Ordner</button>
  </div>
</div>
<div class="k">
  <div id="drop">
    <b data-i="drop">Dateien hierher ziehen</b> <span data-i="or">oder</span> <button class="voll" onclick="document.getElementById('wahl').click()" data-i="choose">Dateien wählen</button>
    <input type="file" id="wahl" multiple hidden>
    <div><small data-i="droph"></small></div>
  </div>
  <div class="opts">
    <label><input type="checkbox" id="resChk" checked onchange="vorschau()"> <span data-i="shrink">Bilder automatisch verkleinern</span></label>
    <label><span data-i="max">Max.:</span> <select id="resDim" onchange="vorschau()">
      <option value="800x480" data-i="land">800 × 480 (Quer)</option>
      <option value="480x800" data-i="port">480 × 800 (Hoch)</option>
      <option value="800x800">800 × 800</option>
    </select></label>
    <label><input type="checkbox" id="resHq" onchange="vorschau()"> <span data-i="contrast">Kontrast anheben</span></label>
  </div>
  <div id="prevBox">
    <small id="prevInfo"></small>
    <canvas id="prevCanvas"></canvas>
  </div>
  <progress id="fort" value="0" max="1" hidden></progress>
  <div id="log"></div>
</div>
<div class="k" id="todo"><b data-i="todoT">To-Do-Liste</b> <small id="todoSt"></small>
  <div id="todoL"></div>
  <div id="todoNeu"><input id="todoIn" data-ph="todoPh" maxlength="300"><button onclick="todoAdd()" data-i="todoAdd">Hinzufügen</button></div>
  <div id="todoKn"><button onclick="todoClean()" data-i="todoClean">Erledigte entfernen</button></div>
</div>
<div class="k" id="liste">…</div>
</main>
<script>
const I={de:{title:'Dateien auf der SD-Karte',intro:'Verwalte <code>dashboard.json</code>, Bücher, Bilder und Apps direkt auf der SD-Karte. Große Fotos werden vor dem Hochladen automatisch passend für das E-Ink-Display verkleinert.',
card:'Karte',books:'Bücher',pics:'Bilder',newdir:'+ Ordner',drop:'Dateien hierher ziehen',or:'oder',choose:'Dateien wählen',
droph:'landen im Ordner oben · EPUB, TXT, Bilder, Lua-Apps als ZIP (in „Apps“ werden sie gleich installiert)',shrink:'Bilder automatisch verkleinern',max:'Max.:',
land:'800 × 480 (Quer)',port:'480 × 800 (Hoch)',contrast:'Kontrast anheben',loading:'lädt …',back:'‹ zurück',empty:'leer',err:'Fehler',cardst:'Karte: ',
view:'Ansehen',dl:'Herunterladen',more:'Umbenennen, Verschieben, Kopieren',del:'Löschen',delq:'„{n}“ löschen?',deldir:' Der Ordner wird mit Inhalt gelöscht.',
deleted:'gelöscht: ',errc:'Fehler: ',menu:'„{n}“\n1 = umbenennen, 2 = verschieben, 3 = kopieren',newname:'Neuer Name',target:'Zielordner (z. B. /buecher)',
dirname:'Name des neuen Ordners',todoT:'To-Do-Liste',todoAdd:'Hinzufügen',todoPh:'Neuer Punkt …',todoClean:'Erledigte entfernen',todoSaved:'gespeichert – erscheint auf der Sticky (auch an der Uhr, wenn angeheftet)',todoEmpty:'Noch keine Punkte.',todoDel:'Entfernen',dirok:'Ordner angelegt: ',sent:'übertragen, Sticky schreibt {n} auf die Karte …',abort:'Verbindung abgebrochen',other:'English'},
en:{title:'Files on the SD card',intro:'Manage <code>dashboard.json</code>, books, pictures and apps right on the SD card. Large photos are scaled down to fit the e-ink display before upload.',
card:'Card',books:'Books',pics:'Pictures',newdir:'+ Folder',drop:'Drop files here',or:'or',choose:'Choose files',
droph:'go into the folder above · EPUB, TXT, pictures, Lua apps as ZIP (installed right away in “Apps”)',shrink:'Scale pictures down automatically',max:'Max.:',
land:'800 × 480 (landscape)',port:'480 × 800 (portrait)',contrast:'Boost contrast',loading:'loading …',back:'‹ back',empty:'empty',err:'Error',cardst:'Card: ',
view:'View',dl:'Download',more:'Rename, move, copy',del:'Delete',delq:'Delete “{n}”?',deldir:' The folder and everything in it will be deleted.',
deleted:'deleted: ',errc:'Error: ',menu:'“{n}”\n1 = rename, 2 = move, 3 = copy',newname:'New name',target:'Target folder (e.g. /buecher)',
dirname:'Name of the new folder',todoT:'To-do list',todoAdd:'Add',todoPh:'New item …',todoClean:'Remove done',todoSaved:'saved – shows up on the Sticky (on the clock too, if pinned)',todoEmpty:'No items yet.',todoDel:'Remove',dirok:'Folder created: ',sent:'sent, Sticky is writing {n} to the card …',abort:'Connection lost',other:'Deutsch'}};
let LANG=(new URLSearchParams(location.search).get('lang'))||localStorage.getItem('ink_lang')||(navigator.language||'en').slice(0,2);
if(!I[LANG])LANG='en';
function T(k,n){return (I[LANG][k]||I.de[k]||k).replace('{n}',n||'')}
function texte(){document.documentElement.lang=LANG;document.title='Inkotope · '+T('title');
 document.querySelectorAll('[data-i]').forEach(e=>{e.innerHTML=T(e.dataset.i)});
 document.querySelectorAll('[data-ph]').forEach(e=>{e.placeholder=T(e.dataset.ph)});
 const s=document.getElementById('sprache');s.textContent=T('other');
 s.onclick=ev=>{ev.preventDefault();LANG=LANG==='de'?'en':'de';try{localStorage.setItem('ink_lang',LANG)}catch(x){}texte();geh(dir);todoZeig()}}
let dir='/';const $=i=>document.getElementById(i);
function gr(b){return b>1048576?(b/1048576).toFixed(1)+' MB':b>1024?Math.round(b/1024)+' KB':b+' B'}
function log(t,f){const d=document.createElement('div');d.textContent=t;if(f)d.className='f';$('log').prepend(d)}
function pj(a,b){return (a.endsWith('/')?a:a+'/')+b}
function istBild(f){return f&&((f.type&&f.type.startsWith('image/'))||/\.(jpe?g|png|webp|bmp)$/i.test(f.name))}

function verkleinern(f){
  return new Promise(res=>{
    if(!istBild(f)||!$('resChk').checked)return res(f);
    const [mw,mh]=$('resDim').value.split('x').map(Number);
    const hq=$('resHq').checked;
    const r=new FileReader();
    r.onload=ev=>{
      const img=new Image();
      img.onload=()=>{
        const s=Math.min(1,(mw||800)/img.width,(mh||480)/img.height);
        const tw=Math.max(1,Math.round(img.width*s));
        const th=Math.max(1,Math.round(img.height*s));
        const c=$('prevCanvas');c.width=tw;c.height=th;
        const ctx=c.getContext('2d');
        ctx.fillStyle='#ffffff';ctx.fillRect(0,0,tw,th);
        ctx.drawImage(img,0,0,tw,th);
        if(hq){
          const id=ctx.getImageData(0,0,tw,th),d=id.data;
          for(let i=0;i<d.length;i+=4){
            const lum=0.299*d[i]+0.587*d[i+1]+0.114*d[i+2];
            const v=Math.max(0,Math.min(255,(lum-128)*1.3+128));
            d[i]=d[i+1]=d[i+2]=v;
          }
          ctx.putImageData(id,0,0);
        }
        c.toBlob(b=>{
          const out=b||f;
          $('prevBox').classList.add('an');
          $('prevInfo').textContent=f.name+': '+img.width+'×'+img.height+' ('+gr(f.size)+') → '+tw+'×'+th+' ('+gr(out.size)+')';
          res(out);
        },'image/jpeg',0.85);
      };
      img.src=ev.target.result;
    };
    r.readAsDataURL(f);
  });
}

async function vorschau(){
  const files=$('wahl').files;
  if(!files||!files.length){$('prevBox').classList.remove('an');return}
  for(const f of files){if(istBild(f)){await verkleinern(f);break}}
}

async function api(w,p,body){const r=await fetch('/dateien/api/'+w+'?path='+encodeURIComponent(p),{method:body===undefined&&w==='list'?'GET':'POST',body:body,headers:{'Content-Type':'application/octet-stream'}});let j;try{j=await r.json()}catch(e){j={ok:false,msg:'HTTP '+r.status}}return j}
async function geh(d){dir=d;$('pfad').textContent=d;$('liste').textContent=T('loading');const j=await api('list',d);
 if(!j.ok){$('liste').textContent=j.msg||T('err');return}
 $('status').textContent=T('cardst')+j.status;const L=$('liste');L.innerHTML='';
 if(d!=='/'){const z=document.createElement('div');z.className='zeile';z.innerHTML='<span class="n d">'+T('back')+'</span>';z.onclick=()=>geh(d.replace(/\/[^\/]+\/?$/,'')||'/');L.append(z)}
 if(!j.items.length){const z=document.createElement('div');z.className='zeile';z.innerHTML='<span class="n">'+T('empty')+'</span>';L.append(z)}
 for(const e of j.items){const z=document.createElement('div');z.className='zeile';const n=document.createElement('span');n.className='n'+(e.d?' d':'');n.textContent=(e.d?'📁 ':'')+e.n;
  if(e.d)n.onclick=()=>geh(pj(d,e.n));const g=document.createElement('span');g.className='g';g.textContent=e.d?'':gr(e.s);
  const p=pj(d,e.n);const k=document.createElement('span');k.className='kn';
  if(!e.d&&/\.(txt|md|lua|json|log|csv|ini|ya?ml|xml|opf|ncx|css|js|x?html?|jpe?g|png|gif|bmp|pdf)$/i.test(e.n)){const v=document.createElement('a');v.textContent='👁';v.title=T('view');v.target='_blank';v.href='/dateien/api/view?path='+encodeURIComponent(p);v.className='btn';k.append(v)}
  if(!e.d){const a=document.createElement('a');a.textContent='⇩';a.title=T('dl');a.href='/dateien/api/download?path='+encodeURIComponent(p);a.className='btn';k.append(a)}
  const m=document.createElement('button');m.textContent='…';m.title=T('more');m.onclick=()=>menue(e,p);k.append(m);
  const b=document.createElement('button');b.textContent='✕';b.title=T('del');b.onclick=async()=>{if(!confirm(T('delq',e.n)+(e.d?T('deldir'):'')))return;const r=await api('delete',p,'');log((r.ok?T('deleted'):T('errc'))+e.n+(r.ok?'':' – '+r.msg),!r.ok);geh(d)};k.append(b);
  z.append(n,g,k);L.append(z)}}
async function ziel(w,p,to){const r=await fetch('/dateien/api/'+w+'?path='+encodeURIComponent(p)+'&to='+encodeURIComponent(to),{method:'POST',body:'',headers:{'Content-Type':'application/octet-stream'}});let j;try{j=await r.json()}catch(x){j={ok:false,msg:'HTTP '+r.status}}return j}
async function menue(e,p){const w=prompt(T('menu',e.n),'1');if(!w)return;
 let to;if(w==='1'){const n=prompt(T('newname'),e.n);if(!n||n===e.n)return;to=pj(dir,n)}
 else if(w==='2'||w==='3'){to=prompt(T('target'),dir);if(!to)return;to=pj(to,e.n)}else return;
 const r=await ziel(w==='3'?'copy':'rename',p,to);log((r.ok?'✓ ':'✗ ')+e.n+': '+r.msg,!r.ok);geh(dir)}
async function neuer(){const n=prompt(T('dirname'));if(!n)return;const r=await api('mkdir',pj(dir,n),'');log(r.ok?T('dirok')+n:T('errc')+r.msg,!r.ok);geh(dir)}
function hoch(f,ziel){return new Promise(res=>{const x=new XMLHttpRequest();x.open('POST','/dateien/api/upload?path='+encodeURIComponent(ziel));
 x.setRequestHeader('Content-Type','application/octet-stream');$('fort').hidden=false;
 x.upload.onprogress=e=>{if(e.lengthComputable){$('fort').max=e.total;$('fort').value=e.loaded}};
 x.upload.onload=()=>log(T('sent',f.name));
 x.onload=()=>{let j;try{j=JSON.parse(x.responseText)}catch(e){j={ok:false,msg:'HTTP '+x.status}}res(j)};x.onerror=()=>res({ok:false,msg:T('abort')});x.send(f)})}
async function senden(files){
  for(const raw of files){
    const f=await verkleinern(raw);
    const outName=istBild(raw)&&f!==raw?raw.name.replace(/\.(png|webp|bmp|jpe?g)$/i,'.jpg'):raw.name;
    const r=await hoch(f,pj(dir,outName));
    log((r.ok?'✓ ':'✗ ')+outName+': '+r.msg,!r.ok);
  }
  $('fort').hidden=true;geh(dir);
}
$('wahl').onchange=e=>{vorschau();senden(e.target.files)};const D=$('drop');
D.ondragover=e=>{e.preventDefault();D.classList.add('an')};D.ondragleave=()=>D.classList.remove('an');
D.ondrop=e=>{e.preventDefault();D.classList.remove('an');senden(e.dataTransfer.files)};
// ---------- To-Do-Liste: /notizen/todos.txt, Zeilen "[ ] Text" / "[x] Text"
let todos=[];const TP='/notizen/todos.txt';
async function todoLaden(){try{const r=await fetch('/dateien/api/view?path='+encodeURIComponent(TP));
 const t=r.ok?await r.text():'';todos=t.split('\n').map(z=>z.replace('\r','')).filter(z=>z.trim()).map(z=>{const m=z.match(/^\s*\[([ xX])\]\s*(.*)$/);return m?{t:m[2].trim(),d:m[1]!==' '}:{t:z.trim(),d:false}}).filter(e=>e.t)}catch(e){todos=[]}todoZeig()}
function todoZeig(){const L=$('todoL');L.innerHTML='';if(!todos.length){L.textContent=T('todoEmpty');return}
 todos.forEach((e,i)=>{const z=document.createElement('div');z.className='td'+(e.d?' fertig':'');const c=document.createElement('input');c.type='checkbox';c.checked=e.d;
  c.onchange=()=>{e.d=c.checked;todoSpeichern()};const s=document.createElement('span');s.textContent=e.t;const b=document.createElement('button');b.textContent='✕';b.title=T('todoDel');
  b.onclick=()=>{todos.splice(i,1);todoSpeichern()};z.append(c,s,b);L.append(z)})}
async function todoSpeichern(){todoZeig();const body=todos.map(e=>(e.d?'[x] ':'[ ] ')+e.t).join('\n');
 const r=await fetch('/dateien/api/upload?path='+encodeURIComponent(TP),{method:'POST',body:body,headers:{'Content-Type':'application/octet-stream'}});
 let j;try{j=await r.json()}catch(x){j={ok:false,msg:'HTTP '+r.status}}$('todoSt').textContent=j.ok?T('todoSaved'):T('errc')+j.msg;if(j.ok&&dir==='/notizen')geh(dir)}
function todoAdd(){const v=$('todoIn').value.replace(/[\r\n]+/g,' ').trim();if(!v)return;todos.unshift({t:v,d:false});$('todoIn').value='';todoSpeichern()}
function todoClean(){todos=todos.filter(e=>!e.d);todoSpeichern()}
$('todoIn').addEventListener('keydown',e=>{if(e.key==='Enter')todoAdd()});
texte();geh('/');todoLaden();
</script></body></html>)HTML";

class DateiHandler : public AsyncWebHandler {
 public:
  bool canHandle(AsyncWebServerRequest *request) const override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef u = request->url_to(buf);
    return u.size() >= 8 && strncmp(u.c_str(), "/dateien", 8) == 0;
  }

  void handleBody(AsyncWebServerRequest *request, uint8_t *data, size_t len, size_t index, size_t total) override {
    if (index == 0) {
      this->upload_.clear();
      this->zu_gross_ = false;
      size_t frei = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
      size_t grenze = frei > 1024 * 1024 ? std::min<size_t>(frei - 768 * 1024, 7 * 1024 * 1024) : 0;
      if (total > grenze) {
        this->zu_gross_ = true;
        this->grenze_ = grenze;
      } else {
        this->upload_.reserve(total);
      }
    }
    if (!this->zu_gross_)
      this->upload_.append((const char *) data, len);
  }

  void handleRequest(AsyncWebServerRequest *request) override {
    char buf[AsyncWebServerRequest::URL_BUF_SIZE];
    std::string u = request->url_to(buf).str();
    if (u == "/dateien" || u == "/dateien/") {
      request->send(200, "text/html; charset=utf-8", SEITE);
      return;
    }
    std::string path = request->arg("path");
    if (path.empty() || path[0] != '/' || path.find("..") != std::string::npos) {
      this->antwort_(request, 400, false, "ungültiger Pfad");
      return;
    }
    while (path.size() > 1 && path.back() == '/')
      path.pop_back();
    if (u == "/dateien/api/download" || u == "/dateien/api/view") {
      this->download_(request, path, u == "/dateien/api/view");
      return;
    }
    int kind = 0;
    if (u == "/dateien/api/list")
      kind = 1;
    else if (u == "/dateien/api/rename")
      kind = 5;
    else if (u == "/dateien/api/copy")
      kind = 6;
    else if (u == "/dateien/api/upload")
      kind = 2;
    else if (u == "/dateien/api/delete")
      kind = 3;
    else if (u == "/dateien/api/mkdir")
      kind = 4;
    if (kind == 0) {
      this->antwort_(request, 404, false, "unbekannt");
      return;
    }
    if (kind == 2 && this->zu_gross_) {
      this->antwort_(request, 413, false,
                     "zu groß – gerade passen höchstens " + std::to_string(this->grenze_ / (1024 * 1024)) + " MB");
      return;
    }
    static SdJob job;
    if (!job.done && job.kind != 0) {
      this->antwort_(request, 503, false, "die Sticky ist noch mit dem letzten Auftrag beschäftigt");
      return;
    }
    job = SdJob{};
    job.kind = kind;
    job.path = path;
    if (kind == 5 || kind == 6) {
      job.to = request->arg("to");
      if (job.to.empty() || job.to[0] != '/' || job.to.find("..") != std::string::npos) {
        this->antwort_(request, 400, false, "ungültiges Ziel");
        return;
      }
    }
    if (kind == 2)
      job.data = std::move(this->upload_);
    this->upload_.clear();
    if (!sd_job_submit(&job)) {
      this->antwort_(request, 503, false, "beschäftigt");
      return;
    }
    // warten, bis das Hauptprogramm fertig ist (Schreiben läuft in 64-KB-Häppchen)
    uint32_t t0 = millis();
    while (!job.done && millis() - t0 < 180000)
      vTaskDelay(pdMS_TO_TICKS(30));
    if (!job.done) {
      this->antwort_(request, 504, false, "Zeitüberschreitung beim Schreiben");
      return;
    }
    job.data.clear();
    job.data.shrink_to_fit();
    if (kind == 1 && job.ok) {
      request->send(200, "application/json", job.msg.c_str());
      return;
    }
    this->antwort_(request, job.ok ? 200 : 500, job.ok, job.msg);
  }

 protected:
  // Datei in 32-KB-Stücken vom Hauptprogramm lesen lassen und gleich weitersenden
  static const char *mime_(const std::string &name) {
    std::string e = name.substr(name.find_last_of('.') + 1);
    for (auto &c : e) c = tolower(c);
    if (e == "txt" || e == "md" || e == "lua" || e == "json" || e == "log" || e == "csv" || e == "ini" || e == "yaml" ||
        e == "yml" || e == "xml" || e == "opf" || e == "ncx" || e == "css" || e == "js")
      return "text/plain; charset=utf-8";
    if (e == "html" || e == "htm" || e == "xhtml") return "text/plain; charset=utf-8";   // nicht ausführen, nur zeigen
    if (e == "jpg" || e == "jpeg") return "image/jpeg";
    if (e == "png") return "image/png";
    if (e == "gif") return "image/gif";
    if (e == "bmp") return "image/bmp";
    if (e == "pdf") return "application/pdf";
    return "application/octet-stream";
  }
  void download_(AsyncWebServerRequest *request, const std::string &path, bool ansehen = false) {
    static SdJob dj;
    httpd_req_t *r = *request;
    std::string name = path.substr(path.find_last_of('/') + 1);
    std::string cd = ansehen ? "inline; filename=\"" : "attachment; filename=\"";
    for (char c : name) cd += (c == '"' || (unsigned char) c < 0x20) ? '_' : c;
    cd += "\"";
    bool gestartet = false;
    size_t off = 0;
    for (;;) {
      dj = SdJob{};
      dj.kind = 7;
      dj.path = path;
      dj.off = off;
      uint32_t t0 = millis();
      while (!sd_job_submit(&dj)) {
        if (millis() - t0 > 10000) break;
        vTaskDelay(pdMS_TO_TICKS(20));
      }
      while (!dj.done && millis() - t0 < 20000)
        vTaskDelay(pdMS_TO_TICKS(10));
      if (!dj.done || !dj.ok) {
        if (!gestartet)
          this->antwort_(request, 404, false, dj.done ? dj.msg : "Zeitüberschreitung");
        else
          httpd_resp_send_chunk(r, nullptr, 0);
        return;
      }
      if (!gestartet) {
        httpd_resp_set_type(r, ansehen ? mime_(name) : "application/octet-stream");
        httpd_resp_set_hdr(r, "Content-Disposition", cd.c_str());
        gestartet = true;
      }
      if (!dj.data.empty() && httpd_resp_send_chunk(r, dj.data.data(), dj.data.size()) != ESP_OK)
        return;  // Browser hat abgebrochen; die Karte gibt sich nach 8 s selbst frei
      off += dj.data.size();
      if (off >= dj.total || dj.data.empty())
        break;
    }
    httpd_resp_send_chunk(r, nullptr, 0);
    ESP_LOGI(TAG, "Download %s (%u Bytes)", path.c_str(), (unsigned) off);
  }

  void antwort_(AsyncWebServerRequest *request, int code, bool ok, const std::string &msg) {
    std::string o = std::string("{\"ok\":") + (ok ? "true" : "false") + ",\"msg\":\"";
    for (char c : msg) {
      if (c == '"' || c == '\\') o += '\\';
      if ((unsigned char) c >= 0x20) o += c;
    }
    o += "\"}";
    request->send(code, "application/json", o.c_str());
  }
  PsString upload_;
  bool zu_gross_{false};
  size_t grenze_{0};
};
#endif

void web_register() {
#ifdef INK_WEB
  if (web_server_base::global_web_server_base == nullptr)
    return;
  web_server_base::global_web_server_base->add_handler(new DateiHandler());
  ESP_LOGI(TAG, "Dateien per WLAN unter /dateien");
#endif
}

}  // namespace inkapp
}  // namespace esphome
