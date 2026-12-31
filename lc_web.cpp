// lc_web.cpp : browser apps served by httpd: a terminal (/term) and a file manager (/files)
#include "lc_config.h"
#if LC_WITH_HTTPD
#include "lc_httpd.h"
#include <LittleFS.h>
#include "lc_perm.h"
#include "lc_shell.h"
#include "lc_fs.h"
#include "lc_kernel.h"
#include "lc_auto.h"
#include "lc_webgz.h"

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

// /term, /files and /edit: web/*.html, gzipped into lc_webgz.h by tools/webgz.py

static ESP8266WebServer* W = nullptr;
// a page stored gzipped: the browser unpacks it
static void sendGz(const uint8_t* gz, size_t n) {
  W->sendHeader(F("Content-Encoding"), F("gzip"));
  W->send_P(200, PSTR("text/html"), (PGM_P)gz, n);
}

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
  LcDir d = fsOpenDir(dir);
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

#if LC_WITH_AUTO
// /hook/NAME runs the "on hook NAME" lines of rules.conf. The message is the body or ?d=; the caller
// needs the line's key (?key=) or a login as root
void webHook() {
  String name = ESP8266WebServer::urlDecode(W->uri()).substring(6);
  if (!autoHookKey(name, W->arg("key")) && !webAuth(true)) return;
  String msg = W->hasArg("d") ? W->arg("d") : W->arg("plain");
  bool ok = autoEvent("hook", name, W->client().remoteIP().toString(), msg);
  W->send(ok ? 200 : 404, F("text/plain"), ok ? F("ok\n") : F("no such hook\n"));
}
#endif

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
  w.on(F("/term"), HTTP_GET, []() { if (webAuth(false)) sendGz(TERM_GZ, sizeof(TERM_GZ)); });
  w.on(F("/_lc/md.js"), HTTP_GET, []() {
    W->sendHeader(F("Cache-Control"), F("max-age=86400"));
    W->send_P(200, PSTR("application/javascript"), MD_JS);
  });
  w.on(F("/files"), HTTP_GET, []() { if (webAuth(true)) sendGz(FILES_GZ, sizeof(FILES_GZ)); });
  w.on(F("/edit"), HTTP_GET, []() { if (webAuth(false)) sendGz(EDIT_GZ, sizeof(EDIT_GZ)); });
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
    LcDir d = fsOpenDir(p);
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
