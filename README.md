<p align="center">
  <img src="docs/img/banner.svg" alt="liftcate — a tiny Linux-like OS for the ESP8266" width="100%">
</p>

<p align="center">
  <a href="https://github.com/RSMN574/liftcate/actions/workflows/build.yml"><img src="https://github.com/RSMN574/liftcate/actions/workflows/build.yml/badge.svg" alt="build"></a>
  <a href="https://github.com/RSMN574/liftcate/releases/latest"><img src="https://img.shields.io/github/v/release/RSMN574/liftcate?color=39c5cf" alt="release"></a>
  <img src="https://img.shields.io/badge/platform-ESP8266-3fb950" alt="ESP8266">
  <img src="https://img.shields.io/badge/RAM-80%20KB-d2a8ff" alt="80 KB RAM">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

<p align="center">
  <b>English</b> · <a href="README.zh-TW.md">繁體中文</a>
</p>

**liftcate** turns a $2 ESP8266 board into a little Unix machine. Log in over USB serial or telnet and you get a POSIX-style shell with 100+ commands, real background jobs, `ps`/`top`/`kill`, cron, a `/proc` filesystem, a built-in mini **Python**, C++ apps, over-the-air updates and an `ai` command that talks to Claude.

<p align="center">
  <img src="docs/img/hero.svg" alt="Logging in and running liftfetch" width="720">
</p>

> **Why not real Linux?** The ESP8266 has about 80 KB of RAM and no MMU, so the Linux kernel can't run on it. liftcate is a small system written from scratch that feels like Linux.

## ✨ Features

| | |
|---|---|
| 🐚 **POSIX-ish shell (`lsh`)** | pipes, redirects, `&&` `\|\|`, `if/while/for`, `$(( ))`, `$( )`, globbing, scripts with `$1 $# $?`, Tab completion, history |
| ⚙️ **Multitasking** | cooperative scheduler, `cmd &`, `jobs/fg/bg`, Ctrl-C / Ctrl-Z, `ps`, `top` with CPU %, `kill`, `cron` |
| 🐍 **Mini Python (`lpy`)** | compiler + bytecode VM: functions, lists, dicts, f-strings, try/except, comprehensions, `time/math/random/os/sys/gpio` |
| 🧩 **C++ apps** | drop an `app_*.cpp` next to the sketch and it becomes a new command |
| 🤖 **`ai` command** | ask Claude from the shell, answers stream in live; pipe logs into it: `dmesg \| ai "anything wrong?"` |
| 📡 **Networking** | WiFi + AP fallback, telnetd, httpd serving `/var/www`, `wget`/`curl`, `ping`, NTP, mDNS (`liftcate.local`), HTTPS with certificate checks |
| 🔄 **OTA updates** | `ota <url>`, browser upload at `/update`, or Arduino IDE network port |
| 👥 **Multi-user** | `/etc/passwd` with hashed passwords, `useradd`, `su`, `passwd` |
| 📁 **Filesystem** | LittleFS root with `/etc /bin /root /home /tmp /var` plus `/proc` (`cpuinfo`, `meminfo`, `loadavg`, `<pid>/status`) |
| 🪶 **Small** | 657 KB full build; a 537 KB lite build fits 1 MB boards such as the ESP-01 |

## 📸 Screenshots

All screenshots are real sessions captured from liftcate running in the ESP8266 core's host emulator, so chip ID, memory and IP values differ from real hardware.

**Background jobs and `top`.** An infinite Python loop runs in the background while the shell stays responsive.

<img src="docs/img/multitask.svg" alt="Background job, top, shell loop and kill" width="720">

**Python on the chip.** Recursion, list comprehensions, dicts, f-strings and UTF-8 strings.

<img src="docs/img/python.svg" alt="Running a Python program" width="720">

**System tools and C++ apps.**

<img src="docs/img/system.svg" alt="ls, df, /proc/meminfo, apps" width="720">

<details>
<summary><b>All built-in commands (<code>help</code>)</b></summary>

<img src="docs/img/help.svg" alt="help output" width="720">
</details>

## 🏗️ Architecture

<img src="docs/img/architecture.svg" alt="liftcate architecture" width="760">

## 🚀 Quick start

### 1. Pick a firmware

Download from the [latest release](https://github.com/RSMN574/liftcate/releases/latest) or the [`firmware/`](firmware) folder.

| Board | File | What's in it |
|---|---|---|
| NodeMCU, Wemos D1 mini and other **4 MB** boards | `liftcate-0.2.0-nodemcu-4M.bin` | everything |
| ESP-01 / ESP-01S and other **1 MB** boards | `liftcate-0.2.0-lite-1M.bin` | no HTTPS / `ai` / mDNS, 64 KB filesystem, no OTA |

### 2. Flash it

```bash
pip install esptool
python -m esptool --port COM3 write_flash 0x0 liftcate-0.2.0-nodemcu-4M.bin
```

Replace `COM3` with your serial port (`/dev/ttyUSB0` on Linux, `/dev/cu.usbserial-*` on macOS). If no port shows up, install the CH340 or CP2102 driver.

### 3. Log in

1. Open a serial terminal at **115200** baud.
2. Log in as **root** with password **liftcate**, then **change it right away**: `passwd <new password>`.
3. Join WiFi: `wifi connect "MyWiFi" <password>`. The setting is saved. If it can't connect within 30 seconds, the board starts its own access point `liftcate-XXXXXX` (password `liftcate`, board IP `192.168.4.1`).
4. From your computer: `telnet <board-ip>` or `telnet liftcate.local`.

### Build from source

**Arduino IDE:** add `https://arduino.esp8266.com/stable/package_esp8266com_index.json` to the board manager URLs, install **esp8266 3.1.2**, open `liftcate.ino` (the folder must be named `liftcate`), choose **NodeMCU 1.0**, Flash Size **4MB (FS:2MB OTA:~1019KB)**, lwIP Variant **v2 Lower Memory (no features)**, then upload.

**arduino-cli:**

```bash
arduino-cli core install esp8266:esp8266@3.1.2 \
  --additional-urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
arduino-cli compile -b esp8266:esp8266:nodemcuv2:eesz=4M2M,ip=lm2n --output-dir build .
```

**PlatformIO:** `pio run -e nodemcuv2 -t upload` (or `-e lite1m`).

## 🧭 Tour

```sh
# multitasking
python /root/blink.py &        # run in the background
jobs; top                      # Ctrl-C leaves top
kill $!                        # or: killall python

# shell scripting
n=0; for f in /etc/*; do n=$((n + 1)); done; echo "$n files in /etc"
echo -n "name? "; read name; echo "hi $name, today is $(date +%A)"

# Python one-liner
python -c "import math; print([round(math.sin(x / 2), 2) for x in range(5)])"

# ask Claude (needs an API key, see below)
ai explain the ESP8266 in one sentence
dmesg | ai are these boot messages OK?

# update the firmware over WiFi
ota http://192.168.1.10:8000/liftcate.bin
```

### Python (`lpy`)

Run `python file.py`, `python -c '...'`, or put a `#!/bin/python` script in `/bin` and call it by name. Programs are compiled to bytecode and run as normal jobs, so they can go to the background.

- **Types:** int, float (32-bit), str (UTF-8 aware), list, tuple, dict, bool, None
- **Syntax:** `def` with defaults and keyword args, `global`, `if/elif/else`, `while`, `for`, `try/except/raise`, `with`, `assert`, `del`, list comprehensions, slicing, f-strings, `%` and `.format()`
- **Modules:** `time`, `math`, `random`, `os` (`system`, `popen`, `listdir`, `getenv`…), `sys`, `gpio` (`mode`, `write`, `read`, `adc`, `pwm`, `led`)
- **Not supported:** classes, lambdas, generators, `*args`, sets

### C++ apps

The board can't compile C++, so apps are built into the firmware. Add `app_<name>.cpp` next to `liftcate.ino`:

```cpp
#include "lc_app.h"
LC_APP(hello, "print a greeting") {
  out.println("Hello, " + (argc > 1 ? argv[1] : s.user));
  return 0;                      // exit status, $?
}
```

Rebuild and `hello` is a new command that works with pipes, redirects and `&`. Use `lcSleep(ms)` instead of `delay()` so other jobs keep running and Ctrl-C works. `apps` lists the apps in the firmware.

### `ai` command (Claude)

1. Get an API key at <https://console.anthropic.com>.
2. As root: `echo key=sk-ant-... > /etc/ai.conf`
3. `ai <question>`, or pipe text into it. `ai config` shows the settings.

Defaults are model `claude-opus-5-5`, effort `low` and 2048 max tokens. Change them in `/etc/ai.conf` (`model=`, `effort=`, `max_tokens=`, `system=`) or per call with `-m -e -t -s`. TLS needs about 22 KB of free heap; `service httpd stop` frees some. Any user on the board can read `/etc/ai.conf`, so don't store a key on a shared board.

### Feature flags

Turn features off in `lc_config.h` to save flash:

| Flag | Feature | Flash |
|---|---|---|
| `LC_WITH_TLS` | HTTPS and `ai` | ~110 KB |
| `LC_WITH_HTTPD` | web server and `/update` page | ~25 KB |
| `LC_WITH_MDNS` | `name.local` | ~25 KB |
| `LC_WITH_OTA` | Arduino OTA | ~15 KB |

## 🔐 Security notes

- Change the default root password right after the first boot.
- Telnet and HTTP are not encrypted. Only use them on a network you trust.
- The OTA and access point password is `AP_PASSWORD` in `lc_net.cpp`. Change it and build your own firmware before real use.

## 🗂️ Source layout

| File | What it does |
|---|---|
| `lc_main.cpp` | boot sequence and main loop |
| `lc_kernel.*` | process table, scheduler, services, dmesg |
| `lc_shell.*` | terminals, login, line editor, parsing and expansion |
| `lc_job.*` | script interpreter (if/for/while, background jobs) |
| `lc_lpy.*` | mini Python compiler and VM |
| `lc_cmds*.cpp` | built-in commands |
| `lc_procfs.cpp` | `/proc` and `/dev` |
| `lc_net.*` | WiFi, telnetd, ntpd, mDNS, OTA, httpd, TLS |
| `lc_ai.cpp` | `ai` command |
| `lc_app.h`, `app_*.cpp` | C++ app API and examples |
| `lc_config.h` | feature flags |

## 🗺️ Roadmap

- [ ] Test reports from more boards (ESP-01, Wemos D1 mini, Sonoff…)
- [ ] MQTT client command
- [ ] `lpy` classes and lambdas
- [ ] SSH-like encrypted login

Ideas and pull requests are welcome. Please open an [issue](https://github.com/RSMN574/liftcate/issues) first for bigger changes.

## Versions

- **0.2.0 "sapling"**: multitasking, POSIX shell, Python, C++ apps, `ai`, OTA, lite build
- **0.1.0 "sprout"**: first release

## License

[MIT](LICENSE)

If liftcate made you smile, please give it a ⭐. It helps other people find it.
