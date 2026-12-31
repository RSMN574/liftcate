// lc_link.h : talking to other devices: UART ports (STM32, ESP8266, GPS...), ESP-NOW, WebSocket
// client and server, USB keyboard / mouse. Used by the shell commands and Python.
#pragma once
#include <Arduino.h>
#include "lc_config.h"
#include "lc_wifi.h"
#include <memory>
#include <vector>

struct StepCmd;
StepCmd* linkStepNew(int argc, String* argv);   // uart / espnow / ws / usb parts that wait, as job steps
StepCmd* nettoolStepNew(int argc, String* argv);  // lc_nettools.cpp

// ---------------- UART 1 and 2 (UART 0 is the serial console)
bool uartOpen(int u, int tx, int rx, uint32_t baud, const String& fmt, String& err);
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
