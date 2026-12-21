// liftcate - a tiny Linux-like system for ESP8266
// lc_mqtt.h : small MQTT 3.1.1 client (QoS 0) for the `mqtt` command and Python's mqtt module
#pragma once
#include <Arduino.h>
#include "lc_wifi.h"
#include <vector>

struct MqttConf {
  String host;
  uint16_t port = 1883;
  String user, pass, clientId;
};

class MqttClient {
 public:
  bool connect(const MqttConf& c, String& err);
  bool publish(const String& topic, const String& payload, bool retain = false);
  bool subscribe(const String& topic);
  // 1: a message arrived (topic/payload set), 0: nothing yet, -1: connection lost
  int poll(String& topic, String& payload);
  bool connected() { return cl.connected(); }
  void close();

 private:
  WiFiClient cl;
  std::vector<uint8_t> rx;
  uint32_t lastTx = 0;
  size_t skip = 0;        // bytes of an oversized packet still to throw away
  uint16_t keepAlive = 60, nextId = 1;
  bool sendPacket(uint8_t type, const std::vector<uint8_t>& body);
  int readPacket(uint8_t& type, std::vector<uint8_t>& body);  // 1 got one, 0 none, -1 error
};

// reads /etc/mqtt.conf (host= port= user= pass= client=)
MqttConf mqttLoadConf();

// `mqtt sub ...` as a stepping job command (lc_job.h); nullptr for anything else
struct StepCmd;
StepCmd* mqttSubNew(int argc, String* argv);
