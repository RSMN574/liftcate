<p align="center">
  <img src="docs/img/banner.svg" alt="liftcate — a tiny Linux-like OS for the ESP8266, ESP32 and Pico W" width="100%">
</p>

<p align="center">
  <a href="https://github.com/RSMN574/liftcate/actions/workflows/build.yml"><img src="https://github.com/RSMN574/liftcate/actions/workflows/build.yml/badge.svg" alt="build"></a>
  <a href="https://github.com/RSMN574/liftcate/releases/latest"><img src="https://img.shields.io/github/v/release/RSMN574/liftcate?color=39c5cf" alt="release"></a>
  <img src="https://img.shields.io/badge/platform-ESP8266%20%7C%20ESP32%20%7C%20Pico%20W-3fb950" alt="ESP8266 | ESP32 | Pico W">
  <img src="https://img.shields.io/badge/RAM-80%20KB-d2a8ff" alt="80 KB RAM">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

<p align="center">
  <b>English</b> · <a href="README.zh-TW.md">繁體中文</a>
</p>

**liftcate** turns a $2 ESP8266 board (or an ESP32, ESP32-S2/S3/C3, Raspberry Pi Pico W or Pico 2 W) into a little Unix machine. Log in over USB serial, telnet, **SSH** or a **browser terminal** and you get a POSIX-style shell with 100+ commands, real background jobs, `ps`/`top`/`kill`, cron, a `/proc` filesystem, a built-in mini **Python** with classes and generators, an **`apt`** package manager, **scp/sftp/FTP** file transfer, C++ apps, over-the-air updates and an `ai` command that talks to Claude.

<p align="center">
  <img src="docs/img/hero.svg" alt="Logging in and running liftfetch" width="720">
</p>

> 📖 **Full reference:** every shell feature, all commands with their options, GPIO, Python and BASIC syntax are in [docs/REFERENCE.md](docs/REFERENCE.md) ([中文](docs/REFERENCE.zh-TW.md)).

> **Why not real Linux?** The ESP8266 has about 80 KB of RAM and no MMU, so the Linux kernel can't run on it. liftcate is a small system written from scratch that feels like Linux.

## ✨ Features

| | |
|---|---|
| 🐚 **POSIX-ish shell (`lsh`)** | pipes, redirects, `&&` `\|\|`, `if/while/for`, functions, `alias`, `$(( ))`, `$( )`, globbing, scripts with `$1 $# $?`, Tab completion, history |
| 🧰 **Linux tools** | `grep` with regular expressions, `sed`, `sort`, `uniq`, `cut`, `tr`, `paste`, `tac`, `diff`, `cmp`, `xargs`, `tar`, `find`, `sha256sum`, `lscpu` and 150 more commands |
| 🔌 **GPIO and hardware** | `gpio readall` from the real registers, pin names like `D1`, PWM with frequency, edge counters and `gpio wait`, pulse timing, shift registers, `tone`, `servo`, I2C tools, SPI, DHT11/22, DS18B20, WS2812 NeoPixel, `adc`; the same from Python (with MicroPython-style `machine.Pin`) and BASIC |
| 🖼️ **Displays and motors** | `display` for SSD1306 / SH1106 OLEDs and ST7789 colour LCDs (also from Python, with MicroPython's `ssd1306` API, and Lua), NEC IR remotes (`ir recv` / `ir send`), two stepper motors that run in the background, rotary encoders; on the ESP32 boards `touchread` and motors / IR on the second core (`ble scan` in your own build) |
| 💾 **SD card and encrypted folder** | `mount /sd` for a microSD card (ESP32 boards, Pico 2 W); `/secret`, a folder whose files are encrypted on flash with a key from the chip and an optional passphrase |
| 📝 **`nano`** | a full-screen editor in the terminal, with search, cut and paste, and Chinese text |
| 🔬 **Low level** | `devmem` with register names, `regs`, `memdump`, `flashread`, RTC memory, deep sleep, `cpufreq` |
| ⚙️ **Multitasking** | cooperative scheduler, `cmd &`, `jobs/fg/bg`, Ctrl-C / Ctrl-Z, `ps`, live `top` with CPU % and memory per process, `meminfo`, `kill`, `cron` with `@reboot` / `@hourly` / `@daily` and a log of every run |
| 🔁 **Your own services** | `/etc/services/<name>.conf`: start at boot, restart when they exit, output to `/var/log/<name>.log`, `service <name> start\|stop\|status\|log` |
| 🤖 **Rules without code** | `/etc/rules.conf`: `let temp = dht 4` and `when temp > 30 do gpio write 5 1` |
| 🐍 **Mini Python (`lpy`)** | compiler + bytecode VM: classes and inheritance, closures, lambdas, generators, decorators, sets, `*args/**kwargs`, comprehensions, f-strings, `async`/`await` with `asyncio`, plus `json`, `re`, `struct`, `collections`, `shelve`, `math`, `random`, `os`, `time`, `gpio` and more |
| 🌙 **Lua** | `lua game.lua`: Lua 5.3 (tables, metatables, closures, varargs, string patterns, `pcall`) translated to the same bytecode, on the ESP32 boards and Pico 2 W |
| 📦 **`apt` packages** | `apt update`, `apt search`, `apt install cowsay` with dependencies, `apt upgrade`, `apt remove`, from a package repo on GitHub |
| 🔐 **SSH, scp, sftp** | `ssh root@liftcate.local`, `scp file root@board:/tmp/`, `sftp`, remote commands; curve25519 + AES-CTR + HMAC-SHA256 with an ECDSA host key |
| 📂 **FTP server** | passive-mode FTP on port 21 for FileZilla, Windows Explorer or `ftp` |
| 🪟 **VNC desktop** | connect any VNC viewer to port 5900: desktop icons, draggable windows, a terminal, a system monitor and a file browser, all drawn on the chip |
| 🖥️ **Browser terminal and file manager** | `http://<board>/term` is a full shell in the browser; `/files` uploads, downloads, previews and deletes files |
| ✏️ **Web code editor** | `http://<board>/edit`: syntax colours, line numbers, auto-indent, Ctrl-S to save, Ctrl-Enter to run with live output and input |
| 🔢 **BASIC** | line-numbered BASIC with `INPUT`, `GOSUB`, `FOR/WHILE`, `DATA`, GPIO, PWM, tones and servos, compiled to the Python bytecode; `basic` for interactive mode or `basic game.bas` |
| 🌱 **git lite** | `git clone owner/repo`, `git pull`, `git status`, `git log`: pull code from GitHub (a whole repo or one folder) |
| 🛡️ **Watchdog and backup** | crash log that survives the reset, reboot on low memory, `backup` / `restore` of all settings in one tar file |
| 🧩 **C++ apps** | drop an `app_*.cpp` next to the sketch and it becomes a new command |
| 🤖 **`ai` command** | ask Claude from the shell, answers stream in live; pipe logs into it: `dmesg \| ai "anything wrong?"` |
| 📡 **Networking** | WiFi + AP fallback, telnetd, sshd, ftpd, httpd serving `/var/www` (HTML, images, CSS, JS), `wget`/`curl`, `ping`, NTP, mDNS (`liftcate.local`), HTTPS with certificate checks |
| 🔄 **OTA updates** | `ota github` picks the right file for your flash size and installs the latest release; also `ota <url>`, browser upload at `/update`, or Arduino IDE network port |
| 🏠 **MQTT** | `mqtt pub` / `mqtt sub` from the shell and a Python `mqtt` module, for Home Assistant, Node-RED or any broker |
| 👥 **Multi-user** | `/etc/passwd` with hashed passwords, `useradd`, `su`, `passwd`, file permissions with `chmod` / `chown` / groups, checked in the shell, SSH, FTP, web and Python; private homes, disk quotas, job and memory limits per user (`/etc/limits.conf`, `ulimit`, `quota`) |
| 📁 **Filesystem** | LittleFS root with `/etc /bin /root /home /tmp /var` plus `/proc` (`cpuinfo`, `meminfo`, `loadavg`, `<pid>/status`) |
| 🪶 **Small** | builds for 1, 2, 4 and 16 MB flash; the full build is about 1 MB and the lite build (about 930 KB) fits 1 MB boards such as the ESP-01 |

## 📸 Screenshots

All screenshots are real sessions captured from liftcate running in the ESP8266 core's host emulator, so chip ID, memory and IP values differ from real hardware.

**Background jobs and `top`.** An infinite Python loop runs in the background while the shell stays responsive.

<img src="docs/img/multitask.svg" alt="Background job, top, shell loop and kill" width="720">

**Python on the chip.** Recursion, list comprehensions, dicts, f-strings and UTF-8 strings.

<img src="docs/img/python.svg" alt="Running a Python program" width="720">

**System tools and C++ apps.**

<img src="docs/img/system.svg" alt="ls, df, /proc/meminfo, apps" width="720">

**VNC desktop.** A real VNC session from the board: terminal, system monitor, files, draggable windows.

<img src="docs/img/vnc-desktop.png" alt="liftcate VNC desktop with a terminal and the system monitor" width="720">

**Browser terminal (`/term`).** The same shell as telnet and SSH, in any browser on your network.

<img src="docs/img/web-term.png" alt="Browser terminal running liftfetch and Python" width="720">

**File manager (`/files`).** Upload, download, preview and delete files on the board.

<img src="docs/img/web-files.png" alt="Browser file manager showing /etc" width="720">

<details>
<summary><b>All built-in commands (<code>help</code>)</b></summary>

<img src="docs/img/help.svg" alt="help output" width="720">
</details>

## 🏗️ Architecture

<img src="docs/img/architecture.svg" alt="liftcate architecture" width="760">

## 🚀 Quick start

### 1. Pick a firmware

Download from the [latest release](https://github.com/RSMN574/liftcate/releases/latest) or the [`firmware/`](firmware) folder.

| Flash | Boards | File | Filesystem | What's in it |
|---|---|---|---|---|
| **4 MB** | NodeMCU, Wemos D1 mini, most ESP-12E/F | `liftcate-0.13.0-nodemcu-4M.bin` | 2 MB | everything except Lua and the 0.13 hardware extras (see 4M-hw) |
| **4 MB hardware** | the same boards | `liftcate-0.13.0-nodemcu-4M-hw.bin` | 2 MB | swaps VNC, FTP and git lite for `display`, `ir` / `stepper` / `encoder`, `nano` and `/secret` (no Lua, no SD card: they don't fit next to the rest on the ESP8266) |
| **16 MB** | Wemos D1 mini Pro | `liftcate-0.13.0-d1minipro-16M.bin` | 14 MB | everything except Lua and the 0.13 hardware extras |
| **2 MB** | ESP-WROOM-02, some ESP-12 modules | `liftcate-0.13.0-generic-2M.bin` | 256 KB | everything except VNC, FTP, SSH, SPI, git lite, your own services and rules (`svcd`), mDNS (`.local` names), Arduino IDE network upload, per-user limits, `dht` / `ds18b20` / `neopixel`, ICMP `ping` (it times a TCP connect) and the built-in `enum` / `abc` / `io` / `datetime` modules (`apt install pystd`), so `ota github` updates still fit (DOUT flash mode) |
| **1 MB** | ESP-01 / ESP-01S, Sonoff and other 1 MB modules | `liftcate-0.13.0-lite-1M.bin` | 64 KB | no HTTPS / `ai` / mDNS, no OTA, `enum` / `abc` / `io` / `datetime` via `apt install pystd` (DOUT flash mode) |

**Other boards** (new in 0.9.0, tested in the build only so far: please report how it runs):

| Board | File to flash | How | Filesystem | What's missing |
|---|---|---|---|---|
| **ESP32** (DevKit, WROOM/WROVER, 4 MB+) | `liftcate-0.13.0-esp32.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-S2** (4 MB+) | `liftcate-0.13.0-esp32s2.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-S3** (4 MB+) | `liftcate-0.13.0-esp32s3.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-C3** (4 MB+) | `liftcate-0.13.0-esp32c3.bin` | `esptool write_flash 0x0` | 128 KB | |
| **Raspberry Pi Pico W** | `liftcate-0.13.0-picow.uf2` | hold BOOTSEL, plug in, copy the file to the RPI-RP2 drive | 1 MB | Lua, SD card, `/secret` |
| **Raspberry Pi Pico 2 W** | `liftcate-0.13.0-pico2w.uf2` | same as Pico W | 2 MB | |

The `-ota.bin` files next to them are for `ota github` and the `/update` page; you don't flash those by hand. On the ESP32 boards the serial console is UART0 (the USB-to-serial chip on most dev boards). On the ESP32 boards SSH uses the chip's own mbedTLS (with hardware AES and SHA) instead of BearSSL. Pin numbers are the chip's GPIO numbers (`gpio write 2 1`, or `GP2` / `IO2`); the ESP8266 `D1`-style names only exist on the ESP8266.

**Arduino Uno / Nano (ATmega328P)** have 2 KB of RAM, too little for liftcate, and are not supported.

Not sure how much flash your board has? Run `python -m esptool --port COM3 flash_id` and look at "Detected flash size".

### 2. Flash it

```bash
pip install esptool
python -m esptool --port COM3 write_flash 0x0 liftcate-0.13.0-nodemcu-4M.bin
```

Replace `COM3` with your serial port (`/dev/ttyUSB0` on Linux, `/dev/cu.usbserial-*` on macOS). If no port shows up, install the CH340 or CP2102 driver.

### 3. Log in

1. Open a serial terminal at **115200** baud.
2. Log in as **root** with password **liftcate**, then **change it right away**: `passwd <new password>`.
3. Join WiFi: `wifi connect "MyWiFi" <password>`. The setting is saved. If it can't connect within 30 seconds, the board starts its own access point `liftcate-XXXXXX` (password `liftcate`, board IP `192.168.4.1`).
4. From your computer: `ssh root@liftcate.local` (or `ssh root@<board-ip>`), or open `http://liftcate.local/term` in a browser. Telnet, FTP and VNC are off by default to save memory; turn one on with `service telnetd enable` (then `service telnetd start` or reboot).

### Build from source

**Arduino IDE:** add `https://arduino.esp8266.com/stable/package_esp8266com_index.json` to the board manager URLs, install **esp8266 3.1.2**, open `liftcate.ino` (the folder must be named `liftcate`), choose **NodeMCU 1.0**, Flash Size **4MB (FS:2MB OTA:~1019KB)**, lwIP Variant **v2 Lower Memory (no features)**, then upload.

**arduino-cli:**

```bash
arduino-cli core install esp8266:esp8266@3.1.2 \
  --additional-urls https://arduino.esp8266.com/stable/package_esp8266com_index.json
arduino-cli compile -b esp8266:esp8266:nodemcuv2:eesz=4M2M,ip=lm2n --output-dir build .
```

**PlatformIO:** `pio run -e nodemcuv2 -t upload` (or `-e d1minipro16m`, `-e generic2m`, `-e lite1m`).

**ESP32:** install **esp32 3.3.13** from `https://espressif.github.io/arduino-esp32/package_esp32_index.json` and pick Partition Scheme **Minimal SPIFFS (1.9MB APP with OTA)**:

```bash
arduino-cli compile -b esp32:esp32:esp32:PartitionScheme=min_spiffs --output-dir build .
```

The `build_opt.h` file in the sketch folder turns C++ exceptions off on the ESP32 chips, which keeps every image about 200 KB smaller (keep it when you copy the sources).

**Pico W / Pico 2 W:** install **Raspberry Pi Pico/RP2040/RP2350 6.5.0** from `https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json`, Flash Size **2MB (Sketch: 1MB, FS: 1MB)** for the Pico W:

```bash
arduino-cli compile -b rp2040:rp2040:rpipicow:flash=2097152_1048576 --output-dir build .
```

The board-specific bits live in `lc_port.h` / `lc_port.cpp` (chip info, CPU speed, flash, RTC memory, deep sleep) and `lc_hwport.h` (GPIO registers, interrupts, cycle counter).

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
ota check                      # is there a newer version on GitHub?
ota github                     # download and install it

# MQTT
mqtt pub home/room/temp 24.5
```

### Python (`lpy`)

Run `python file.py`, `python -c '...'`, or put a `#!/bin/python` script in `/bin` and call it by name. Programs are compiled to bytecode and run as normal jobs, so they can go to the background.

- **Types:** int, float (32-bit), str (UTF-8 aware), list, tuple, dict, set, bool, None, bytes-like `encode()/decode()`
- **Syntax:** `class` with inheritance, `super()`, dunder methods (`__init__`, `__str__`, `__eq__`, `__len__`, `__iter__`, `__next__`, `__getitem__`, `__bool__`…), `@property`, `@staticmethod`, `@classmethod`, decorators, closures with `nonlocal`, `lambda`, generators with `yield` and `yield from`, `*args` / `**kwargs`, keyword-only args, starred assignment (`a, *rest = xs`), list/dict/set comprehensions, slicing with steps, chained comparisons, `try/except/else/finally`, custom exceptions, `for…else`, `with`, f-strings, `%` and `.format()`
- **Modules:** `json`, `re` (match, search, findall, sub, split, groups, flags), `collections` (`Counter`, `defaultdict`, `namedtuple`, `deque`), `math`, `random` (incl. `choices`, `gauss`), `string`, `time`, `os` and `os.path`, `sys`, `base64` / `binascii` (`hexlify`), `struct` (`pack`, `unpack`, `calcsize`), `gc`, `requests` (`get`, `post`, `.json()`), `gpio` (`mode`, `write`, `read`, `toggle`, `adc`, `pwm`, `tone`, `servo`, `i2c_scan`, `i2c_read`, `i2c_write`, `led`)
- **`asyncio`:** `async def` / `await`, `asyncio.run`, `sleep`, `create_task`, `gather`, `wait_for`, `Event`, `Queue`, task `cancel()`. Tasks are green threads inside one Python job, so the shell keeps running too.
- **`shelve`:** a dict that lives in a file on flash, for data bigger than RAM (`db = shelve.open('/root/data.db')`). Only a small index (8 bytes per key) stays in memory.
- **Pure-Python modules in `/lib`:** `heapq`, `bisect`, `functools` (`lru_cache`, `reduce`, `partial`), `itertools`, `enum`, `abc`, `io`, `datetime`
- **Your own modules:** put `mylib.py` in `/lib` and `import mylib`
- **Standard Python 3 forms (0.11.0):** `match` / `case`, the walrus operator `:=`, type hints, `@dataclass`, `Enum`, `raise … from`, `try/finally` around `return` / `break`, f-string `!r` and `{x=}`, lazy generators and `itertools`, `[*a, *b]` / `{**d}`, `abc`, `io.StringIO`, `datetime` (on 2 MB / 1 MB boards: `apt install pystd`)
- **Not supported:** `bytes` / `bytearray` as separate types, `exec` / `eval`, `async for` / `async with`, multiple inheritance from built-in types, most of the standard library beyond the modules above. Recursion is limited to 64 levels on the ESP8266 and 160 elsewhere.

### Lua

`lua hello.lua`, `lua -e 'print(1 + 1)'` or a `#!/bin/lua` script. Lua 5.3 is translated to Python and runs on the same VM: tables, metatables with `__index` / `__tostring`, closures, varargs, several return values, `string` with Lua patterns, `table`, `math`, `os`, `io`, `pcall` / `error`. No coroutines or `require`. Errors give the Lua line. On the ESP32, S2, S3, C3 and Pico 2 W; the ESP8266 and Pico W have no room for it. See the [reference](docs/REFERENCE.md#lua).

> **Why not swap?** The ESP8266 has no MMU, so it cannot page memory out to flash the way Linux does. `shelve` is the honest alternative: keep large data on flash and only the index in RAM.

### GPIO and hardware

```sh
gpio                            # every pin with its NodeMCU name, mode and level
gpio write D1 1; gpio toggle LED; gpio read D5
gpio pwm D6 512 1000            # duty 0-1023 at 1 kHz
tone D7 440 500                 # a buzzer: 440 Hz for half a second
servo D8 90                     # a hobby servo to 90 degrees
i2cdetect -y 1                  # which I2C devices answer (SDA=D2, SCL=D1)
i2cget -y 1 0x48 0x00           # read a register
gpio edge D3 falling; gpio count D3   # count button presses with an interrupt
gpio wait D3 falling 10         # wait for the edge without blocking other jobs
gpio pulse D5 1                 # length of a high pulse in us (ultrasonic sensors)
gpio shiftout D7 D5 0xA5        # 74HC595 shift register
dht D2 22                       # temperature 23.4 C  humidity 51.0 %
ds18b20 D2                      # every DS18B20 on the 1-Wire pin
neopixel D2 -n 8 0,0,40         # a WS2812 strip
spi 0x9f 0 0 0                  # SPI transfer (SCK D5, MISO D6, MOSI D7, CS D8)
```

From Python: `gpio.pwm("D6", 512, 1000)`, `gpio.dht("D2")`, `gpio.i2c_read(0x48, 2, 0)`, or MicroPython style: `from machine import Pin, PWM, I2C, SPI`, `neopixel.NeoPixel(Pin(4), 8)`, `dht.DHT22(Pin(5))`, `machine.mem32[0x60000318]`. From BASIC: `PWM 12, 512`, `TONE 13, 440, 500`, `SERVO 15, 90`, `NEOPIXEL 4, 255, 0, 0, 8`, `COUNT(0)`, `PULSE(14, 1)`. The pin map and all options are in the [reference](docs/REFERENCE.md#3-gpio-and-hardware).

### Low-level access (root)

```sh
devmem 0x60000318               # read GPIO_IN (all pin levels) like busybox devmem
devmem 0x60000310 32 4          # GPIO2 as output (GPIO_ENABLE_W1TS)
devmem 0x60000308 32 4          # GPIO2 low: the blue LED on most boards turns on
devmem GPIO_IN                  # register names work too; `regs` lists them with their values
memdump 0x40200000 64           # hex dump of the start of the firmware in flash
flashread 0 64                  # read the flash chip itself by offset
rtcmem write 0 42               # 64 RTC memory slots that survive reset and deep sleep
deepsleep 60                    # sleep 60 s (wire D0 to RST to wake up)
cpufreq 80                      # or 160 MHz
```

In Python, `machine.mem32[addr]` reads and `machine.mem32[addr] = value` writes (`gpio.mem32(addr[, value])` works too), plus `machine.freq()`, `machine.unique_id()`, `machine.reset()`, `machine.deepsleep(ms)`, `RTC().memory(slot[, value])`, `gpio.ticks_cpu()`, `gpio.flash_id()` and `gpio.flash_read(offset, n)`.

The ESP8266 has no memory protection, so a read from a bad address resets the board. Only RAM, the peripheral registers (`0x60000000`), DPORT (`0x3FF00000`), IRAM and mapped flash are allowed, IRAM and flash read-only. Writing to RAM can still crash the system: use registers unless you know what is there.

### Web code editor

Open `http://<board>/edit` (or the **Editor** link in the terminal, or **edit** next to a file in `/files`). Type a path or pick one, edit, press **Ctrl-S** to save and **Ctrl-Enter** (or F5) to run. `.py` runs with Python, `.sh` with the shell, `.bas` with BASIC, and the output (and `input()`) appear below the editor. Files in `/var/www` open in a new tab. Normal file permissions apply.

![web editor](docs/img/web-editor.png)

### BASIC

```basic
10 INPUT "Your name"; N$
20 FOR I = 1 TO 3 : PRINT "Hi "; N$; I : NEXT
30 IF RND(6) = 6 THEN PRINT "six!" ELSE GOTO 50
40 LED 1
50 END
```

`basic game.bas` runs a file (also `#!/bin/basic` scripts); `basic` alone is interactive with `LIST`, `RUN`, `NEW`, `SAVE "name"`, `LOAD "name"`, `FILES` and `BYE`. Statements: `PRINT`, `INPUT`, `LET`, `IF THEN ELSE`, `GOTO`, `GOSUB/RETURN`, `FOR/NEXT`, `WHILE/WEND`, `DIM`, `DATA/READ/RESTORE`, `SLEEP`, `RANDOMIZE`, `PINMODE`, `DWRITE`, `LED`, `SHELL`, plus string and math functions (`LEFT$`, `MID$`, `INSTR`, `STR$`, `SQR`, `RND`, `DREAD`, `AREAD`…).

Since 0.6.2, `RUN` compiles the program to the same bytecode as Python and runs it on the Python VM, so a BASIC program is a normal job (Ctrl-C, `&`, `ps`, `kill` work) and loops run about 25% faster than the old interpreter (measured in the emulator). Errors still name the BASIC line: `?division by zero in line 25`.

### git lite

```sh
git clone RSMN574/liftcate -p packages   # only one folder of the repo
cd packages; git status                  # files changed here
git pull                                 # update; keeps your local changes
git pull -f                              # update and restore changed files
```

It downloads files over HTTPS from GitHub (no history, no push). A file you changed is kept unless you add `-f`. Works with public repos and any branch (`-b dev`).

### Permissions, backup and watchdog

```sh
chmod 640 /root/notes.txt; chown bob:dev /home/bob/app.py
groupadd dev; usermod -aG dev bob; groups bob
backup                          # /root/backup-20261217.tar with /etc /root /home /lib
restore /root/backup-20261217.tar; reboot
tar cf /tmp/www.tar /var/www; tar tf /tmp/www.tar
crashlog                        # why the board reset last time, with stack addresses
watchdog                        # reset reason, lowest free heap, low-memory reboot setting
service ftpd disable            # do not start at boot
top                             # live; meminfo shows memory per service
```

### Services, rules and cron

```sh
# /etc/services/logger.conf: a background program that starts at boot and restarts when it exits
exec = python /root/logger.py
restart = on-failure        # always | on-failure | no
delay = 5
enabled = yes
```
```sh
service logger start; service logger status; service logger log
```
```sh
# /etc/rules.conf: checked every 5 seconds, a rule runs once each time its condition becomes true
let temp = dht 4                      # the first number the command prints
when temp > 30 do gpio write 5 1      # fan on
when temp < 28 do gpio write 5 0      # fan off
when hour >= 22 and heap > 8000 do led off
```
`rules` shows the rules and the current values, `rules check` evaluates them now without running anything. In `/etc/crontab`, `@reboot`, `@hourly`, `@daily`, `@weekly`, `@monthly`, `@yearly` and `@every 30` (seconds) work next to the five time fields; every run, its output and its exit code go to `/var/log/cron.log`. Logs move to `<name>.log.1` at 16 KB.

The crash handler saves the reason and stack in RTC memory, which survives the reset, and the next boot writes it to `/var/log/crash.log`. If free memory stays very low for 15 s, the board reboots cleanly (all services start again) instead of hanging. Set the limit with `lowmem=` in `/etc/watchdog.conf`.

### Packages (`apt`)

```sh
apt update                 # download the package list
apt search json            # find packages
apt install todo           # installs pyutils too (dependency)
todo add "water the plants"
apt list --installed
apt upgrade                # update installed packages
apt remove todo
```

The default repository is the [`packages/`](packages) folder of this repo, set in `/etc/apt/sources.list`. A package is one text file: a header (`Package:`, `Version:`, `Description:`, `Depends:`) followed by `=== /path/of/file` sections. `apt install ./mything.pkg` installs a local file. To publish your own repo, put `.pkg` files in a folder, run `python3 packages/mkindex.py`, and add the folder's URL to `sources.list`.

### SSH, scp, sftp and FTP

```sh
ssh root@liftcate.local                    # interactive shell
ssh root@liftcate.local 'df; free'         # run a command
scp notes.txt root@liftcate.local:/root/   # copy to the board
scp root@liftcate.local:/etc/motd .        # copy from the board
sftp root@liftcate.local                   # get / put / ls / mkdir / rm / rename
ftp liftcate.local                         # after: service ftpd enable; service ftpd start
```

The board makes its SSH host key on first boot. `dmesg | grep sshd` shows its fingerprint so you can check it the first time you connect. Logins use the same users and passwords as the console. The board handles one SSH and one FTP client at a time.

### VNC desktop

VNC is off by default; turn it on once as root with `service vncd enable; service vncd start`. Then open a VNC viewer (RealVNC Viewer, TightVNC, TigerVNC, the macOS Screen Sharing app…) and connect to `<board-ip>:5900` (or `<board-ip>::5900`). The default VNC password is `liftcate`; change it right away as root with `vncpasswd <new>` (VNC uses at most 8 characters).

- 480 × 320 desktop with **Terminal**, **Monitor**, **Files** and **About** icons, a taskbar and a clock.
- Windows open with one click, move by dragging the title bar and close with the red ×.
- The terminal is a normal shell (it logs in as the `user=` in `/etc/vnc.conf`, root by default). Type into it, use Ctrl-C, or paste text from your computer's clipboard.
- The board has no memory for a screen buffer, so the desktop is drawn row by row while it is sent and only changed parts are sent again. RRE compression keeps a full screen around 30 KB.
- One viewer at a time. `service vncd stop` turns it off.
- A viewer needs about 15 KB of free memory (`free`). If there is not enough, the viewer shows a message; stop services you don't use, for example `service ftpd stop`.

### Browser terminal and file manager

Open `http://liftcate.local/` (or the board IP) and log in with a board user. `/term` is a full shell, with Ctrl-C, Ctrl-Z, Tab and history buttons for phones. `/files` (root only) lets you browse, upload, download, preview and delete files. Anything you put in `/var/www` is published at `http://<board>/`:

- HTML, CSS, JS, SVG, JPG, PNG, GIF, WebP, MP3, WAV, OGG, MP4, fonts and more get the right content type, so pages, pictures, music and video play in the browser.
- `.md` files are shown as formatted pages (headings, lists, tables, code, links, images). Add `?raw` for the plain text.
- A folder without `index.html` shows a file list.
- Copy files there with `scp photo.png root@<board-ip>:/var/www/` (note the `:` after the address), the `/files` page, sftp, FTP or `wget -O /var/www/cat.jpg <url>`.
- In `/files`, pictures, audio, video and Markdown preview in place, and files in `/var/www` get an **open** link.

### MQTT

Put your broker in `/etc/mqtt.conf` (`host=`, `port=`, `user=`, `pass=`), or pass `-h -p -u -P` each time.

```sh
mqtt pub home/room/temp 24.5            # publish (-r keeps it as the retained value)
adc | mqtt pub home/room/light          # publish what a command prints
mqtt sub 'home/#'                       # print messages until Ctrl-C
mqtt sub home/led/set &                 # or listen in the background
```

From Python (one connection per program, QoS 0):

```python
import mqtt, gpio, time
mqtt.connect('192.168.0.10')            # or mqtt.connect(None) to use /etc/mqtt.conf
mqtt.subscribe('home/led/set')
while True:
    m = mqtt.check()                    # (topic, message) or None, never waits
    if m:
        gpio.led(m[1] == 'on')
        mqtt.publish('home/led/state', m[1])
    time.sleep(0.1)
```

`mqtt pub` is an ordinary command, so it also works from scripts and cron, for example a crontab line `@every 300 echo $(uptime) | mqtt pub home/board/uptime`.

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

### Updating from GitHub

`ota check` reads [`firmware/manifest.txt`](firmware/manifest.txt) in this repo and says whether a newer version exists. `ota github` downloads the file for your board's flash size and reboots into it; your files are kept. HTTPS needs about 22 KB of free memory in one piece, so it stops `sshd` and `ftpd` for a moment when memory is short. To follow your own fork, put `repo=https://raw.githubusercontent.com/<you>/liftcate/main/firmware` in `/etc/ota.conf`. 1 MB boards can't update over WiFi.

### Feature flags

Turn features off in `lc_config.h` to save flash:

| Flag | Feature | Flash |
|---|---|---|
| `LC_WITH_TLS` | HTTPS and `ai` | ~110 KB |
| `LC_WITH_HTTPD` | web server, browser terminal, file manager and `/update` page | ~25 KB |
| `LC_WITH_SSHD` | SSH server with scp and sftp | ~25 KB |
| `LC_WITH_VNC` | VNC desktop | ~15 KB |
| `LC_WITH_FTPD` | FTP server | ~8 KB |
| `LC_WITH_MDNS` | `name.local` | ~25 KB |
| `LC_WITH_OTA` | Arduino IDE network upload (`ota github` and `/update` work without it) | ~15 KB |
| `LC_WITH_I2C` | I2C commands and Python I2C | ~4 KB |
| `LC_WITH_SERVO` | `servo` | ~2 KB |
| `LC_WITH_SENSORS` | `dht`, `ds18b20`, `neopixel` and their Python modules | ~6 KB |
| `LC_WITH_SPI` | `spi` and `gpio.spi` | ~4 KB |
| `LC_WITH_GIT` | git lite | ~8 KB |
| `LC_WITH_SVC` | `svcd`: your services in `/etc/services/` and `/etc/rules.conf` | ~8 KB |
| `LC_WITH_PYLIB` | built-in `/lib/enum.py`, `abc.py`, `io.py`, `datetime.py` (`apt install pystd` without it) | ~6 KB |
| `LC_WITH_LIMITS` | per-user job, memory and disk limits (`/etc/limits.conf`, `ulimit`, `quota`) | a few KB |
| `LC_WITH_LUA` | `lua` (off by default on the ESP8266 and Pico W) | ~55 KB |
| `LC_WITH_DISPLAY` | `display` and the Python / Lua `display` module (off on the ESP8266 except 4M-hw) | ~12 KB |
| `LC_WITH_IO2` | `ir`, `stepper`, `encoder` (off on the ESP8266 except 4M-hw) | ~7 KB |
| `LC_WITH_NANO` | `nano` (off on the ESP8266 except 4M-hw) | ~10 KB |
| `LC_WITH_SECRET` | encrypted `/secret` (off on the ESP8266 except 4M-hw) | ~7 KB |
| `LC_WITH_SD` | SD card at `/sd` (off on the ESP8266) | ~20 KB |
| `LC_WITH_BLE` | `ble scan` (ESP32-S3, C3): off by default, the Bluetooth stack does not fit next to the rest; build with it and the Huge APP partition (no OTA). Too big for the classic ESP32's IRAM | ~340 KB |
| `LC_WITH_ICMP` | real ICMP `ping` (off in the 2 MB build: `ping` times a TCP connect there) | ~2 KB |
| `LC_HW_BUILD` | ESP8266 4M-hw: turns VNC, FTP and git off and the four above (not SD) on | |

`LC_WITH_MDNS` and `LC_WITH_OTA` only save flash when both are off (Arduino OTA uses mDNS).

## 🔐 Security notes

- Change the default root password right after the first boot.
- Telnet, FTP and HTTP (including the browser terminal) are not encrypted. Use SSH, scp or sftp when you can, and only use the others on a network you trust. Telnet, FTP and VNC are off unless you enable them; turn off anything else you don't use with `service <name> disable`.
- VNC is not encrypted either, and its password protocol is weak. Change the VNC password with `vncpasswd`, and use it only on your own network.
- Check the SSH host key fingerprint (`dmesg | grep sshd`) the first time you connect.
- `/secret` without a passphrase protects copies of the file system (backups, a flash dump read elsewhere), not someone who has the board. Set a passphrase (`secret passwd "" new`) if the board itself might be taken. There is no integrity check.
- The OTA and access point password is `AP_PASSWORD` in `lc_net.cpp`. Change it and build your own firmware before real use.

## 🗂️ Source layout

| File | What it does |
|---|---|
| `lc_main.cpp` | boot sequence and main loop |
| `lc_kernel.*` | process table, scheduler, services, dmesg |
| `lc_shell.*` | terminals, login, line editor, parsing and expansion |
| `lc_job.*` | shell scripts: compiled to the shared bytecode (or interpreted), background jobs |
| `lc_lpy.*` | mini Python compiler and VM (asyncio, struct, shelve) |
| `lc_basic.*` | BASIC: editor and compiler to the Python bytecode |
| `lc_hw.*` | GPIO, PWM, edge counters, tone, servo, I2C, SPI, DHT, DS18B20, NeoPixel, RTC memory, deep sleep (commands shared with Python and BASIC) |
| `lc_git.cpp` | git lite |
| `lc_perm.*`, `lc_cmds_perm.cpp` | file permissions, groups, `chmod` / `chown` |
| `lc_tar.cpp` | `tar`, `backup`, `restore` |
| `lc_wdog.cpp` | crash log and low-memory watchdog |
| `lc_mem.*` | `devmem`, `memdump`, Python `machine.mem32` |
| `lc_cmds*.cpp` | built-in commands |
| `lc_procfs.cpp` | `/proc` and `/dev` |
| `lc_net.*` | WiFi, telnetd, ntpd, mDNS, OTA, httpd, TLS |
| `lc_web.cpp` | browser terminal, file manager and code editor |
| `lc_vnc.cpp`, `lc_font.h` | VNC desktop and its 7×12 font |
| `lc_ssh.cpp` | SSH server, scp and sftp |
| `lc_ftp.cpp` | FTP server |
| `lc_mqtt.*` | MQTT client and `mqtt` command |
| `lc_apt.cpp`, `packages/` | package manager and the package repo |
| `lc_ai.cpp` | `ai` command |
| `lc_app.h`, `app_*.cpp` | C++ app API and examples |
| `lc_cron.cpp`, `lc_svc.*` | crond; svcd: your services and `/etc/rules.conf` rules |
| `test/` | regression tests on the emulated board (`test/run.py`, run in CI) |
| `lc_config.h` | feature flags |

## 🗺️ Roadmap

- [ ] Test reports from more boards (ESP-01, Wemos D1 mini, Sonoff, ESP32, Pico W…)
- [x] SSH on the ESP32 (0.9.1)
- [ ] SSH public-key login
- [x] One bytecode for Python, BASIC and shell scripts (BASIC in 0.6.2, shell scripts in 0.10.0)
- [x] Regression tests in CI on an emulated board (0.10.0)
- [ ] More `apt` packages (send yours as a pull request)
- [x] MQTT client (0.4.0)
- [x] `lpy` classes, lambdas and generators (0.3.0)
- [x] SSH, scp and sftp (0.3.0)

Ideas and pull requests are welcome. Please open an [issue](https://github.com/RSMN574/liftcate/issues) first for bigger changes.

## Versions

- **0.13.0 "willow"**: `display` for SSD1306 / SH1106 OLEDs and ST7789 LCDs, also from Python (`display`, MicroPython-style `ssd1306`) and Lua; NEC IR remotes, two background stepper motors and rotary encoders; SD card at `/sd` (`mount`, `/etc/fstab`) on the ESP32 boards and Pico 2 W; encrypted `/secret`; `nano` full-screen editor; ESP32 `touchread`, motors and IR on core 0, `ble scan` (own build only: it does not fit in the standard images); `ping` sends real ICMP echo requests, and `ping`, `wifi scan`, `mqtt sub`, `ir recv`, `stepper wait` no longer hold up other jobs; new ESP8266 4M-hw firmware with the hardware extras instead of VNC, FTP and git
- **0.12.0 "thicket"**: Lua 5.3 programs (`lua file.lua`) on the ESP32 boards and Pico 2 W, translated to the shared bytecode; limits per user in `/etc/limits.conf` (background jobs, memory per job, home size), `ulimit` and `quota`; home directories are private (`drwx------`); the files liftcate puts in `/lib` are updated when the firmware version changes (before, an upgraded board kept the old ones)
- **0.11.0 "fern"**: much more standard Python 3: `match` / `case`, `:=`, type hints, `@dataclass`, `Enum`, `try/finally` on `return` / `break`, `raise … from`, built-in exception classes, lazy generators and `itertools`, f-string `!r` / `{x=}`, `abc`, `io`, `datetime`; web pages stored gzipped; ESP32 images about 200 KB smaller (C++ exceptions off), so the ESP32-C3 has FTP, mDNS, Arduino IDE upload and git again; the 2 MB and 1 MB builds get the new `/lib` modules from `apt install pystd`
- **0.10.0 "harvest"**: shell scripts with `if` / `while` / `for` run on the same bytecode VM as Python and BASIC (counting loops about 4x faster in the emulator; `LSH_BYTECODE=0` uses the old interpreter); module calls in Python and BASIC are cached (a BASIC benchmark went from 87 ms to 6 ms in the emulator); your own services in `/etc/services/*.conf` that start at boot and restart when they exit; automation rules in `/etc/rules.conf`; cron `@hourly` / `@daily` / `@weekly` / `@monthly` / `@yearly` and `/var/log/cron.log`; regression tests run in GitHub CI on the emulated board
- **0.9.1**: SSH, scp and sftp on the ESP32, S2, S3 and C3 (crypto on mbedTLS); VNC back on the ESP32-C3, which drops FTP instead
- **0.9.0 "meadow"**: runs on the ESP32, ESP32-S2, ESP32-S3, ESP32-C3, Raspberry Pi Pico W and Pico 2 W as well as the ESP8266 (a small hardware layer in `lc_port` / `lc_hwport`); `uname`, `lscpu`, `/proc/cpuinfo` and Python `sys.platform` report the real chip; `ota github` picks the firmware for the board; CI builds all ten firmwares
- **0.8.0 "pulse"**: `gpio readall` reads the real registers; edge counters (`gpio edge`, `gpio count`), `gpio wait` that does not block, `gpio pulse`, `gpio shiftout` / `shiftin`; `dht`, `ds18b20`, `neopixel`, `spi`; `regs`, register names in `devmem`, `flashread`, `rtcmem`, `deepsleep`; MicroPython-style `machine` (`Pin`, `Signal`, `PWM`, `ADC`, `I2C`, `SPI`, `RTC`, `mem32[...]`), `neopixel`, `dht`, `ds18x20` modules; new BASIC hardware statements; the 2 MB build drops SSH and SPI to keep OTA
- **0.7.0 "bloom"**: `sed`, `grep` with regular expressions, shell functions and `alias`, `tac`, `cmp`, `paste`, `shuf`, `sha256sum`, `realpath`, `mktemp`, `lscpu`; `gpio readall`, pin names (`D1`), PWM frequency, `tone`, `servo`, I2C tools, also in Python and BASIC; full [reference](docs/REFERENCE.md); `watch` and `led blink` no longer block the board; `$(( $1 + $2 ))` and script exit codes fixed; the 2 MB build drops mDNS and Arduino IDE uploads to keep OTA
- **0.6.2**: BASIC compiles to the Python bytecode and runs on the same VM (first step of one bytecode for Python, BASIC and shell); about 25% faster
- **0.6.1**: `devmem`, `memdump` and Python `machine.mem32` / `freq` / `ticks_cpu` for low-level access; `top` no longer crashes the board (it refreshes as a job instead of running the network inside itself); telnet, FTP and VNC are off by default (`service <name> enable`); more text moved from RAM to flash
- **0.6.0 "canopy"**: web code editor, BASIC, git lite, Python `asyncio` / `struct` / `shelve` and `/lib` modules, `chmod` / `chown` / groups, `tar` / `backup` / `restore`, crash log and watchdog, live `top` and `meminfo`, `service enable/disable`
- **0.5.1**: VNC no longer crashes the board when memory is short (needs about 15 KB free, otherwise the viewer shows why), uses 1.5 KB less RAM, skips huge clipboard pastes; CPU runs at 160 MHz (`cpufreq 80` to save power); Python dicts with many keys are about 20x faster
- **0.5.0 "forest"**: VNC desktop with windows, terminal, system monitor and files
- **0.4.1**: Markdown pages, folder listings, audio/video preview and more file types on the web server
- **0.4.0 "orchard"**: `mqtt` command and Python module, `ota github`, about 2 KB more free RAM
- **0.3.1**: fixes a crash (abort) when an SSH client connects while memory is fragmented
- **0.3.0 "grove"**: Python classes/closures/generators and `json`/`re`/`collections`, `apt`, SSH/scp/sftp, FTP, browser terminal and file manager, 1/2/4/16 MB builds
- **0.2.0 "sapling"**: multitasking, POSIX shell, Python, C++ apps, `ai`, OTA, lite build
- **0.1.0 "sprout"**: first release

## License

[MIT](LICENSE). The ESP32-S3 16 MB image also contains [code from others](docs/THIRD-PARTY.md).

If liftcate made you smile, please give it a ⭐. It helps other people find it.
