// lc_link.h : talking to other devices: UART ports (STM32, ESP8266, GPS...), ESP-NOW, WebSocket
// client and server, USB keyboard / mouse. Used by the shell commands and Python.
#pragma once
#include <Arduino.h>
#include "lc_config.h"
#include "lc_wifi.h"
#include <memory>
#include <vector>

struct StepCmd;
struct ShellCtx;
StepCmd* linkStepNew(int argc, String* argv);   // uart / espnow / ws / usb parts that wait, as job steps
StepCmd* nettoolStepNew(int argc, String* argv);  // lc_nettools.cpp

String linkJoin(int from, int argc, String* argv);   // the rest of a command line as one text
String linkUnescape(const String& s);                // \n \r \t \0 \\ \xHH
String linkConf(const String& conf, const char* key);  // the value of a key=value line

// ---------------- UART 1 and 2 (UART 0 is the serial console)
bool uartOpen(int u, int tx, int rx, uint32_t baud, const String& fmt, String& err, int de = -1);   // de: RS-485 driver enable
bool uartReady(int u);                     // open, or reopened from /etc/uart.conf
void uartClose(int u);
size_t uartWrite(int u, const String& data);
int uartAny(int u);
String uartRead(int u, int maxBytes);

// ---------------- ESP-NOW
bool espnowOn(int channel, String& err);   // channel 0: keep the current one
void espnowOff();
bool espnowPeer(const String& mac, const String& pass, String& err);
bool espnowSend(const String& mac, const String& data, String& err);   // mac "all": broadcast
bool espnowRecv(String& mac, String& data, int& rssi);

// ---------------- WebSocket (RFC 6455)
class WsConn {
 public:
  // ws:// or wss://. Returns once the request is sent; poll() finishes the handshake, and what
  // send() is given before that goes out right after it. A refusal is poll() = -1 with the reason in err
  bool connect(const String& url, bool insecure, Print& log);
  bool accept(const WiFiClient& c) { cl.reset(new WiFiClient(c)); client = false; return true; }
  bool send(const String& data, uint8_t op = 1);
  int poll(String& msg);                   // 1: a message, 0: nothing yet, -1: closed
  int ready() { return waiting ? handshake() : 1; }   // 1: connected, 0: handshake not finished, -1: refused
  void close();
  std::unique_ptr<WiFiClient> cl;
  String rx, part, err;
  bool client = true;
 private:
  bool write(const String& data, uint8_t op);
  int handshake();                         // 1 done, 0 waiting, -1 refused
  bool waiting = false;
  String key;
  std::vector<String> pending;
  uint32_t since = 0;
};
int wsClients();
int wsBroadcast(const String& data);       // to everybody connected to wsd; how many got it
bool wsNext(int& id, String& msg);         // oldest message that wsd received

// ---------------- USB keyboard and mouse (the S3's native USB port)
bool usbReady(String& err);                // starts the USB device; false when no computer is attached
bool usbKey(const String& combo, String& err);        // CTRL+ALT+DEL, GUI+r, F5, ENTER
void usbTypeChar(char c);
bool usbMouse(int dx, int dy, int wheel);
bool usbClick(const String& button);       // left right middle
bool usbMedia(const String& key);          // play next prev mute volup voldown

// ---------------- lc_bus.cpp: Modbus, CoAP, CAN
#if LC_WITH_BUS
StepCmd* busStepNew(int argc, String* argv);
// target: host[:port] (TCP) or uart1 / uart2 (RTU). kind: hr ir co di
bool modbusRead(const String& target, int unit, const String& kind, int addr, int count, std::vector<uint16_t>& v, String& err);
bool modbusWrite(const String& target, int unit, const String& kind, int addr, const std::vector<uint16_t>& v, String& err);
uint16_t* modbusReg(const String& kind, int addr);   // a register of this board's own server, nullptr: no such one
bool coapCall(int method, const String& url, const String& body, String& answer, String& err);   // 1 GET 2 POST 3 PUT 4 DELETE
bool coapVarGet(const String& name, String& v);
bool coapVarSet(const String& name, const String& v);  // tells the observers
struct CanFrame { uint32_t id; bool ext, rtr; uint8_t len, data[8]; };
bool canOpen(int tx, int rx, int kbit, char mode, String& err);   // mode 0, 'l' listen only, 't' self test
void canClose();
bool canSend(const CanFrame& f, String& err);
bool canRecv(CanFrame& f);
#endif

// ---------------- lc_cluster.cpp
#if LC_WITH_CLUSTER
StepCmd* clusterStepNew(ShellCtx& s, int argc, String* argv);   // run, map, push; nullptr: another subcommand
#endif

// ---------------- lc_ble.cpp
#if LC_WITH_BLE
StepCmd* bleStepNew(int argc, String* argv);
bool bleServe(const String& name, String& err);
bool bleSend(const String& data, String& err);         // to the phone app, over the Nordic UART service
bool bleNext(String& chr, String& data);               // oldest value that somebody wrote
bool bleSet(const String& chr, const String& v, String& err);
bool bleGet(const String& chr, String& v);
#endif

// ---------------- lc_audio.cpp: I2S sound
#if LC_WITH_AUDIO
StepCmd* audioStepNew(ShellCtx& s, int argc, String* argv);
bool audioTone(float hz, int ms, String& err);         // these start playing and return
bool audioPlay(const String& path, String& err);
bool audioSay(const String& text, String& err);
bool audioBusy();
void audioStop();
int audioVolume(int v);                                // 0-100, -1: only ask
#endif
