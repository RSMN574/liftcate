// lc_web.cpp : browser apps served by httpd: a terminal (/term) and a file manager (/files)
#include "lc_config.h"
#if LC_WITH_HTTPD
#include <ESP8266WebServer.h>
#include <LittleFS.h>
#include "lc_perm.h"
#include "lc_shell.h"
#include "lc_fs.h"
#include "lc_kernel.h"

extern String webUser;
bool webAuth(bool rootOnly);

static const char CTYPES[] PROGMEM =
  ".html text/html .htm text/html .css text/css .js application/javascript .json application/json "
  ".png image/png .jpg image/jpeg .jpeg image/jpeg .gif image/gif .svg image/svg+xml .ico image/x-icon "
  ".webp image/webp .bmp image/bmp .pdf application/pdf .mp3 audio/mpeg .wav audio/wav .xml text/xml "
  ".csv text/csv .bin application/octet-stream .gz application/gzip .txt text/plain;charset=utf-8 "
  ".md text/markdown;charset=utf-8 .mjs application/javascript .map application/json .wasm application/wasm "
  ".mp4 video/mp4 .webm video/webm .ogg audio/ogg .oga audio/ogg .m4a audio/mp4 .aac audio/aac .flac audio/flac "
  ".woff font/woff .woff2 font/woff2 .ttf font/ttf .otf font/otf .zip application/zip .avif image/avif "
  ".py text/plain;charset=utf-8 .sh text/plain;charset=utf-8 .conf text/plain;charset=utf-8 ";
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

// A small Markdown renderer shared by /files and .md pages in /var/www:
// headings, **bold**, *italic*, `code`, fenced code, links, images, lists,
// > quotes, tables, --- rules. Input is escaped first, so no raw HTML gets through.
static const char MD_JS[] PROGMEM = R"JS(function md(src){
var E=function(s){return s.replace(/[&<>"]/g,function(c){return{'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]})};
var U=function(u){return /^\s*javascript:/i.test(u)?'#':u};
var il=function(s){return E(s).replace(/`([^`]+)`/g,'<code>$1</code>')
 .replace(/!\[([^\]]*)\]\(([^)\s]+)[^)]*\)/g,function(m,a,u){return '<img alt="'+a+'" src="'+U(u)+'">'})
 .replace(/\[([^\]]+)\]\(([^)\s]+)[^)]*\)/g,function(m,a,u){return '<a href="'+U(u)+'">'+a+'</a>'})
 .replace(/\*\*([^*]+)\*\*/g,'<b>$1</b>').replace(/__([^_]+)__/g,'<b>$1</b>')
 .replace(/(^|[^*])\*([^*\s][^*]*)\*/g,'$1<i>$2</i>').replace(/~~([^~]+)~~/g,'<s>$1</s>')};
var L=src.replace(/\r/g,'').split('\n'),o='',i=0,para=[];
var fl=function(){if(para.length){o+='<p>'+il(para.join(' '))+'</p>';para=[]}};
while(i<L.length){var l=L[i],m;
 if(/^```/.test(l)){fl();var c=[];i++;while(i<L.length&&!/^```/.test(L[i]))c.push(L[i++]);i++;o+='<pre><code>'+E(c.join('\n'))+'</code></pre>';continue}
 if(m=l.match(/^(#{1,6})\s+(.*)/)){fl();o+='<h'+m[1].length+'>'+il(m[2])+'</h'+m[1].length+'>';i++;continue}
 if(/^\s*([-*_])(\s*\1){2,}\s*$/.test(l)){fl();o+='<hr>';i++;continue}
 if(/^>\s?/.test(l)){fl();var q=[];while(i<L.length&&/^>\s?/.test(L[i]))q.push(L[i++].replace(/^>\s?/,''));o+='<blockquote>'+md(q.join('\n'))+'</blockquote>';continue}
 if(/^\s*([-*+]|\d+[.)])\s+/.test(l)){fl();var ol=/^\s*\d/.test(l);o+=ol?'<ol>':'<ul>';
  while(i<L.length&&/^\s*([-*+]|\d+[.)])\s+/.test(L[i])){var t=L[i++].replace(/^\s*([-*+]|\d+[.)])\s+/,'');
   t=t.replace(/^\[([ xX])\]\s*/,function(m,x){return x==' '?'\u2610 ':'\u2611 '});o+='<li>'+il(t)+'</li>'}
  o+=ol?'</ol>':'</ul>';continue}
 if(/\|/.test(l)&&i+1<L.length&&/^\s*\|?\s*:?-+:?\s*(\|\s*:?-+:?\s*)*\|?\s*$/.test(L[i+1])){fl();
  var row=function(r){return r.trim().replace(/^\||\|$/g,'').split('|')};o+='<table><tr>'+row(l).map(function(c){return '<th>'+il(c.trim())+'</th>'}).join('')+'</tr>';i+=2;
  while(i<L.length&&/\|/.test(L[i]))o+='<tr>'+row(L[i++]).map(function(c){return '<td>'+il(c.trim())+'</td>'}).join('')+'</tr>';o+='</table>';continue}
 if(!l.trim()){fl();i++;continue}
 para.push(l);i++}
fl();return o}
)JS";

static const char MD_CSS[] PROGMEM = "body{font-family:-apple-system,Segoe UI,sans-serif;max-width:46em;margin:2em auto;padding:0 1em;line-height:1.6;color:#1f2328}"
  "pre{background:#f6f8fa;padding:12px;overflow:auto;border-radius:6px}code{background:#f6f8fa;padding:1px 4px;border-radius:4px}"
  "pre code{padding:0}img{max-width:100%}blockquote{border-left:4px solid #d0d7de;margin:0;padding:0 1em;color:#59636e}"
  "table{border-collapse:collapse}th,td{border:1px solid #d0d7de;padding:4px 10px}a{color:#0969da}";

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
<button onclick="k('\t')">Tab</button><button onclick="k('\x1b[A')">&uarr;</button><a href=/files target=_blank>Files</a><a href=/edit target=_blank>Editor</a></div>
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
.d{font-weight:600}.md table{border-collapse:collapse;width:auto}.md td,.md th{border:1px solid #d0d7de;padding:3px 8px}
.md pre,.md code{background:#f6f8fa}.md img{max-width:100%}
</style><script src=/_lc/md.js></script></head><body>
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
   '</td><td class=s>'+(e.d?'':sz(e.s))+'</td><td class=s>'+(!e.d&&p.indexOf('/var/www/')==0?'<a target=_blank href="'+E(encodeURI(p.slice(8)))+'">open</a> ':'')+(e.d?'':'<a href="/api/dl?a=1&p='+q+'">download</a> ')+(!e.d&&!/\.(png|jpe?g|gif|webp|bmp|ico|avif|mp3|wav|ogg|oga|m4a|aac|flac|mp4|webm|pdf|zip|gz|bin|wasm|woff2?|ttf|otf|tar)$/i.test(e.n)?'<a target=_blank href="/edit#'+E(p)+'">edit</a> ':'')+
   '<a href="#" onclick="rm(\''+E(p)+'\');return false">delete</a></td></tr>'});
  document.getElementById('ls').innerHTML=t||'<tr><td>(empty)</td></tr>'})}
function pv(p){var u='/api/dl?p='+encodeURIComponent(p),x=p.toLowerCase(),d=document.getElementById('pv');
 var h='<h3>'+E(p)+'</h3>';
 if(/\.(png|jpe?g|gif|svg|webp|bmp|ico|avif)$/.test(x))d.innerHTML=h+'<img src="'+u+'">';
 else if(/\.(mp3|wav|ogg|oga|m4a|aac|flac)$/.test(x))d.innerHTML=h+'<audio controls autoplay src="'+u+'"></audio>';
 else if(/\.(mp4|webm)$/.test(x))d.innerHTML=h+'<video controls style="max-width:100%" src="'+u+'"></video>';
 else if(/\.(html?|pdf)$/.test(x))d.innerHTML=h+'<iframe sandbox src="'+u+'"></iframe>';
 else if(/\.(md|markdown)$/.test(x))fetch(u).then(function(r){return r.text()}).then(function(s){d.innerHTML=h+'<div class=md>'+md(s)+'</div>'});
 else if(/\.(zip|gz|bin|wasm|woff2?|ttf|otf)$/.test(x))d.innerHTML=h+'<p>binary file, use download</p>';
 else fetch(u).then(function(r){return r.text()}).then(function(s){d.innerHTML='<h3>'+E(p)+'</h3><pre>'+E(s.slice(0,20000))+'</pre>'})}
function msg(s){document.getElementById('msg').textContent=s}
function up(){var fs=document.getElementById('f').files,i=0;if(!fs.length)return;
 (function nx(){if(i>=fs.length){msg('done');load();return}var fd=new FormData();fd.append('f',fs[i],fs[i].name);msg('uploading '+fs[i].name+'...');i++;
  fetch('/api/up?d='+encodeURIComponent(cur),{method:'POST',body:fd}).then(function(r){return r.text()}).then(function(t){if(t!='ok')msg(t);nx()})})()}
function rm(p){if(confirm('Delete '+p+'?'))fetch('/api/rm?p='+encodeURIComponent(p),{method:'POST'}).then(function(r){return r.text()}).then(function(t){msg(t);load()})}
function mk(){var n=prompt('Folder name');if(n)fetch('/api/mkdir?p='+encodeURIComponent(J(cur)+'/'+n),{method:'POST'}).then(load)}
load();
</script></body></html>)HTML";

static const char EDIT_PAGE[] PROGMEM = R"HTML(<!doctype html><html><head><meta charset=utf-8>
<meta name=viewport content="width=device-width,initial-scale=1"><title>liftcate editor</title>
<style>
body{margin:0;background:#0d1117;color:#c9d1d9;font:14px system-ui,sans-serif;display:flex;flex-direction:column;height:100vh}
#bar{display:flex;gap:6px;align-items:center;padding:6px 8px;background:#161b22;border-bottom:1px solid #30363d;flex-wrap:wrap}
#bar b{color:#7ee787}#bar a{color:#58a6ff;font-size:13px}#st{color:#8b949e;font-size:13px;margin-left:auto}
#p{flex:1;min-width:12em;max-width:30em;background:#0d1117;color:#c9d1d9;border:1px solid #30363d;border-radius:6px;padding:4px 8px;font:13px ui-monospace,Menlo,Consolas,monospace}
button{background:#21262d;color:#c9d1d9;border:1px solid #30363d;border-radius:6px;padding:4px 10px;font:inherit;cursor:pointer}
button.g{background:#238636;border-color:#2ea043;color:#fff}button:disabled{opacity:.45;cursor:default}
#main{flex:1;display:flex;min-height:0;position:relative;overflow:hidden}
#gut,#hl,#ed{font:14px/1.45 ui-monospace,Menlo,Consolas,monospace;tab-size:4;margin:0;padding:8px 0}
#gut{width:3.2em;text-align:right;color:#484f58;padding-right:8px;background:#0d1117;border-right:1px solid #21262d;user-select:none;overflow:hidden;white-space:pre}
#area{flex:1;position:relative;min-width:0}
#hl,#ed{position:absolute;inset:0;white-space:pre;overflow:auto;padding-left:10px;box-sizing:border-box;border:0}
#hl{pointer-events:none;color:#c9d1d9}
#ed{background:transparent;color:transparent;caret-color:#f0f6fc;resize:none;outline:none}
#ed::selection{background:#264f78;color:transparent}
.k{color:#ff7b72}.s{color:#a5d6ff}.c{color:#8b949e;font-style:italic}.n{color:#79c0ff}.f{color:#d2a8ff}.b{color:#ffa657}.t{color:#7ee787}.h{color:#79c0ff;font-weight:bold}
#out{height:32%;display:flex;flex-direction:column;border-top:1px solid #30363d;background:#010409}
#oh{display:flex;gap:6px;align-items:center;padding:3px 8px;background:#161b22;font-size:12px;color:#8b949e}#oh span{margin-right:auto}
#o{flex:1;overflow:auto;margin:0;padding:6px 10px;font:13px/1.35 ui-monospace,Menlo,Consolas,monospace;white-space:pre-wrap;word-break:break-all}
#oi{background:#010409;color:#c9d1d9;border:0;border-top:1px solid #21262d;padding:6px 10px;font:13px ui-monospace,Menlo,Consolas,monospace;outline:none}
</style></head><body>
<div id=bar><b>liftcate</b><input id=p list=dl spellcheck=false placeholder="/root/hello.py"><datalist id=dl></datalist>
<button onclick=openF()>Open</button><button onclick=save()>Save</button><button class=g id=rb onclick=run()>&#9654; Run</button><button onclick=stop()>Stop</button>
<a href=/term target=_blank>Terminal</a><a href=/files target=_blank>Files</a><span id=st></span></div>
<div id=main><div id=gut>1</div><div id=area><pre id=hl></pre><textarea id=ed spellcheck=false autocapitalize=off autocomplete=off wrap=off></textarea></div></div>
<div id=out><div id=oh><span>Output (Ctrl-S save, Ctrl-Enter run)</span><button onclick="o.textContent='';ob=''">Clear</button></div>
<pre id=o></pre><input id=oi placeholder="input for the running program, Enter sends" autocomplete=off></div>
<script>
var $=function(i){return document.getElementById(i)},ed=$('ed'),hl=$('hl'),gut=$('gut'),P=$('p'),o=$('o'),st=$('st'),cur='',dirty=0,sid=0,tok=0,q='',busy=0,ob='',lastDir='';
function E(s){return s.replace(/[&<>]/g,function(c){return{'&':'&amp;','<':'&lt;','>':'&gt;'}[c]})}
function W(s){var o={};s.split(' ').forEach(function(w){o[w]=1});return o}
var PYB=W('print len range int str float list dict set tuple bool open input abs min max sum sorted reversed enumerate zip map filter isinstance type super round hex chr ord repr iter next any all getattr setattr hasattr divmod pow id hash format Exception ValueError KeyError TypeError IndexError OSError StopIteration');
var LG={
py:{re:/(#.*)|("""[\s\S]*?(?:"""|$)|'''[\s\S]*?(?:'''|$)|[rbfRBF]?"(?:\\.|[^"\\\n])*"?|[rbfRBF]?'(?:\\.|[^'\\\n])*'?)|(\b(?:0x[\da-fA-F]+|\d+\.?\d*(?:e[+-]?\d+)?)\b)|([A-Za-z_]\w*)|(@\w+)/g,c:'csnwf',
 k:W('False None True and as assert async await break class continue def del elif else except finally for from global if import in is lambda nonlocal not or pass raise return try while with yield self'),b:PYB},
sh:{re:/(#.*)|("(?:\\.|[^"\\])*"?|'[^']*'?)|(\b\d+\b)|([A-Za-z_][\w.-]*)|(\$\{?\w+\}?|\$[?#@*0-9])/g,c:'csnwb',
 k:W('if then else elif fi for while until do done case esac in function return exit break continue local export'),b:W('echo cd ls cat cp mv rm mkdir test read printf python sleep grep wc head tail sort kill')},
js:{re:/(\/\/.*|\/\*[\s\S]*?(?:\*\/|$))|("(?:\\.|[^"\\\n])*"?|'(?:\\.|[^'\\\n])*'?|`(?:\\.|[^`\\])*`?)|(\b(?:0x[\da-fA-F]+|\d+\.?\d*)\b)|([A-Za-z_$][\w$-]*)|(#[\w-]+|@[\w-]+)/g,c:'csnwb',
 k:W('var let const function return if else for while do break continue new this typeof instanceof try catch finally throw class extends import export from of in null undefined true false async await switch case default delete void yield'),b:W('console document window Math JSON Object Array String Number Promise fetch setTimeout')},
bas:{re:/((?:\bREM\b|').*)|("[^"\n]*"?)|(\b\d+\.?\d*\b)|([A-Za-z_]\w*\$?)/gi,c:'csnw',ci:1,
 k:W('PRINT INPUT LET IF THEN ELSE END GOTO GOSUB RETURN FOR TO STEP NEXT DIM WHILE WEND AND OR NOT MOD DATA READ RESTORE STOP CLS RUN LIST SLEEP'),b:W('ABS INT RND SQR SIN COS TAN LEN LEFT$ RIGHT$ MID$ STR$ VAL CHR$ ASC TIMER')},
html:{re:/(<!--[\s\S]*?(?:-->|$))|("[^"]*"?|'[^']*'?)|(&#?\w+;)|(<\/?[\w-]+|\/?>)|([\w:-]+(?==))/g,c:'csnkb'},
md:{re:/(^#{1,6} .*$)|(```[\s\S]*?(?:```|$)|`[^`\n]*`?)|(\*\*[^*\n]+\*\*|__[^_\n]+__)|(\[[^\]\n]*\]\([^)\n]*\))|(^\s*(?:[-*+]|\d+\.) )/gm,c:'hsbfk'},
cfg:{re:/(#.*|;.*)|("[^"\n]*"?)|(\b\d+\.?\d*\b)|(^\s*\[[^\]\n]*\])|(^\s*[\w.-]+(?=\s*[=:]))/gm,c:'csnkb'}};
LG.css=LG.js;LG.json=LG.js;LG.c=LG.js;LG.h=LG.js;LG.cpp=LG.js;LG.ino=LG.js;LG.htm=LG.html;LG.svg=LG.html;LG.xml=LG.html;LG.markdown=LG.md;LG.conf=LG.cfg;LG.ini=LG.cfg;LG.txt=null;
function lang(){var m=/\.(\w+)$/.exec(cur.toLowerCase());if(!m)return cur.indexOf('/etc/')==0?LG.cfg:null;var l=LG[m[1]];return l===undefined?null:l}
function hili(s,L){if(!L)return E(s);var re=L.re,r='',i=0,m;re.lastIndex=0;
 while((m=re.exec(s))){if(!m[0].length){re.lastIndex++;continue}r+=E(s.slice(i,m.index));var c='';
  for(var g=1;g<m.length;g++)if(m[g]!==undefined){c=L.c[g-1];break}
  if(c=='w'){var w=L.ci?m[0].toUpperCase():m[0];c=L.k[w]?'k':L.b&&L.b[w]?'b':s[re.lastIndex]=='('?'f':''}
  r+=c?'<span class='+c+'>'+E(m[0])+'</span>':E(m[0]);i=re.lastIndex}
 return r+E(s.slice(i))}
var raf=0;function paint(){raf=0;var s=ed.value;hl.innerHTML=hili(s,lang())+'\n ';var n=s.split('\n').length,g='';for(var i=1;i<=n;i++)g+=i+'\n';gut.textContent=g;sync()}
function rp(){if(!raf)raf=requestAnimationFrame(paint)}
function sync(){hl.scrollTop=ed.scrollTop;hl.scrollLeft=ed.scrollLeft;gut.scrollTop=ed.scrollTop}
function setD(d){dirty=d;document.title=(d?'* ':'')+(cur.split('/').pop()||'editor')+' - liftcate'}
function runCmd(){var x=cur.toLowerCase();return /\.py$/.test(x)?'python ':/\.sh$/.test(x)?'sh ':/\.bas$/.test(x)?'basic ':''}
function upd(){$('rb').disabled=!runCmd()&&cur.indexOf('/var/www/')!=0}
function openF(){var p=P.value.trim();if(!p)return;if(p[0]!='/')p='/root/'+p;if(dirty&&!confirm('Discard unsaved changes?'))return;
 fetch('/api/dl?p='+encodeURIComponent(p),{cache:'no-store'}).then(function(r){
  if(r.status==404)return'\0';if(r.status!=200)throw r.status==403?'permission denied':'error '+r.status;return r.text()}).then(function(t){
  cur=p;P.value=p;location.hash=p;var nw=t=='\0';ed.value=nw?'':t;setD(0);paint();upd();st.textContent=nw?'new file':'opened ('+t.length+' bytes)';ed.focus()})
 .catch(function(e){st.textContent=''+e})}
function save(cb){var p=P.value.trim();if(!p)return;if(p[0]!='/')p='/root/'+p;cur=p;P.value=p;location.hash=p;upd();
 var b=ed.value;if(b.length>16000){st.textContent='file too big for the web editor (16 KB max)';return}
 st.textContent='saving...';fetch('/api/save?p='+encodeURIComponent(p),{method:'POST',body:b,headers:{'Content-Type':'text/plain'}})
 .then(function(r){return r.text()}).then(function(t){if(t=='ok'){setD(0);st.textContent='saved '+new Date().toLocaleTimeString();paint();if(cb)cb()}else st.textContent=t})
 .catch(function(){st.textContent='save failed'})}
var cr=0;function feed(s){s=s.replace(/\x1b\[[0-9;?]*[A-Za-z]/g,'');
 for(var i=0;i<s.length;i++){var c=s[i];if(c=='\r'){cr=1;continue}if(cr&&c!='\n')ob=ob.slice(0,ob.lastIndexOf('\n')+1);cr=0;
  if(c=='\b')ob=ob.slice(0,-1);else if(c!='\x07'&&c!='\x7f')ob+=c}
 if(ob.length>60000)ob=ob.slice(-40000);o.textContent=ob;o.scrollTop=o.scrollHeight}
function k(s){q+=s;if(sid&&!busy)poll()}
function poll(){busy=1;var b=q;q='';fetch('/api/term?s='+sid+'&t='+tok,{method:'POST',body:b,headers:{'Content-Type':'text/plain'}}).then(function(r){
  if(r.status!=200){sid=0;feed('\n[session closed]\n');throw 0}return r.text()})
 .then(function(t){if(t)feed(t);busy=0;setTimeout(function(){if(!busy&&sid)poll()},q?0:(t?60:250))}).catch(function(){busy=0})}
function sess(cb){if(sid){cb();return}fetch('/api/term/new',{method:'POST'}).then(function(r){return r.text()}).then(function(s){
 var p=s.split(' ');if(p.length<2){feed(s);return}sid=p[0];tok=p[1];poll();cb()})}
function run(){if(cur.indexOf('/var/www/')==0&&!runCmd()){save(function(){window.open(cur.slice(8),'_blank')});return}
 var c=runCmd();if(!c)return;save(function(){sess(function(){ob='';feed('');k(c+cur+'\r');$('oi').focus()})})}
function stop(){if(sid)k('\x03')}
function ins(t){ed.focus();if(!document.execCommand('insertText',false,t))ed.setRangeText(t,ed.selectionStart,ed.selectionEnd,'end');setD(1);rp()}
ed.addEventListener('input',function(){setD(1);rp()});ed.addEventListener('scroll',sync);
ed.addEventListener('keydown',function(e){
 if((e.ctrlKey||e.metaKey)&&e.key=='s'){e.preventDefault();save();return}
 if((e.ctrlKey||e.metaKey)&&e.key=='Enter'||e.key=='F5'){e.preventDefault();run();return}
 if(e.key=='Tab'){e.preventDefault();var a=ed.selectionStart,z=ed.selectionEnd,v=ed.value;
  if(a==z&&!e.shiftKey){ins('    ');return}
  var ls=v.lastIndexOf('\n',a-1)+1,blk=v.slice(ls,z),nb=e.shiftKey?blk.replace(/^ {1,4}/gm,''):blk.replace(/^/gm,'    ');
  ed.setSelectionRange(ls,z);ins(nb);ed.setSelectionRange(ls,ls+nb.length);return}
 if(e.key=='Enter'){var v=ed.value,a=ed.selectionStart,ls=v.lastIndexOf('\n',a-1)+1,line=v.slice(ls,a),ind=/^[ \t]*/.exec(line)[0];
  if(/[:{\[(]\s*$/.test(line))ind+='    ';e.preventDefault();ins('\n'+ind)}});
$('oi').addEventListener('keydown',function(e){if(e.key=='Enter'){sess(function(){k($('oi').value+'\r');$('oi').value=''})}});
P.addEventListener('keydown',function(e){if(e.key=='Enter')openF()});
P.addEventListener('input',function(){var v=P.value,d=v.slice(0,v.lastIndexOf('/')+1)||'/';if(d==lastDir)return;lastDir=d;
 fetch('/api/ls?p='+encodeURIComponent(d.length>1?d.slice(0,-1):d)).then(function(r){return r.json()}).then(function(l){
  $('dl').innerHTML=l.map(function(x){return'<option value="'+E(d+x.n+(x.d?'/':''))+'">'}).join('')}).catch(function(){})});
window.addEventListener('beforeunload',function(e){if(dirty){e.preventDefault();e.returnValue=''}});
P.value=decodeURIComponent(location.hash.slice(1))||'/root/hello.py';openF();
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

// ---- public site: /var/www, called from the web server's not-found handler
static void sendMdPage(const String& path) {
  String h = F("<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'><title>");
  h += fsBasename(path);
  h += F("</title><style>");
  h += FPSTR(MD_CSS);
  h += F("</style><script src=/_lc/md.js></script></head><body><div id=c>loading...</div><script>"
         "fetch(location.pathname+'?raw').then(function(r){return r.text()}).then(function(s){"
         "document.getElementById('c').innerHTML=md(s);var h=document.querySelector('h1');if(h)document.title=h.textContent})"
         "</script></body></html>");
  W->send(200, F("text/html; charset=utf-8"), h);
}

static void sendDirIndex(const String& url, const String& dir) {
  String h = F("<!doctype html><html><head><meta charset=utf-8><meta name=viewport content='width=device-width,initial-scale=1'><title>");
  h += url;
  h += F("</title><style>body{font-family:system-ui,sans-serif;max-width:46em;margin:2em auto;padding:0 1em}"
         "a{color:#0969da;text-decoration:none}td{padding:3px 12px 3px 0}.s{color:#656d76;text-align:right}</style></head><body><h2>Index of ");
  h += url;
  h += F("</h2><table><tr><td><a href=../>../</a></td></tr>");
  Dir d = LittleFS.openDir(dir);
  while (d.next() && h.length() < 14000) {
    String n = d.fileName();
    h += F("<tr><td><a href=\"");
    h += n;
    if (d.isDirectory()) h += '/';
    h += F("\">");
    h += n;
    if (d.isDirectory()) h += '/';
    h += F("</a></td><td class=s>");
    if (!d.isDirectory()) h += String((uint32_t)d.fileSize());
    h += F("</td></tr>");
  }
  h += F("</table></body></html>");
  W->send(200, F("text/html; charset=utf-8"), h);
}

bool webServeWww() {
  if (!W) return false;
  String url = ESP8266WebServer::urlDecode(W->uri());
  if (url.indexOf("..") >= 0 || url.length() > 120) return false;
  String full = "/var/www" + url;
  if (full.endsWith("/") && full.length() > 1) full.remove(full.length() - 1);
  if (!LittleFS.exists(full)) return false;
  if (fsIsDir(full)) {
    if (!url.endsWith("/")) {
      W->sendHeader(F("Location"), W->uri() + "/");
      W->send(301, "text/plain", "");
      return true;
    }
    if (LittleFS.exists(full + F("/index.html"))) full += F("/index.html");
    else if (url == "/") return false;  // the built-in home page
    else { sendDirIndex(url, full); return true; }
  }
  String low = full;
  low.toLowerCase();
  if ((low.endsWith(F(".md")) || low.endsWith(F(".markdown"))) && !W->hasArg(F("raw"))) {
    sendMdPage(full);
    return true;
  }
  File f = LittleFS.open(full, "r");
  W->sendHeader(F("Cache-Control"), F("max-age=60"));
  W->streamFile(f, webContentType(full));
  f.close();
  return true;
}

void webSetupApps(ESP8266WebServer& w) {
  W = &w;
  w.on(F("/term"), HTTP_GET, []() { if (webAuth(false)) W->send_P(200, "text/html", TERM_PAGE); });
  w.on(F("/_lc/md.js"), HTTP_GET, []() {
    W->sendHeader(F("Cache-Control"), F("max-age=86400"));
    W->send_P(200, PSTR("application/javascript"), MD_JS);
  });
  w.on(F("/files"), HTTP_GET, []() { if (webAuth(true)) W->send_P(200, "text/html", FILES_PAGE); });
  w.on(F("/edit"), HTTP_GET, []() { if (webAuth(false)) W->send_P(200, "text/html", EDIT_PAGE); });
  w.on(F("/api/save"), HTTP_POST, []() {
    if (!webAuth(false)) return;
    String p = W->arg("p");
    if (!safePath(p) || fsIsDir(p)) { W->send(400, "text/plain", F("bad path")); return; }
    if (!permCanWrite(webUser, p)) { W->send(403, "text/plain", F("permission denied")); return; }
    const String& body = W->arg("plain");
    int slash = p.lastIndexOf('/');
    if (slash > 0) fsMkdirs(p.substring(0, slash));
    bool isNew = !LittleFS.exists(p);
    File f = LittleFS.open(p, "w");
    if (!f) { W->send(500, "text/plain", F("cannot write (disk full?)")); return; }
    size_t n = f.write((const uint8_t*)body.c_str(), body.length());
    f.close();
    if (n != body.length()) { W->send(500, "text/plain", F("disk full")); return; }
    if (isNew) permCreated(webUser, p);
    W->send(200, "text/plain", F("ok"));
  });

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
    if (!webAuth(false)) return;
    String p = W->arg("p");
    if (!safePath(p) || !fsIsDir(p)) { W->send(404, "application/json", "[]"); return; }
    if (!permCanRead(webUser, p)) { W->send(403, "application/json", "[]"); return; }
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
    if (!webAuth(false)) return;
    String p = W->arg("p");
    if (!safePath(p) || !LittleFS.exists(p) || fsIsDir(p)) { W->send(404, "text/plain", F("not found\n")); return; }
    if (!permCanRead(webUser, p)) { W->send(403, "text/plain", F("permission denied\n")); return; }
    File f = LittleFS.open(p, "r");
    if (W->hasArg("a")) W->sendHeader(F("Content-Disposition"), String(F("attachment; filename=\"")) + fsBasename(p) + "\"");
    W->streamFile(f, webContentType(p));
    f.close();
  });
  w.on(F("/api/rm"), HTTP_POST, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    if (!safePath(p) || p == "/" || !LittleFS.exists(p)) { W->send(404, "text/plain", F("not found")); return; }
    if (!permCanDelete(webUser, p)) { W->send(403, "text/plain", F("permission denied")); return; }
    bool ok = fsIsDir(p) ? fsRemoveRecursive(p) : fsRemove(p);
    if (ok) permForget(p);
    klog(String(F("httpd: ")) + webUser + F(" deleted ") + p);
    W->send(200, "text/plain", ok ? String(F("deleted ")) + p : String(F("delete failed")));
  });
  w.on(F("/api/mkdir"), HTTP_POST, []() {
    if (!webAuth(true)) return;
    String p = W->arg("p");
    if (safePath(p) && !permCanWrite(webUser, p)) { W->send(403, "text/plain", F("permission denied")); return; }
    bool ok = safePath(p) && fsMkdirs(p);
    if (ok) permCreated(webUser, p);
    W->send(200, "text/plain", ok ? F("ok") : F("failed"));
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
        if (!permCanWrite(webUser, path)) { upErr = String(F("permission denied: ")) + path; return; }
        fsMkdirs(dir);
        bool isNew = !LittleFS.exists(path);
        upFile = LittleFS.open(path, "w");
        if (!upFile) upErr = String(F("cannot write ")) + path;
        else if (isNew) permCreated(webUser, path);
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
