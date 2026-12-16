// lc_ai.cpp : `ai` - ask Claude (Anthropic Messages API) from the liftcate shell.
//
//   ai why is the sky blue?
//   dmesg | ai "explain these boot messages"
//   ai -e high -t 4000 write a haiku about ESP8266
//
// Settings live in /etc/ai.conf (key=..., model=..., effort=..., max_tokens=...,
// system=..., insecure=0). The answer is streamed (server-sent events) so text
// appears while Claude is still writing, and the rest of the system keeps
// running meanwhile. Ctrl-C stops it.
#include "lc_cmds.h"
#include "lc_config.h"

#if LC_WITH_AI
#include <ESP8266WiFi.h>
#include "lc_net.h"

#define AI_HOST "api.anthropic.com"
#define AI_CONF "/etc/ai.conf"
#define AI_DEFAULT_MODEL "claude-opus-5-5"

static String confGet(const String& conf, const char* key) {
  String k = String(key) + '=';
  int st = 0;
  while (st < (int)conf.length()) {
    int nl = conf.indexOf('\n', st);
    if (nl < 0) nl = conf.length();
    String line = conf.substring(st, nl);
    line.trim();
    if (line.startsWith(k)) return line.substring(k.length());
    st = nl + 1;
  }
  return String();
}

static String jsonEsc(const String& s) {
  String o;
  o.reserve(s.length() + 16);
  for (unsigned i = 0; i < s.length(); i++) {
    char c = s[i];
    switch (c) {
      case '"': o += F("\\\""); break;
      case '\\': o += F("\\\\"); break;
      case '\n': o += F("\\n"); break;
      case '\r': o += F("\\r"); break;
      case '\t': o += F("\\t"); break;
      default:
        if ((uint8_t)c < 0x20) {
          char b[8];
          snprintf(b, sizeof(b), "\\u%04x", c);
          o += b;
        } else o += c;
    }
  }
  return o;
}

static void utf8Append(String& o, uint32_t cp) {
  if (cp < 0x80) o += (char)cp;
  else if (cp < 0x800) { o += (char)(0xC0 | (cp >> 6)); o += (char)(0x80 | (cp & 0x3F)); }
  else if (cp < 0x10000) {
    o += (char)(0xE0 | (cp >> 12)); o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
  } else {
    o += (char)(0xF0 | (cp >> 18)); o += (char)(0x80 | ((cp >> 12) & 0x3F));
    o += (char)(0x80 | ((cp >> 6) & 0x3F)); o += (char)(0x80 | (cp & 0x3F));
  }
}

// Find "key": "value" in a JSON text and return the unescaped value.
static bool jsonStr(const String& j, const char* key, String& out) {
  String pat = String('"') + key + F("\":");
  int k = j.indexOf(pat);
  if (k < 0) return false;
  k += pat.length();
  while (k < (int)j.length() && j[k] == ' ') k++;
  if (k >= (int)j.length() || j[k] != '"') return false;
  k++;
  out = String();
  while (k < (int)j.length()) {
    char c = j[k++];
    if (c == '"') return true;
    if (c != '\\' || k >= (int)j.length()) { out += c; continue; }
    char e = j[k++];
    switch (e) {
      case 'n': out += '\n'; break;
      case 't': out += '\t'; break;
      case 'r': break;
      case 'b': case 'f': break;
      case 'u': {
        if (k + 4 > (int)j.length()) return true;
        uint32_t cp = strtoul(j.substring(k, k + 4).c_str(), nullptr, 16);
        k += 4;
        if (cp >= 0xD800 && cp < 0xDC00 && k + 6 <= (int)j.length() && j[k] == '\\' && j[k + 1] == 'u') {
          uint32_t lo = strtoul(j.substring(k + 2, k + 6).c_str(), nullptr, 16);
          if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); k += 6; }
        }
        utf8Append(out, cp);
        break;
      }
      default: out += e;
    }
  }
  return true;
}

static long jsonInt(const String& j, const char* key) {
  String pat = String('"') + key + F("\":");
  int k = j.indexOf(pat);
  if (k < 0) return -1;
  return atol(j.c_str() + k + pat.length());
}

namespace {
// Reads an HTTP/1.1 body, removing chunked transfer encoding, while keeping
// the rest of the system running.
struct BodyReader {
  BearSSL::WiFiClientSecure* c;
  bool chunked = false;
  long left = 0;   // bytes left in the current chunk
  bool eof = false;
  int err = 0;     // -2 killed, -3 timeout
  uint32_t lastData = 0;

  int raw() {
    while (!c->available()) {
      if (!c->connected()) return -1;
      if (lcKilled()) { err = -2; return -1; }
      if (millis() - lastData > 120000UL) { err = -3; return -1; }
      lcIdle();
    }
    lastData = millis();
    return c->read();
  }
  String rawLine() {
    String l;
    for (;;) {
      int b = raw();
      if (b < 0) { eof = true; break; }
      if (b == '\n') break;
      if (b != '\r' && l.length() < 512) l += (char)b;
    }
    return l;
  }
  int get() {
    if (eof) return -1;
    if (!chunked) {
      int b = raw();
      if (b < 0) eof = true;
      return b;
    }
    if (left == 0) {
      String sz = rawLine();
      if (eof) return -1;
      if (sz.length() == 0) { sz = rawLine(); if (eof) return -1; }  // CRLF after the previous chunk
      left = strtol(sz.c_str(), nullptr, 16);
      if (left <= 0) { eof = true; return -1; }
    }
    int b = raw();
    if (b < 0) { eof = true; return -1; }
    left--;
    return b;
  }
  // one line of the body (SSE lines are short; very long lines are cut)
  bool line(String& l) {
    l = String();
    for (;;) {
      int b = get();
      if (b < 0) return l.length() > 0;
      if (b == '\n') return true;
      if (b != '\r' && l.length() < 4096) l += (char)b;
    }
  }
};
}  // namespace

static void aiUsage(Print& out) {
  out.print(F("usage: ai [-m model] [-e low|medium|high|xhigh|max] [-t max_tokens] [-s system] [-k] [-v] question...\n"
              "       command | ai [question]     (the piped text is sent along)\n"
              "       ai config                   show settings\n"
              "setup: put your Anthropic API key in " AI_CONF ":  echo key=sk-ant-... > " AI_CONF "\n"));
}

int cmd_ai(ARGS) {
  String conf = fsReadFile(AI_CONF);
  String key = envGet("ANTHROPIC_API_KEY");
  if (!key.length()) key = confGet(conf, "key");
  String model = confGet(conf, "model");
  String effort = confGet(conf, "effort");
  String system = confGet(conf, "system");
  String mt = confGet(conf, "max_tokens");
  bool insecure = confGet(conf, "insecure") == "1";
  bool verbose = false;
  if (!model.length()) model = AI_DEFAULT_MODEL;
  if (!effort.length()) effort = "low";
  long maxTokens = mt.length() ? mt.toInt() : 2048;
  if (!system.length())
    system = F("You are running inside liftcate, a tiny Linux-like OS on an ESP8266 microcontroller "
               "(80 KB RAM). Your reply is shown on a plain text terminal: answer concisely, without "
               "Markdown, in the language of the question.");

  String q;
  for (int i = 1; i < argc; i++) {
    const String& a = argv[i];
    if (a == "-m" && i + 1 < argc) model = argv[++i];
    else if (a == "-e" && i + 1 < argc) effort = argv[++i];
    else if (a == "-t" && i + 1 < argc) maxTokens = argv[++i].toInt();
    else if (a == "-s" && i + 1 < argc) system = argv[++i];
    else if (a == "-k") insecure = true;
    else if (a == "-v") verbose = true;
    else if (a == "-h" || a == "--help") { aiUsage(out); return 0; }
    else { if (q.length()) q += ' '; q += a; }
  }
  if (q == "config" && !in) {
    out.println(String(F("model:      ")) + model);
    out.println(String(F("effort:     ")) + effort);
    out.println(String(F("max_tokens: ")) + maxTokens);
    out.println(String(F("api key:    ")) + (key.length() > 12 ? key.substring(0, 10) + F("...") : String(F("(not set)"))));
    out.println(String(F("config:     " AI_CONF)));
    return 0;
  }
  if (!q.length() && !in) { aiUsage(out); return 2; }
  if (!key.length()) {
    out.println(F("ai: no API key. Get one at console.anthropic.com, then (as root):"));
    out.println(F("    echo key=sk-ant-... > " AI_CONF));
    return 1;
  }
  if (WiFi.status() != WL_CONNECTED) { out.println(F("ai: no network (use: wifi connect SSID PASSWORD)")); return 1; }
  if (maxTokens < 16) maxTokens = 16;

  String prompt = q;
  if (in && in->length()) prompt = (q.length() ? q + F("\n\n") : String()) + F("<input>\n") + *in + F("\n</input>");

  // Thinking is always on for this model family, so it is left out; effort sets the depth.
  // Server-side fallbacks let another model answer if a safety classifier declines.
  String body;
  body.reserve(prompt.length() + system.length() + 300);
  body = F("{\"model\":\"");
  body += jsonEsc(model);
  body += F("\",\"max_tokens\":");
  body += String(maxTokens);
  body += F(",\"stream\":true,\"fallbacks\":\"default\",\"output_config\":{\"effort\":\"");
  body += jsonEsc(effort);
  body += F("\"},\"system\":\"");
  body += jsonEsc(system);
  body += F("\",\"messages\":[{\"role\":\"user\",\"content\":\"");
  body += jsonEsc(prompt);
  body += F("\"}]}");
  prompt = String();

  BearSSL::WiFiClientSecure* c = netNewTls(AI_HOST, insecure, out);
  if (!c) return 1;
  c->setTimeout(15000);
  if (!c->connect(AI_HOST, 443)) {
    char e[96];
    int code = c->getLastSSLError(e, sizeof(e));
    out.printf_P(PSTR("ai: cannot connect to " AI_HOST " (%d %s)\n"), code, e);
    if (code) out.println(F("    check the clock (date) or try: ai -k ... (skips certificate check)"));
    delete c;
    return 1;
  }
  String hdr;
  hdr.reserve(400);
  hdr = F("POST /v1/messages HTTP/1.1\r\nHost: " AI_HOST "\r\nUser-Agent: liftcate/" LC_VERSION
          "\r\nContent-Type: application/json\r\nAccept: text/event-stream\r\n"
          "anthropic-version: 2026-10-21\r\nanthropic-beta: server-side-fallback-2026-07-01\r\nx-api-key: ");
  hdr += key;
  hdr += F("\r\nConnection: close\r\nContent-Length: ");
  hdr += String(body.length());
  hdr += F("\r\n\r\n");
  c->print(hdr);
  hdr = String();
  for (unsigned i = 0; i < body.length(); i += 512) c->write((const uint8_t*)body.c_str() + i, min(512u, body.length() - i));
  body = String();

  BodyReader r;
  r.c = c;
  r.lastData = millis();
  String status = r.rawLine();
  int code = status.length() > 12 ? status.substring(9, 12).toInt() : 0;
  for (;;) {
    String h = r.rawLine();
    if (r.eof || h.length() == 0) break;
    h.toLowerCase();
    if (h.startsWith(F("transfer-encoding:")) && h.indexOf(F("chunked")) > 0) r.chunked = true;
  }

  int rc = 0;
  if (code != 200) {
    String err, line, msg;
    while (r.line(line) && err.length() < 2048) err += line;
    if (!jsonStr(err, "message", msg)) msg = status.length() ? status : String(F("no response"));
    out.printf_P(PSTR("ai: error %d: "), code);
    out.println(msg);
    if (code == 401) out.println(F("    the API key in " AI_CONF " was not accepted"));
    rc = 1;
  } else {
    String line, text, stop, ev;
    long inTok = -1, outTok = -1;
    bool atLineStart = true;
    while (r.line(line)) {
      if (line.startsWith(F("event:"))) { ev = line.substring(6); ev.trim(); continue; }
      if (!line.startsWith(F("data:"))) continue;
      if (line.indexOf(F("\"text_delta\"")) > 0) {
        if (jsonStr(line, "text", text) && text.length()) {
          out.print(text);
          atLineStart = text.endsWith("\n");
        }
      } else if (ev == F("message_start")) {
        inTok = jsonInt(line, "input_tokens");
      } else if (ev == F("message_delta")) {
        String sr;
        if (jsonStr(line, "stop_reason", sr)) stop = sr;
        long o = jsonInt(line, "output_tokens");
        if (o >= 0) outTok = o;
      } else if (ev == F("error") || line.indexOf(F("\"type\":\"error\"")) > 0) {
        String msg;
        jsonStr(line, "message", msg);
        if (!atLineStart) out.println();
        out.println(String(F("ai: error: ")) + msg);
        atLineStart = true;
        rc = 1;
      }
    }
    if (!atLineStart) out.println();
    if (r.err == -2) { out.println(F("^C")); rc = 130; }
    else if (r.err == -3) { out.println(F("ai: timed out")); rc = 1; }
    else if (stop == "refusal") { out.println(F("ai: Claude declined this request.")); rc = 1; }
    else if (stop == "max_tokens") out.println(F("ai: (answer cut off: raise max_tokens with -t)"));
    if (verbose)
      out.printf_P(PSTR("[%s, %ld tokens in, %ld out, stop: %s, heap %u]\n"), model.c_str(), inTok, outTok,
                   stop.c_str(), ESP.getFreeHeap());
  }
  c->stop();
  delete c;
  return rc;
}

#else

int cmd_ai(ARGS) {
  out.println(F("ai: this firmware was built without TLS (lite build), so the AI command is not available"));
  return 1;
}

#endif
