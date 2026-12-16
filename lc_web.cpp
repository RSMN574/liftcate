// lc_web.cpp : browser apps served by httpd: a terminal (/term) and a file manager (/files)
#include "lc_config.h"
#if LC_WITH_HTTPD
#include <ESP8266WebServer.h>
#include <LittleFS.h>
#include "lc_shell.h"
#include "lc_fs.h"
#include "lc_kernel.h"

extern String webUser;
bool webAuth(bool rootOnly);

static const char CTYPES[] PROGMEM =
  ".html text/html .htm text/html .css text/css .js application/javascript .json application/json "
  ".png image/png .jpg image/jpeg .jpeg image/jpeg .gif image/gif .svg image/svg+xml .ico image/x-icon "
  ".webp image/webp .bmp image/bmp .pdf application/pdf .mp3 audio/mpeg .wav audio/wav .xml text/xml "
  ".csv text/csv .bin application/octet-stream .gz application/gzip ";
String webContentType(const String& p) {
  String x = p, t = FPSTR(CTYPES);
  x.toLowerCase();
  int dot = x.lastIndexOf('.');
  if (dot >= 0) {
    int k = t.indexOf(x.substring(dot) + " ");
    if (k >= 0 && (k == 0 || t[k - 1] == ' ')) {
      int a = t.indexOf(' ', k) + 1;
      return t.substring(a, t.indexOf(' ', a));
    }
  }
  return F("text/plain; charset=utf-8");
}

static const char TERM_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>liftcate terminal</title>
<style>
body{margin:0;background:#0d1117;color:#c9d1d9;font:14px/1.35 ui-monospace,Menlo,Consolas,monospace;display:flex;flex-direction:column;height:100vh}
#bar{display:flex;gap:6px;align-items:center;padding:6px 10px;background:#161b22;border-bottom:1px solid #30363d}
#bar b{color:#7ee787;margin-right:auto}#bar a{color:#58a6ff}
button{background:#21262d;color:#c9d1d9;border:1px solid #30363d;border-radius:6px;padding:3px 9px;font:inherit;cursor:pointer}
#t{flex:1;overflow-y:auto;padding:8px 10px;white-space:pre-wrap;word-break:break-all;outline:none}
#cur{background:#c9d1d9;color:#0d1117}
#line{display:flex;border-top:1px solid #30363d}#line input{flex:1;background:#0d1117;color:#c9d1d9;border:0;padding:8px 10px;font:inherit;outline:none}
</style></head><body>
<div id=bar><b>liftcate</b><button onclick="k('\x03')">Ctrl-C</button><button onclick="k('\x1a')">Ctrl-Z</button>
<button onclick="k('\t')">Tab</button><button onclick="k('\x1b[A')">&uarr;</button><a href=/files target=_blank>Files</a></div>
<div id=t tabindex=0></div>
<div id=line><input id=in placeholder="type a command and press Enter (or click the terminal and type directly)" autocomplete=off autocapitalize=off></div>
<script>
var T=document.getElementById('t'),I=document.getElementById('in'),sid=0,tok=0,q='',busy=0,dead=0,L=[[]],col='',cr=0,pend='';
var C={30:'#6e7681',31:'#ff7b72',32:'#7ee787',33:'#e3b341',34:'#79c0ff',35:'#d2a8ff',36:'#a5d6ff',37:'#c9d1d9',90:'#8b949e',91:'#ffa198',92:'#56d364',93:'#f8e3a1',94:'#a5d6ff',95:'#e2c5ff',96:'#b3f0ff',97:'#fff'};
function H(c){return c=='&'?'&amp;':c=='<'?'&lt;':c=='>'?'&gt;':c}
function render(){var h='';L.forEach(function(l,n){var cc=null;l.forEach(function(x){if(x[1]!==cc){if(cc!==null)h+='</span>';cc=x[1];h+='<span style="'+cc+'">'}h+=H(x[0])});if(cc!==null)h+='</span>';if(n<L.length-1)h+='\n'});
 T.innerHTML=h+'<span id=cur> </span>';T.scrollTop=T.scrollHeight}
function sgr(a){a.split(';').forEach(function(v){v=+v||0;if(v==0)col='';else if(v==1)col+='font-weight:bold;';else if(C[v])col=col.replace(/color:[^;]*;/,'')+'color:'+C[v]+';'})}
function feed(s){s=pend+s;pend='';var i=0;
 while(i<s.length){var c=s[i];
  if(c=='\x1b'){var m=/^\x1b\[([0-9;?]*)([A-Za-z])/.exec(s.slice(i,i+16));
   if(!m){if(s.length-i<16){pend=s.slice(i);break}i++;continue}
   if(m[2]=='m')sgr(m[1]);else if(m[2]=='J'||(m[2]=='H'&&s.substr(i+m[0].length,3)=='\x1b[J'))L=[[]];
   i+=m[0].length;continue}
  i++;
  if(c=='\r'){cr=1;continue}if(cr&&c!='\n'){L[L.length-1]=[]}cr=0;
  if(c=='\n')L.push([]);else if(c=='\b')L[L.length-1].pop();else if(c=='\x07'||c=='\x7f'){}else L[L.length-1].push([c,col])}
 if(L.length>800)L=L.slice(-600);render()}
function k(s){q+=s;if(!busy)poll()}
function poll(){if(dead)return;busy=1;var b=q;q='';
 fetch('/api/term?s='+sid+'&t='+tok,{method:'POST',body:b,headers:{'Content-Type':'text/plain'}}).then(function(r){
  if(r.status!=200){dead=1;feed('\n[session closed - reload the page for a new one]\n');throw 0}return r.text()})
 .then(function(o){if(o)feed(o);busy=0;setTimeout(function(){if(!busy)poll()},q?0:(o?60:300))}).catch(function(){busy=0})}
T.addEventListener('keydown',function(e){var m={Enter:'\r',Backspace:'\x7f',Tab:'\t',Escape:'\x1b',ArrowUp:'\x1b[A',ArrowDown:'\x1b[B',ArrowRight:'\x1b[C',ArrowLeft:'\x1b[D'};
 var s=m[e.key];if(!s&&e.ctrlKey&&e.key.length==1){var c=e.key.toUpperCase().charCodeAt(0);if(c>=64&&c<96)s=String.fromCharCode(c-64)}
 if(!s&&!e.ctrlKey&&!e.metaKey&&e.key.length==1)s=e.key;if(s){e.preventDefault();k(s)}});
T.addEventListener('paste',function(e){k(e.clipboardData.getData('text').replace(/\r?\n/g,'\r'));e.preventDefault()});
I.addEventListener('keydown',function(e){if(e.key=='Enter'){k(I.value+'\r');I.value='';e.preventDefault()}
 else if(e.key=='Tab'){k(I.value+'\t');I.value='';e.preventDefault()}});
fetch('/api/term/new',{method:'POST'}).then(function(r){return r.text()}).then(function(s){
 var p=s.split(' ');if(p.length<2){feed(s);dead=1;return}sid=p[0];tok=p[1];poll();I.focus()});
</script></body></html>)HTML";

static const char FILES_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>liftcate files</title>
<style>
body{font:15px/1.5 system-ui,sans-serif;max-width:60em;margin:0 auto;padding:12px;color:#1f2328}
h2{margin:.2em 0}#path a{color:#0969da;text-decoration:none}
table{border-collapse:collapse;width:100%}td{padding:4px 8px;border-bottom:1px solid #eaeef2}td.s{text-align:right;color:#656d76;white-space:nowrap}
td a{color:#0969da;text-decoration:none}button,input{font:inherit}
#tools{display:flex;gap:8px;flex-wrap:wrap;margin:10px 0}#pv{margin-top:14px}#pv img{max-width:100%;border:1px solid #d0d7de}
#pv iframe{width:100%;height:420px;border:1px solid #d0d7de}#pv pre{background:#f6f8fa;padding:10px;overflow:auto;max-height:420px}
.d{font-weight:600}
</style></head><body>
<h2>liftcate files</h2><div id=path></div>
<div id=tools><input type=file id=f multiple><button onclick=up()>Upload here</button><button onclick=mk()>New folder</button>
<a href=/term target=_blank>Terminal</a> <span id=msg></span></div>
<table id=ls></table><div id=pv></div>
<script>
var cur=location.hash.slice(1)||'/root';
function E(s){return s.replace(/[&<>"]/g,function(c){return{'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]})}
function J(p){return p=='/'?'':p}
function sz(n){return n<1024?n+' B':n<1048576?(n/1024).toFixed(1)+' K':(n/1048576).toFixed(1)+' M'}
function go(p){cur=p;location.hash=p;load()}
function load(){var parts=cur.split('/').filter(Boolean),h='<a href="#/" onclick="go(\'/\')">/</a>',acc='';
 parts.forEach(function(x){acc+='/'+x;h+=' <a href="#'+E(acc)+'" onclick="go(\''+E(acc)+'\')">'+E(x)+'</a> /'});
 document.getElementById('path').innerHTML=h;document.getElementById('pv').innerHTML='';
 fetch('/api/ls?p='+encodeURIComponent(cur)).then(function(r){return r.json()}).then(function(l){
  l.sort(function(a,b){return b.d-a.d||a.n.localeCompare(b.n)});
  var t=cur!='/'?'<tr><td><a href="#" onclick="go(\''+E(cur.replace(/\/[^\/]*$/,'')||'/')+'\');return false">..</a></td><td></td><td></td></tr>':'';
  l.forEach(function(e){var p=J(cur)+'/'+e.n,q=encodeURIComponent(p);
   t+='<tr><td>'+(e.d?'<a class=d href="#" onclick="go(\''+E(p)+'\');return false">'+E(e.n)+'/</a>':'<a href="#" onclick="pv(\''+E(p)+'\');return false">'+E(e.n)+'</a>')+
   '</td><td class=s>'+(e.d?'':sz(e.s))+'</td><td class=s>'+(e.d?'':'<a href="/api/dl?a=1&p='+q+'">download</a> ')+
   '<a href="#" onclick="rm(\''+E(p)+'\');return false">delete</a></td></tr>'});
  document.getElementById('ls').innerHTML=t||'<tr><td>(empty)</td></tr>'})}
function pv(p){var u='/api/dl?p='+encodeURIComponent(p),x=p.toLowerCase(),d=document.getElementById('pv');
 if(/\.(png|jpe?g|gif|svg|webp|bmp|ico)$/.test(x))d.innerHTML='<h3>'+E(p)+'</h3><img src="'+u+'">';
 else if(/\.(html?|pdf)$/.test(x))d.innerHTML='<h3>'+E(p)+'</h3><iframe sandbox src="'+u+'"></iframe>';
 else fetch(u).then(function(r){return r.text()}).then(function(s){d.innerHTML='<h3>'+E(p)+'</h3><pre>'+E(s.slice(0,20000))+'</pre>'})}
function msg(s){document.getElementById('msg').textContent=s}
function up(){var fs=document.getElementById('f').files,i=0;if(!fs.length)return;
 (function nx(){if(i>=fs.length){msg('done');load();return}var fd=new FormData();fd.append('f',fs[i],fs[i].name);msg('uploading '+fs[i].name+'...');i++;
  fetch('/api/up?d='+encodeURIComponent(cur),{method:'POST',body:fd}).then(function(r){return r.text()}).then(function(t){if(t!='ok')msg(t);nx()})})()}
function rm(p){if(confirm('Delete '+p+'?'))fetch('/api/rm?p='+encodeURIComponent(p),{method:'POST'}).then(function(r){return r.text()}).then(function(t){msg(t);load()})}
function mk(){var n=prompt('Folder name');if(n)fetch('/api/mkdir?p='+encodeURIComponent(J(cur)+'/'+n),{method:'POST'}).then(load)}
load();
</script></body></html>)HTML";

static ESP8266WebServer* W = nullptr;

static bool safePath(const String& p) { return p.startsWith("/") && p.indexOf("..") < 0 && p.length() < 128; }

static String jsonEsc(const String& s) {
  String o;
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static File upFile;
static String upErr;

void webSetupApps(ESP8266WebServer& w) {
  W = &w;
  w.on(F("/term"), HTTP_GET, []() { if (webAuth(false)) W->send_P(200, "text/html", TERM_PAGE); });
  w.on(F("/files"), HTTP_GET, []() { if (webAuth(true)) W->send_P(200, "text/html", FILES_PAGE); });

  // ---- terminal
  w.on(F("/api/term/new"), HTTP_POST, []() {
    if (!webAuth(false)) return;
    int idx = shellAttachWeb(webUser);
    if (idx < 0) { W->send(200, "text/plain", F("too many sessions (close a telnet or browser terminal)\n")); return; }
    W->send(200, "text/plain", String(idx) + " " + String(sessions[idx].pipe->token));
  });
  w.on(F("/api/term"), HTTP_POST, []() {
    if (!webAuth(false)) return;
    WebPipe* p = shellWebPipe(W->arg("s").toInt(), strtoul(W->arg("t").c_str(), nullptr, 10));
    if (!p) { W->send(410, "text/plain", F("gone")); return; }
    String in = W->arg("plain");
    if (in.length() && p->in.length() < 2048) p->in += in;
    String out = p->out;
    p->out = String();
    W->sendHeader(F("Cache-Control"), F("no-store"));
    W->send(200, "text/plain; charset=utf-8", out);
  });

  // ---- files (root only)
  w.on(F("/api/ls"), HTTP_GET, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    if (!safePath(p) || !fsIsDir(p)) { W->send(404, "application/json", "[]"); return; }
    String o = "[";
    Dir d = LittleFS.openDir(p);
    bool first = true;
    while (d.next()) {
      if (!first) o += ',';
      first = false;
      o += F("{\"n\":\"");
      o += jsonEsc(d.fileName());
      o += F("\",\"d\":");
      o += d.isDirectory() ? '1' : '0';
      o += F(",\"s\":");
      o += String((uint32_t)d.fileSize());
      o += '}';
      if (o.length() > 12000) break;
    }
    o += ']';
    W->send(200, "application/json", o);
  });
  w.on(F("/api/dl"), HTTP_GET, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    if (!safePath(p) || !LittleFS.exists(p) || fsIsDir(p)) { W->send(404, "text/plain", F("not found\n")); return; }
    File f = LittleFS.open(p, "r");
    if (W->hasArg("a")) W->sendHeader(F("Content-Disposition"), String(F("attachment; filename=\"")) + fsBasename(p) + "\"");
    W->streamFile(f, webContentType(p));
    f.close();
  });
  w.on(F("/api/rm"), HTTP_POST, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    if (!safePath(p) || p == "/" || !LittleFS.exists(p)) { W->send(404, "text/plain", F("not found")); return; }
    bool ok = fsIsDir(p) ? fsRemoveRecursive(p) : fsRemove(p);
    klog(String(F("httpd: ")) + webUser + F(" deleted ") + p);
    W->send(200, "text/plain", ok ? String(F("deleted ")) + p : String(F("delete failed")));
  });
  w.on(F("/api/mkdir"), HTTP_POST, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    W->send(200, "text/plain", safePath(p) && fsMkdirs(p) ? F("ok") : F("failed"));
  });
  w.on(F("/api/up"), HTTP_POST,
    []() {
      if (!webAuth(true)) return;
      W->send(200, "text/plain", upErr.length() ? upErr : String(F("ok")));
    },
    []() {
      HTTPUpload& u = W->upload();
      if (u.status == UPLOAD_FILE_START) {
        upErr = String();
        String dir = W->arg("d");
        String name = fsBasename(u.filename);
        if (!webAuth(true)) { upErr = F("login required"); return; }
        if (!safePath(dir) || !name.length() || name.indexOf('/') >= 0) { upErr = F("bad path"); return; }
        String path = (dir == "/" ? String() : dir) + "/" + name;
        fsMkdirs(dir);
        upFile = LittleFS.open(path, "w");
        if (!upFile) upErr = String(F("cannot write ")) + path;
        else klog(String(F("httpd: upload ")) + path);
      } else if (u.status == UPLOAD_FILE_WRITE) {
        if (upFile && upFile.write(u.buf, u.currentSize) != u.currentSize) { upErr = F("disk full?"); upFile.close(); }
      } else if (u.status == UPLOAD_FILE_END || u.status == UPLOAD_FILE_ABORTED) {
        if (upFile) upFile.close();
      }
      yield();
    });
}
#endif
