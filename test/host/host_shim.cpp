#include <Arduino.h>
#include <ESP8266WiFi.h>
void EspClass::deepSleep(uint64_t, RFMode) { printf("[deepSleep]\n"); exit(0); }
String EspClass::getCoreVersion() { return String("3.1.2-host"); }
uint8_t EspClass::getHeapFragmentation() { return 0; }
void WiFiServer::setNoDelay(bool) {}
uint32_t EspClass::getFlashChipId() { return 0x1640ef; }
