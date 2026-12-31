// lc_audio.cpp : sound through an I2S amplifier (MAX98357A, PCM5102...): tones, WAV, MP3, Chinese speech.
// One sound at a time, made in a task of its own.
#include "lc_link.h"
#if LC_WITH_AUDIO
#include "lc_cmds.h"
#include "lc_hw.h"
#include "lc_bg.h"
#include <ESP_I2S.h>
#include <mp3dec.h>
#include <esp_tts.h>
#include <esp_tts_voice_template.h>

static const char AUDIO_CONF[] = "/etc/audio.conf";     // bclk= ws= dout= volume= voice=
static const char VOICE_FILE[] = "/var/tts-zh.dat";
static I2SClass audI2s;
static uint32_t audRate;             // 0: I2S is off
static int audVol = -1;
static BgPtr audNow;
static uint8_t* audVoice;            // speech data in PSRAM, kept once loaded
static esp_tts_handle_t audTts;

static String audConf(const char* k) { return linkConf(fsReadFile(AUDIO_CONF), k); }
static void audSave(const char* key, const String& v) {
  String c;
  for (const char* k : {"bclk", "ws", "dout", "volume", "voice"}) c += String(k) + '=' + (strcmp(k, key) ? audConf(k) : v) + '\n';
  fsWriteFile(AUDIO_CONF, c);
}
int audioVolume(int v) {
  if (audVol < 0) { String c = audConf("volume"); audVol = c.length() ? constrain(c.toInt(), 0L, 100L) : 50; }
  if (v >= 0) { audVol = min(v, 100); audSave("volume", String(audVol)); }
  return audVol;
}

// where the samples go: the amplifier, or a WAV file (-o)
struct Sink {
  BgState* st = nullptr;
  bool toFile = false;
  File f;
  int pins[3] = {-1, -1, -1};
  uint32_t rate = 0, bytes = 0;
  bool open(uint32_t r) {
    if (r == rate) return true;
    if (toFile) {
      if (rate) return true;            // a file has one rate: the first
      rate = r;
      uint8_t h[44] = {};
      return f.write(h, 44) == 44;
    }
    rate = r;
    if (audRate) audI2s.end();
    audRate = 0;
    audI2s.setPins(pins[0], pins[1], pins[2]);
    if (!audI2s.begin(I2S_MODE_STD, r, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_STEREO)) { st->print(F("audio: I2S did not start\n")); return false; }
    audRate = r;
    return true;
  }
  // n frames of ch channels; always two channels on the wire, so any amplifier plays them
  bool write(const int16_t* d, int n, int ch) {
    int16_t b[256];
    while (n > 0) {
      if (st->stop) return false;
      int k = min(n, 128), v = toFile ? 100 : audVol;
      for (int i = 0; i < k; i++) {
        b[i * 2] = d[i * ch] * v / 100;
        b[i * 2 + 1] = d[i * ch + ch - 1] * v / 100;
      }
      size_t w = toFile ? f.write((uint8_t*)b, k * 4) : audI2s.write((uint8_t*)b, k * 4);
      if (w != (size_t)k * 4) { st->print(toFile ? F("audio: the disk is full\n") : F("audio: the I2S port takes no data\n")); return false; }
      bytes += w;
      if (toFile && !(bytes & 0x3FFF)) delay(1);    // a file does not slow us down as the amplifier does
      d += k * ch;
      n -= k;
    }
    return true;
  }
  void close() {
    if (toFile) {
      uint8_t h[44];
      auto le = [&](int o, uint32_t v, int n) { while (n--) { h[o++] = v; v >>= 8; } };
      memcpy(h, "RIFF....WAVEfmt ", 16);
      le(4, bytes + 36, 4); le(16, 16, 4); le(20, 1, 2); le(22, 2, 2); le(24, rate, 4); le(28, rate * 4, 4); le(32, 4, 2); le(34, 16, 2);
      memcpy(h + 36, "data", 4);
      le(40, bytes, 4);
      f.seek(0);
      f.write(h, 44);
      f.close();
      return;
    }
    if (!audRate) return;
    int16_t z[256] = {};                // push the last samples out before the clock stops
    for (uint32_t i = 0; i < rate / 8; i += 128) if (audI2s.write((uint8_t*)z, sizeof z) != sizeof z) break;
    audI2s.end();
    audRate = 0;
  }
};

static int playTone(Sink& o, std::vector<std::pair<float, int>> notes) {
  const uint32_t R = 22050;
  if (!o.open(R)) return 1;
  for (auto& nt : notes) {
    int total = R * (int64_t)nt.second / 1000, fade = min(total / 2, (int)R / 200);
    float ph = 0, inc = 2 * PI * nt.first / R;
    int16_t b[128];
    for (int i = 0; i < total;) {
      int k = 0;
      for (; k < 128 && i < total; k++, i++) {
        float g = i < fade ? (float)i / fade : total - i < fade ? (float)(total - i) / fade : 1;   // no clicks
        b[k] = nt.first > 0 ? sinf(ph) * 26000 * g : 0;
        ph += inc;
        if (ph > 2 * PI) ph -= 2 * PI;
      }
      if (!o.write(b, k, 1)) return 1;
    }
  }
  return 0;
}
static int playWav(Sink& o, File& f, BgState& st) {
  uint8_t h[24];
  uint32_t rate = 0, left = 0;
  int ch = 0, bits = 0;
  auto le = [&](int i, int n) { uint32_t v = 0; while (n--) v = v << 8 | h[i + n]; return v; };
  f.seek(12);
  while (f.read(h, 8) == 8) {
    uint32_t n = le(4, 4), at = f.position();
    if (!memcmp(h, "fmt ", 4)) {
      if (n < 16 || f.read(h, 16) != 16) break;
      int tag = le(0, 2);
      ch = le(2, 2); rate = le(4, 4); bits = le(14, 2);
      if (tag != 1 && tag != 0xFFFE) bits = 0;
    } else if (!memcmp(h, "data", 4)) { left = n; break; }
    if (!f.seek(at + n + (n & 1))) break;
  }
  if (!left || (ch != 1 && ch != 2) || (bits != 8 && bits != 16 && bits != 24) || rate < 4000 || rate > 96000) {
    st.print(F("audio: only PCM WAV files with 8, 16 or 24 bits can be played\n"));
    return 1;
  }
  if (!o.open(rate)) return 1;
  const int fr = ch * bits / 8, B = 256;
  std::unique_ptr<uint8_t[]> b(new uint8_t[B * 6]);
  std::unique_ptr<int16_t[]> s(new int16_t[B * 2]);
  while (left >= (uint32_t)fr) {
    int n = f.read(b.get(), min<uint32_t>(left, B * fr)) / fr;
    if (n <= 0) break;
    for (int i = 0; i < n * ch; i++) {
      const uint8_t* p = b.get() + i * bits / 8;
      s[i] = bits == 8 ? (p[0] - 128) * 256 : bits == 16 ? p[0] | p[1] << 8 : p[1] | p[2] << 8;
    }
    if (!o.write(s.get(), n, ch)) return 1;
    left -= n * fr;
  }
  return 0;
}
static int playMp3(Sink& o, File& f, BgState& st) {
  const int IN = 4096;
  std::unique_ptr<uint8_t[]> in(new uint8_t[IN]);
  std::unique_ptr<int16_t[]> pcm(new int16_t[MAX_NCHAN * MAX_NGRAN * MAX_NSAMP]);
  uint8_t h[10];
  uint32_t start = 0;
  f.seek(0);
  if (f.read(h, 10) == 10 && !memcmp(h, "ID3", 3)) start = 10 + ((h[6] & 127) << 21 | (h[7] & 127) << 14 | (h[8] & 127) << 7 | (h[9] & 127));   // skip the tags
  f.seek(start);
  HMP3Decoder d = MP3InitDecoder();
  if (!d) { st.print(F("audio: no memory for the MP3 decoder\n")); return 1; }
  int have = 0, rc = 0, frames = 0, bad = 0;
  bool eof = false;
  while (!rc) {
    if (have < 2048 && !eof) {
      int n = f.read(in.get() + have, IN - have);
      if (n <= 0) eof = true; else have += n;
    }
    int off = MP3FindSyncWord(in.get(), have);
    if (off < 0) { have = 0; if (eof) break; continue; }
    unsigned char* p = in.get() + off;
    int left = have - off;
    int e = MP3Decode(d, &p, &left, pcm.get(), 0);
    if (e == ERR_MP3_NONE) {
      MP3FrameInfo i;
      MP3GetLastFrameInfo(d, &i);
      frames++;
      if (i.outputSamps && (!o.open(i.samprate) || !o.write(pcm.get(), i.outputSamps / i.nChans, i.nChans))) rc = 1;
    } else if (e == ERR_MP3_INDATA_UNDERFLOW && !eof && off) p = in.get() + off, left = have - off;   // the rest of the frame is still in the file
    else if (e != ERR_MP3_MAINDATA_UNDERFLOW) {
      if (eof && e == ERR_MP3_INDATA_UNDERFLOW) break;
      if (!frames && ++bad > 200) break;
      if (p == in.get() + off) { p++; left--; }
    }
    memmove(in.get(), p, left);
    have = left;
    if (st.stop) rc = 1;
  }
  MP3FreeDecoder(d);
  if (!frames) { st.print(F("audio: this is not an MP3 file\n")); return 1; }
  return rc;
}
static int playSay(Sink& o, const String& text, File& voice, BgState& st) {
  if (!audTts) {
    size_t n = voice.size();
    if (!audVoice) {
      audVoice = (uint8_t*)heap_caps_malloc(n, MALLOC_CAP_SPIRAM);
      if (!audVoice) { st.print(F("audio: not enough PSRAM for the voice\n")); return 1; }
      size_t at = 0;
      while (at < n && !st.stop) {
        int k = voice.read(audVoice + at, min<size_t>(n - at, 16384));
        if (k <= 0) break;
        at += k;
      }
      if (at < n) { free(audVoice); audVoice = nullptr; if (!st.stop) st.print(F("audio: cannot read the voice file\n")); return 1; }
    }
    esp_tts_voice_t* v = esp_tts_voice_set_init(&esp_tts_voice_template, audVoice);
    audTts = v ? esp_tts_create(v) : nullptr;
    if (!audTts) { free(audVoice); audVoice = nullptr; st.print(F("audio: the voice file is damaged\n")); return 1; }
  }
  if (!esp_tts_parse_chinese(audTts, text.c_str())) { st.print(F("audio: nothing to say (Chinese text and numbers only)\n")); return 1; }
  int rc = o.open(16000) ? 0 : 1, len;
  while (!rc) {
    short* p = esp_tts_stream_play(audTts, &len, 3);
    if (len <= 0) break;
    if (!o.write(p, len, 1)) rc = 1;
  }
  esp_tts_stream_reset(audTts);
  if (!rc && !o.bytes) { st.print(F("audio: nothing to say (Chinese text and numbers only)\n")); return 1; }
  return rc;
}

bool audioBusy() { return audNow && !audNow->done; }
void audioStop() {
  if (!audioBusy()) return;
  audNow->stop = true;
  for (int i = 0; i < 300 && !audNow->done; i++) delay(5);
}
// what: 't' tone, 'f' file, 's' speech. outPath: a WAV file instead of the amplifier
static bool audStart(char what, const String& arg, std::vector<std::pair<float, int>> notes, const String& outPath, String& err) {
  auto o = std::make_shared<Sink>();
  auto f = std::make_shared<File>();
  audioVolume(-1);
  if (outPath.length()) {
    o->toFile = true;
  } else {
    int i = 0;
    for (const char* k : {"bclk", "ws", "dout"}) { String p = audConf(k); o->pins[i++] = p.length() ? p.toInt() : -1; }
    if (o->pins[0] < 0 || o->pins[1] < 0 || o->pins[2] < 0) { err = F("tell me the amplifier's pins first: audio pins BCLK LRC DIN"); return false; }
  }
  if (what != 't') {
    String p = arg;
    if (what == 's' && !(p = audConf("voice")).length()) p = VOICE_FILE;
    if (what == 'f' || !audTts) {
      if (p.startsWith(F("/secret/"))) { err = F("files in /secret cannot be played"); return false; }
      *f = LittleFS.open(p, "r");
      if (!*f || f->isDirectory()) {
        err = what == 'f' ? String(F("cannot open ")) + p
                          : String(F("the Chinese voice is missing (2.9 MB, from Espressif). Get it once with:\n  audio voice get")) ;
        return false;
      }
      if (what == 's' && f->size() < 1000000) { err = p + F(" is not a complete voice file"); return false; }
    }
  }
  audioStop();
  if (audioBusy()) { err = F("still playing something else"); return false; }
  if (outPath.length()) {
    o->f = LittleFS.open(outPath, "w");
    if (!o->f) { err = String(F("cannot write ")) + outPath; return false; }
  }
  audNow = bgStart("audio", 8192, [=](BgState& st) {
    o->st = &st;
    int rc = 1;
    uint8_t h[4] = {};
    if (what == 't') rc = playTone(*o, notes);
    else if (what == 's') rc = playSay(*o, arg, *f, st);
    else if (f->read(h, 4) == 4 && !memcmp(h, "RIFF", 4)) rc = playWav(*o, *f, st);
    else rc = playMp3(*o, *f, st);
    if (*f) f->close();
    o->close();
    return rc;
  });
  if (!audNow) err = F("no memory");
  return (bool)audNow;
}
bool audioTone(float hz, int ms, String& err) { return audStart('t', String(), {{hz, constrain(ms, 1, 60000)}}, String(), err); }
bool audioPlay(const String& path, String& err) { return audStart('f', path, {}, String(), err); }
bool audioSay(const String& text, String& err) { return audStart('s', text, {}, String(), err); }

class AudioTask : public StepCmd {     // as BgTask, but -b leaves the sound playing
 public:
  BgPtr st = audNow;
  ~AudioTask() { st->stop = true; }
  int step(Print& out, uint32_t& waitMs) override {
    bool done = st->done;
    String t = st->take();
    if (t.length()) out.print(t);
    waitMs = 20;
    return done ? st->rc : -1;
  }
};
// tone 440 500  or  tone 440:200 0:100 880:200
static bool parseNotes(int from, int argc, String* argv, std::vector<std::pair<float, int>>& v) {
  if (from >= argc) return false;
  if (argv[from].indexOf(':') < 0) v.push_back({argv[from].toFloat(), from + 1 < argc ? argv[from + 1].toInt() : 300});
  else for (int i = from; i < argc; i++) { int c = argv[i].indexOf(':'); v.push_back({argv[i].toFloat(), c < 0 ? 200 : argv[i].substring(c + 1).toInt()}); }
  for (auto& n : v) if (n.first < 0 || n.first > 10000 || n.second < 1 || n.second > 60000) return false;
  return true;
}
// 1: started, 0: not a playing command, -1: err
static int audBegin(ShellCtx& s, int argc, String* argv, bool& bg, String& err) {
  std::vector<String> a;
  String o;
  bg = false;
  for (int i = 1; i < argc; i++) {
    if (argv[i] == F("-b")) bg = true;
    else if (argv[i] == F("-o") && i + 1 < argc) { i++; o = P(argv[i]); }
    else a.push_back(argv[i]);
  }
  if (a.empty()) return 0;
  String pathErr;
  struct Say : public Print { String& t; explicit Say(String& x) : t(x) {} size_t write(uint8_t c) override { t += (char)c; return 1; } } say(pathErr);
  if (o.length() && !chkWrite(s, say, "audio", o)) { err = pathErr; return -1; }
  bool fresh = o.length() && !LittleFS.exists(o);
  auto go = [&](char what, const String& arg, const std::vector<std::pair<float, int>>& notes) {
    if (!audStart(what, arg, notes, o, err)) return -1;
    if (fresh) permCreated(s.user, o);
    return 1;
  };
  std::vector<std::pair<float, int>> n;
  if (a[0] == F("beep")) n = {{880, 120}, {0, 60}, {1320, 160}};
  if (a[0] == F("tone") && !parseNotes(1, a.size(), a.data(), n)) return 0;
  if (n.size()) return go('t', String(), n);
  if (a.size() < 2) return 0;
  if (a[0] == F("play")) {
    String p = P(a[1]);
    if (!chkRead(s, say, "audio", p)) { err = pathErr; return -1; }
    return go('f', p, {});
  }
  if (a[0] == F("say")) return go('s', linkJoin(1, a.size(), a.data()), {});
  return 0;
}
StepCmd* audioStepNew(ShellCtx& s, int argc, String* argv) {
  if (argc < 2 || (argv[1] != F("tone") && argv[1] != F("beep") && argv[1] != F("play") && argv[1] != F("say"))) return nullptr;
  for (int i = 1; i < argc; i++) if (argv[i] == F("-b")) return nullptr;
  bool bg;
  String err;
  return audBegin(s, argc, argv, bg, err) > 0 ? new AudioTask : nullptr;   // errors: cmd_audio tries again and shows them
}
int cmd_audio(ARGS) {
  (void)in;
  String sub = argc > 1 ? argv[1] : String("status"), err;
  if (sub == F("pins") && argc == 5) {
    if (!needRoot(s, out, "audio")) return 1;
    int p[3];
    for (int i = 0; i < 3; i++) if ((p[i] = hwPin(argv[2 + i])) < 0) { out.println(String(F("audio: bad pin ")) + argv[2 + i]); return 1; }
    audSave("bclk", String(p[0]));
    audSave("ws", String(p[1]));
    audSave("dout", String(p[2]));
    return 0;
  }
  if (sub == F("volume")) { if (argc > 2) audioVolume(constrain(argv[2].toInt(), 0L, 100L)); out.println(audioVolume(-1)); return 0; }
  if (sub == F("stop")) { audioStop(); return 0; }
  if (sub == F("status")) {
    out.printf_P(PSTR("pins: BCLK=%s LRC=%s DIN=%s   volume %d   %s\n"), audConf("bclk").c_str(), audConf("ws").c_str(), audConf("dout").c_str(), audioVolume(-1), audioBusy() ? "playing" : "quiet");
    String v = audConf("voice");
    out.println(LittleFS.exists(v.length() ? v : String(VOICE_FILE)) ? F("Chinese voice: installed") : F("Chinese voice: not installed (audio voice get)"));
    return 0;
  }
  if (sub == F("voice") && argc > 2) {
    if (!needRoot(s, out, "audio")) return 1;
    if (argv[2] != F("get")) { audSave("voice", P(argv[2])); return 0; }
    // the file is Espressif's (esp-sr, for use on Espressif chips), so it is fetched from them
    return shellExecStatement(s, String(F("wget -O ")) + VOICE_FILE + F(" https://raw.githubusercontent.com/espressif/esp-sr/master/esp-tts/esp_tts_chinese/esp_tts_voice_data_xiaoxin_small.dat"), out);
  }
  bool bg;
  int r = audBegin(s, argc, argv, bg, err);
  if (r > 0) return bg ? 0 : stepCmdRun(new AudioTask, out);
  if (r < 0) { err.trim(); out.println(err.startsWith(F("audio:")) ? err : String(F("audio: ")) + err); return 1; }
  out.println(F("usage: audio pins BCLK LRC DIN | beep | tone HZ [ms] | tone HZ:ms HZ:ms... | play file.wav|file.mp3 | say 中文 | stop\n"
                "       audio volume [0-100] | voice get | voice FILE | status      -b: do not wait, -o out.wav: write a file instead"));
  return 1;
}
#endif
