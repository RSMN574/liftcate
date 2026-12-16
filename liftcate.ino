/*
 *  liftcate - a tiny Linux-like operating environment for the ESP8266
 *
 *  Boot flow (like a real Linux box):
 *    bootloader -> kernel log -> mount rootfs (LittleFS) -> init services
 *    -> /etc/rc.local -> getty/login on serial (115200) and telnet (port 23)
 *
 *  Default login:  root / liftcate   (change it with: passwd <new>)
 */
// The boot code lives in lc_main.cpp so this sketch also builds with PlatformIO.
