# liftcate reference

Everything liftcate understands, in one page: the shell language, every built-in command, GPIO and hardware, Python, Lua and BASIC.
中文版：[REFERENCE.zh-TW.md](REFERENCE.zh-TW.md)

- [1. Shell (lsh)](#1-shell-lsh)
- [2. Commands](#2-commands)
- [3. GPIO and hardware](#3-gpio-and-hardware)
- [4. Python (lpy)](#4-python-lpy)
- [5. BASIC](#5-basic)
- [6. Files under /etc](#6-files-under-etc)

---

## 1. Shell (lsh)

`lsh` is a small POSIX-style shell. The same shell runs on the serial console, telnet, SSH, the browser terminal (`/term`) and in scripts.

### Commands, lists and pipes

| Syntax | Meaning |
|---|---|
| `cmd arg1 arg2` | run a command |
| `a ; b` or a new line | run `a`, then `b` |
| `a && b` | run `b` only if `a` succeeded (exit code 0) |
| `a \|\| b` | run `b` only if `a` failed |
| `a \| b \| c` | pipe: the output of `a` is the input of `b` |
| `cmd &` | run in the background; `$!` is its PID, `jobs`, `fg`, `bg`, `kill` |
| `cmd > file` | write the output to a file |
| `cmd >> file` | append to a file |
| `cmd < file` | read the input from a file |
| `cmd 2> file`, `2>&1` | accepted; errors go to the same output as normal text |
| `# comment` | ignored to the end of the line |

### Quoting and expansion

| Syntax | Meaning |
|---|---|
| `'text'` | literal text, nothing is expanded |
| `"text $x"` | text with variables and `$( )` expanded |
| `\x` | the character x literally |
| `$NAME`, `${NAME}` | variable |
| `$1` … `$9` | script or function arguments, `$0` is the name |
| `$#` | number of arguments |
| `$@`, `$*` | all arguments |
| `$?` | exit code of the last command |
| `$!` | PID of the last background job |
| `$$` | PID of this shell |
| `$(cmd)` | output of a command |
| `$((expr))` | integer arithmetic |
| `*.txt`, `file?.log` | file name globbing in the current or given directory |

Arithmetic in `$(( ))`: `+ - * / %`, comparisons `< <= > >= == !=` (1 or 0), `&& || !`, parentheses, variables with or without `$` (`$((n + 1))` or `$((n+1))`), `$1`, `$#`.

### Variables

```sh
name=world            # no spaces around =
echo "hello $name"
export PATH=/bin      # export is accepted; all variables are shared by the shell's jobs
unset name
env                   # list variables
read answer           # read a line from the terminal into $answer (REPLY if no name)
```

### Control flow

```sh
if [ -f /etc/motd ]; then
  cat /etc/motd
elif [ "$x" = yes ]; then
  echo yes
else
  echo none
fi

while [ $n -lt 5 ]; do n=$((n + 1)); done
until ping -c 1 192.168.0.1; do sleep 5; done
for f in /etc/*.conf; do echo $f; done
for i in $(seq 1 3); do echo $i; done
# break and continue work in while, until and for
```

### Functions

```sh
greet() {
  local who=$1           # local is accepted, variables are global
  echo "hello $who ($# args)"
  return 3               # exit code of the function
}
greet Nick; echo $?      # hello Nick (1 args)  then 3
add() { echo $(( $1 + $2 )); }
x=$(add 2 5)
```

Functions are defined when the script (or line) is read, and stay defined for all sessions until reboot. Call them as simple commands (not inside a pipe).

### Aliases

```sh
alias ll='ls -l'
alias                    # list
unalias ll               # or unalias -a
```

Put aliases, functions and variables in `~/.profile`: it runs at every login.

### Tests: `test` and `[ ]`

| Test | True when |
|---|---|
| `-e f`, `-f f`, `-d f`, `-s f` | exists, is a file, is a directory, is not empty |
| `-z s`, `-n s` | string is empty, is not empty |
| `a = b`, `a != b` | strings equal / differ |
| `a -eq b` `-ne` `-lt` `-le` `-gt` `-ge` | integer comparisons |
| `a < b`, `a > b` | numbers if both are numbers, else strings |
| `! test` | negation |

### Scripts

```sh
#!/bin/sh                 # optional first line
echo "args: $@"
```

Run a script with `sh script.sh args`, `source script.sh` (or `. script.sh`, runs in the current shell), or by name if it is executable on the path (`/bin`). A file starting with `#!/bin/python` runs with Python, `#!/bin/basic` with BASIC. Scripts and Python programs are jobs: they can run in the background and are listed in `ps` and `top`.

A script that uses `if`, `while`, `until` or `for` is compiled to the same bytecode as Python and BASIC: the control flow runs on the VM and each command is a call back into the shell, so commands, aliases, functions, `read`, `sleep`, `top` and background jobs behave as before. `NAME=$((expr))` and `[ a op b ]` with numbers, words or `$variables` run directly without the full command parser, which makes counting loops about 4 times faster. `export LSH_BYTECODE=0` switches back to the statement interpreter.

### Keys

Tab completes commands and file names, Up/Down browse the history (`history`), Ctrl-C stops the job, Ctrl-Z suspends it (`fg`, `bg`), Ctrl-D logs out.

---

## 2. Commands

Type `help` on the board for the short list, or run a command without arguments for its usage.

### Files

| Command | Usage |
|---|---|
| `ls` | `ls [-l] [-a] [path]` |
| `cd`, `pwd` | `cd [dir]` (`cd` alone goes home, `cd -` back) |
| `cat` | `cat [file...]` |
| `touch`, `mkdir`, `rmdir` | `touch f...`, `mkdir [-p] dir...`, `rmdir dir` |
| `rm` | `rm [-r] [-f] path...` |
| `cp`, `mv` | `cp [-r] src... dst`, `mv src... dst` |
| `tree`, `find` | `tree [dir]`, `find [dir] [-name '*.py'] [-type f\|d]` |
| `du`, `df`, `stat` | `du [-s] [path]`, `df`, `stat path` |
| `realpath`, `basename`, `dirname` | path helpers |
| `mktemp` | `mktemp [-d]`: creates `/tmp/tmp.XXXXXXXX` |
| `nano` | `nano file`: full-screen editor (0.13.0). Arrows, Home/End, PgUp/PgDn; `^S` save, `^O` save as, `^X` exit, `^K` cut line, `^U` paste, `^W` search, `^C` position, `^G` help. UTF-8 and Chinese text work. Files up to 16 KB on the ESP8266, 64 KB elsewhere. Not in the standard ESP8266 4M / 16M / 2M / 1M builds (use 4M-hw) |
| `edit`, `vi` | `edit file`: line editor (type lines to append, `:p` print, `:d` delete last line, `:wq` save, `:q` quit); the browser editor at `/edit` is easier |
| `tar` | `tar -cf out.tar paths...`, `tar -xf in.tar [-C dir]`, `tar -tf in.tar` (`-v` lists) |
| `backup`, `restore` | `backup [file.tar]` saves /etc /root /home /lib; `restore file.tar` |
| `chmod`, `chown`, `chgrp` | `chmod [-R] 755\|u+x\|go-w path...`, `chown [-R] user[:group] path...` |
| `mount`, `umount`, `mkfs` | `mount` shows mounts; `mount /sd [cs-pin]` mounts an SD card (root, see [SD card](#sd-card-0130)); `umount /sd`; `mkfs` erases the file system (root) |
| `secret` | encrypted folder `/secret`, see [Encrypted /secret](#encrypted-secret-0130) |

### Text

| Command | Usage |
|---|---|
| `echo`, `printf` | `echo [-n] text`; `printf FORMAT args...` (`%s %d %x %f %c %%`, `\n \t \e`, reuses the format for extra args) |
| `head`, `tail` | `head [-n N] [file]`, `tail [-n N] [file]` |
| `wc` | `wc [-l] [-w] [-c] [file]` |
| `grep` | `grep [-i -v -n -c -q -o -w -l -F] regex [file...]` (Python regex syntax, like `grep -E`) |
| `sed` | `sed [-n] [-i] [-e script]... 'script' [file]`, see below |
| `sort`, `uniq` | `sort [-r] [-n] [-u]`, `uniq [-c] [-d]` |
| `cut` | `cut -d , -f 1,3 [file]`, `cut -c 1-5 [file]` |
| `tr` | `tr [-d] SET1 [SET2]` (ranges like `a-z`) |
| `rev`, `tac`, `nl` | reverse each line, reverse line order, number lines |
| `tee` | `tee [-a] file...` |
| `diff`, `cmp` | `diff f1 f2` (line diff), `cmp f1 f2` (first differing byte) |
| `paste` | `paste [-d delim] f1 f2...` (columns side by side) |
| `shuf` | `shuf [-n N] [file]` (random order) |
| `hexdump` | `hexdump [file]` (offset, hex bytes and text) |
| `base64` | `base64 [-d] [file]` |
| `md5sum`, `sha1sum`, `sha256sum` | checksums of a file or the input |
| `xargs` | `... \| xargs cmd` |
| `seq`, `yes` | `seq [first [step]] last`, `yes [text]` |
| `expr` | `expr 3 + 4`, `expr length STR` |

**sed scripts.** Commands are separated by `;` or new lines, each may start with an address: `N` (line number), `$` (last line), `/regex/`, or a range `first,last`; `!` after the address negates it.

| sed command | Meaning |
|---|---|
| `s/re/to/flags` | substitute; flags `g` (all), `N` (Nth match), `i` (ignore case), `p` (print if replaced). In `to`, `&` is the match and `\1`…`\9` the groups |
| `p`, `d`, `q`, `=` | print, delete, quit, print the line number |
| `a text`, `i text`, `c text` | append after, insert before, change the line |
| `y/abc/xyz/` | translate characters |

```sh
sed 's/foo/bar/g' f.txt          # replace everywhere
sed -n '2,4p' f.txt               # print lines 2 to 4
sed '/^#/d' /etc/crontab          # drop comment lines
sed -i 's/^ssid=.*/ssid=Home/' /etc/wifi.conf   # edit the file in place
sed 's/([a-z]+) ([0-9]+)/\2=\1/'  # groups use ( ), like sed -E
```

### Shell and processes

| Command | Usage |
|---|---|
| `sh`, `source`, `.` | run a script (`source` in the current shell) |
| `test`, `[`, `true`, `false` | conditions |
| `read`, `export`, `unset`, `env`, `printenv` | variables |
| `alias`, `unalias` | aliases |
| `which`, `type` | where a command comes from |
| `history`, `clear`, `sleep`, `time`, `watch` | `sleep 1.5`, `time cmd`, `watch [-n sec] cmd` |
| `exit`, `logout` | leave the shell or end a script with a code |
| `ps`, `top` | `ps`, `top [-b] [-n count] [-d sec]` |
| `jobs`, `fg`, `bg`, `wait` | job control |
| `kill`, `killall`, `pidof` | `kill [-9\|-STOP\|-CONT] pid...`, `killall name` |
| `nohup` | `nohup cmd &` keeps running after logout |
| `service` | `service name start\|stop\|restart\|status\|enable\|disable` (telnetd, ftpd, sshd, httpd, vncd, crond, ntpd, svcd, and your own in `/etc/services/`; `log` for yours) |
| `crontab` | `crontab -l`, `crontab -e` (min hour day month weekday command; `@reboot @hourly @daily @weekly @monthly @yearly @every N`) |
| `rules` | `rules` shows `/etc/rules.conf` and its values, `rules check` evaluates it, `rules run` also runs what is due |

### System

| Command | Usage |
|---|---|
| `uname`, `hostname`, `uptime`, `date`, `cal` | `uname -a`, `hostname [name]`, `date [+%Y-%m-%d %H:%M]`, `cal [month year]` |
| `free`, `meminfo`, `df` | memory and flash |
| `lscpu`, `nproc`, `cpufreq` | CPU info; `cpufreq [80\|160]` (saved in /etc/cpu.conf) |
| `dmesg`, `logger` | kernel log; `logger text` adds to it |
| `crashlog`, `watchdog` | last crashes; `watchdog [lowmem bytes]` |
| `devmem`, `memdump` | `devmem ADDR\|NAME [8\|16\|32 [VALUE]]`, `memdump ADDR [LEN]` (root) |
| `regs`, `flashread` | `regs [NAME...]`, `flashread OFFSET [LEN]` (root), see [Low level](#low-level) |
| `rtcmem`, `deepsleep` | `rtcmem read SLOT [N]`, `rtcmem write SLOT V...`, `deepsleep SEC` (root) |
| `sync`, `reboot`, `poweroff` | |
| `liftfetch` | system summary with the logo |
| `apps` | C++ programs built into the firmware |

### Users and permissions

`whoami`, `id`, `who`, `passwd [user] new`, `useradd user pass`, `userdel user`, `usermod -aG group user`, `groups [user]`, `groupadd`, `groupdel`, `su user pass`, `vncpasswd pass`.

Each home directory (`/home/<user>`) is private (`drwx------`) unless its owner runs `chmod 755 ~`.

**Limits for several users** (`/etc/limits.conf`, root is never limited; not in the 2 MB build):

```
# who      jobs  mem(KB)  disk(KB)     0 or - = no limit; the most specific line wins
*          4     24       512          everybody except root
@users     6     24       1024         members of a group
nick       8     32       2048         one user
```

- `jobs`: background jobs (`cmd &`, cron, services) the user runs at the same time. A new one past the limit gets `job limit reached`.
- `mem`: heap one job may hold. A job that goes over is killed with a message (exit code 137). The figure is the heap the job allocated, as `ps` shows it.
- `disk`: size of `/home/<user>`. Once it is full, opening a file there for writing fails with `Disk quota exceeded` (Python raises `OSError`). A file opened before the home was full can still grow past the limit.
- `ulimit -a` shows your limits; `ulimit -u N` and `ulimit -m KB` lower them for this shell and the jobs it starts (only root can raise them past `/etc/limits.conf`).
- The memory limit has been tested only in the emulator so far, not on a board.
- `quota` shows how full your home is; root can use `quota <user>` and `quota -a`.

### Network

| Command | Usage |
|---|---|
| `ifconfig`, `ip` | addresses |
| `wifi` | `wifi scan`, `wifi connect SSID [pass]`, `wifi status`, `wifi forget`, `wifi ap` |
| `ping`, `nslookup` | `ping [-c n] host` sends ICMP echo requests (0.13.0; `-c 0` runs until Ctrl-C); `ping -p PORT host` times a TCP connect instead; `nslookup host` |
| `wget`, `curl` | `wget [-q] [-k] url [-O file\|-]`, `curl [-k] [-o file] url` |
| `httpd` | web server status |
| `ota` | `ota check`, `ota github`, `ota http://host/file.bin` |
| `mqtt` | `mqtt pub [-r] topic msg`, `mqtt sub topic...`, `mqtt config` |

`ping`, `wifi scan`, `mqtt sub`, `ir recv` and `stepper wait` run in small steps from their job (0.13.0): while they wait, other jobs, the shell and the network keep running, so `mqtt sub a/b &` and `ping -c 0 router &` can run side by side. Inside `$(...)`, `&&` lists and pipes they still wait in place. On the ESP32 boards the name lookup for `ping` still waits for the DNS answer.
| `ai` | `ai [-m model] [-e effort] question` (needs /etc/ai.conf) |

### Packages

`apt update`, `apt install name`, `apt remove name`, `apt list [--installed]`, `apt search word`, `apt show name`, `apt upgrade`.
`git clone owner/repo [dir] [-b branch] [-p path]`, `git pull [-f]`, `git status`, `git log`.

### Programs

`python file.py [args]`, `python -c 'code'`, `lua file.lua [args]`, `lua -e 'code'`, `basic [file.bas]`.

---

## 3. GPIO and hardware

### Pins

| GPIO | NodeMCU / D1 mini | Notes |
|---|---|---|
| 16 | D0 | no PWM, no interrupts; wake from deep sleep |
| 5 | D1 | I2C SCL (default) |
| 4 | D2 | I2C SDA (default) |
| 0 | D3 | FLASH button; must be high at boot |
| 2 | D4 | blue LED (on when low); must be high at boot |
| 14 | D5 | |
| 12 | D6 | |
| 13 | D7 | |
| 15 | D8 | must be low at boot |
| 3, 1 | RX, TX | serial console |
| A0 | A0 | analog input, 0-1023 (about 0-3.2 V on NodeMCU) |

GPIO 6-11 are wired to the flash chip and are refused. Everywhere a pin is expected you can write `4`, `D2`, `GPIO4` or `LED`.

**Other boards (0.9.0).** Pins are the chip's GPIO numbers; `GPIO4`, `IO4` and `GP4` also work, and `LED` is the board's LED. The pins wired to flash or PSRAM are refused: ESP32 6-11, ESP32-S2/S3 26-32, ESP32-C3 12-17. I2C defaults to the board's `SDA` / `SCL` pins (ESP32 21 / 22, Pico 4 / 5), `A0` is the board's first analog pin (ESP32 GPIO 36, Pico GP26). `regs` lists each chip's own GPIO registers (ESP32 GPIO block, Pico SIO) and `devmem` / `memdump` allow that chip's RAM, peripheral and flash ranges. `deepsleep` on the Pico waits and then restarts, because the RP2040 has no timer wake-up from deep sleep. `rtcmem` keeps its 64 words across a reset on every board, but only the ESP chips keep them through deep sleep.

### Shell

```sh
gpio                       # table of all pins: mode and level (same as gpio readall)
gpio mode D5 in            # in | out | pullup | opendrain
gpio write D1 1            # sets the pin to output if needed
gpio toggle LED            # prints the new level
gpio read D5               # prints 0 or 1, exit code 0 when high
gpio pwm D6 512            # duty 0-1023
gpio pwm D6 512 1000       # and set the PWM frequency to 1000 Hz (100-40000, shared by all PWM pins)
adc                        # A0 value 0-1023;  adc -v  also prints volts
led on | off | toggle | blink 3
tone D7 440 500            # square wave 440 Hz for 500 ms (no ms: until tone D7 off)
servo D8 90                # hobby servo angle 0-180 (up to 4 servos); servo D8 off
i2cdetect -y 1             # scan the I2C bus like i2c-tools
i2cget -y 1 0x48 0x00      # read a register (add w for a 16-bit word)
i2cset -y 1 0x3c 0x00 0xaf # write a register (more values allowed)
spi -c D8 0x9f 0 0 0       # SPI transfer on HSPI, prints the bytes read back (-f HZ, -m 0-3, -c none)
```

Edges, pulses and shift registers:

```sh
gpio edge D3 falling       # count falling edges with an interrupt (rising | falling | both | none; not D0)
gpio count D3              # edges so far;  gpio count D3 -r  prints and resets
gpio wait D3 falling 10    # wait up to 10 s for the edge (or high | low); exit code 1 on timeout
gpio pulse D5 1 500        # length of the next high pulse in us (timeout 500 ms), e.g. HC-SR04 echo
gpio shiftout D7 D5 0xA5   # data clock value [bits 1-32] [lsb], e.g. 74HC595
gpio shiftin D6 D5 8       # data clock [bits] [lsb], e.g. 74HC165
```

`gpio readall` reads the real direction from the GPIO registers, so pins set by Python, BASIC, Arduino code or `devmem` show up correctly; `+r`, `+f` or `+b` after the mode means an edge counter is on. In a script, `gpio wait` sleeps like `sleep` and other jobs keep running; inside `$(...)` or a pipe it waits at most 10 s.

Sensors and LED strips (`LC_WITH_SENSORS`, on in every build):

```sh
dht D2 22                  # DHT22/AM2302 (or 11 for DHT11): temperature 23.4 C  humidity 51.0 %
ds18b20 D2                 # every DS18B20 on the 1-Wire pin: 28-0316a2794bff  23.56 C
neopixel D2 255,0,0 #00ff00 off   # WS2812 strip, one color per LED
neopixel D2 -n 30 0,0,40   # the same color on 30 LEDs
```

DHT needs a 10k pull-up and DS18B20 a 4.7k pull-up to 3.3 V. `neopixel` works on GPIO 0-15 (not D0) for up to 256 LEDs; a 5 V strip usually needs a level shifter on the data line.

### Displays (0.13.0)

`LC_WITH_DISPLAY`: on for the ESP32 boards, Pico W / 2 W and the ESP8266 4M-hw build.

```sh
display init ssd1306           # 128x64 OLED on I2C, address 0x3c (sh1106 for 1.3" OLEDs)
display init ssd1306 0x3d 32   # other address, 128x32 panel
display init st7789 5 16 17    # colour LCD on SPI: CS DC [RST] [W H] (240x240 default; 135x240, 172x320 work)
display text 0 0 "Hello" 2     # x y text [size 1-8] [colour] [background]
display print "line"           # console: wraps and scrolls (also: echo hi | display print)
display pixel 10 10            # pixel X Y [colour]
display line 0 0 127 63        # line X0 Y0 X1 Y1 [colour]
display rect 0 0 40 20 fill    # rect X Y W H [colour] [fill]
display clear | fill red | on | off | info | dump
```

`display init` saves the settings in `/etc/display.conf`, so later commands (and Python, Lua, other shells) find the display after a reboot. Every drawing command updates the screen right away. Colours: `white`, `black`, `red`, `green`, `blue`, `yellow`, `cyan`, `magenta`, `orange`, `gray`, `#rrggbb` or a number (OLEDs: 0 or 1). `display dump` prints the OLED framebuffer as text (2x2 pixels per character). I2C uses the pins from `/etc/i2c.conf` (default SDA / SCL); the LCD uses the board's hardware SPI pins. Text is a 5x7 font in 6x8 cells, ASCII only.

### IR remotes, stepper motors, rotary encoders (0.13.0)

`LC_WITH_IO2`: on for the ESP32 boards, Pico W / 2 W and the ESP8266 4M-hw build.

```sh
ir recv D5 10                  # wait up to 10 s for an NEC remote button: addr=0x00 cmd=0x45
ir listen D5; ir read          # decode in the background; read the last code (exit 1: none)
ir send D2 0x00 0x45           # send an NEC code (IR LED with a transistor on the pin)
stepper init D1 D2 D5 D6       # 28BYJ-48 + ULN2003: four coil pins (half steps)
stepper init D1 D2             # or a STEP / DIR driver (A4988, DRV8825)
stepper move 2048 500          # relative steps, speed in steps/s (1-2000, default 300)
stepper wait; stepper status   # wait until it stops; position and steps to go
stepper stop | off             # stop; off also turns the coils off
stepper -m 1 ...               # the second motor
encoder init D5 D6             # rotary encoder A B (KY-040): counts in an interrupt
encoder read | reset           # encoder -e 1 ... for the second one
```

The motors step in the background while scripts run. On the dual-core ESP32 and ESP32-S3 the stepping and IR decoding run on core 0 and scripts on core 1; elsewhere they run in the main loop, so a busy script can make a motor a little uneven.

### SD card (0.13.0)

`LC_WITH_SD`: on for the ESP32 boards and Pico 2 W (not on the ESP8266 or Pico W: it does not fit).

```sh
mount /sd                      # SD card on the hardware SPI pins, CS = the board's SS pin
mount /sd 13                   # another CS pin
ls /sd; cp log.csv /sd/; df    # files under /sd are on the card (FAT)
umount /sd
```

Put `sd` or `sd 13` in `/etc/fstab` to mount the card at boot. Permissions (`chmod`, owners) are not kept on the card.

### Encrypted /secret (0.13.0)

`LC_WITH_SECRET`: on for the ESP32 boards, Pico 2 W and the ESP8266 4M-hw build (not the Pico W).

```sh
secret init                    # files in /secret are encrypted with a key from this chip
secret init mypass             # or with a passphrase as well: unlock it after each boot
secret unlock mypass; secret lock
secret passwd old new          # change the passphrase ("" = none); re-encrypts every file
secret status
```

Everything is root only except `secret status`; `/secret` itself is `drwx------ root`. Files are encrypted with ChaCha20 (each file has its own random nonce); the key is derived from a random salt, the chip ID, the flash ID and the passphrase. Without a passphrase this protects copies of the file system (a `backup` tar file, a flash dump read on another board), but not someone who has the board itself. With a passphrase the files stay locked until `secret unlock`. There is no integrity check (MAC), and files can be at most 32 KB when the passphrase is changed.

### ESP32: BLE, touch, dual core (0.13.0)

```sh
ble scan 5                     # Bluetooth LE devices for 5 s: address, RSSI, name (16 MB S3 build, or your own; see below)
touchread 4                    # capacitive touch value (ESP32, S2, S3; lower = touched on the ESP32)
```

`ble scan` needs `LC_WITH_BLE=1`, which is on only in the 16 MB ESP32-S3 build (next section) and off in the other images: the Bluetooth stack adds about 340 KB and does not fit next to the rest. Build it yourself for the ESP32-S3 or C3 with the Huge APP partition scheme (no OTA updates then); on the classic ESP32 it runs out of IRAM.

### ESP32-S3 16 MB build: links to other devices (unreleased)

Only in the `esp32s3-16M` firmware (16 MB flash, 8 MB PSRAM; `tools/build-s3-16m.sh`).

```sh
uart open 17 18 115200 8N1     # TX pin, RX pin, speed, format; remembered in /etc/uart.conf. -u 2 = the second port
uart cmd AT+GMR                # send a line and print the answer (ESP8266 AT firmware, STM32, GPS...)
uart send hello; uart recv 5   # send a line; print what arrives for 5 s (-x: as hex)
uart write \x01\x03\x00        # raw bytes
uart bridge on 3001            # TCP 3001 = port 1, 3002 = port 2, for PuTTY and other tools. No password! `uart bridge off`

usb type "hello\n"            # types on the computer that the S3's native USB port is plugged into (US layout, ASCII)
usb key CTRL+ALT+T GUI+r F5    # key combinations; usb media play|next|prev|mute|volup|voldown
usb move 100 -20; usb click right; usb scroll -3     # root only

ws connect wss://host/path -m hello -n 1   # WebSocket client: send, print messages (-n how many, -t seconds, -k no certificate check)
ws serve on 81 secret          # server at ws://board:81/?key=secret, started at boot from now on; `ws serve off`
ws send "to every client"; ws recv 10

espnow send all "hi"           # ESP-NOW: up to 250 bytes to one address or all boards, without a router
espnow recv 30                 # address, signal, text
espnow on 6                    # channel; both boards must be on the same one (the router's when WiFi is connected)
espnow peer aa:bb:cc:dd:ee:ff passphrase   # encrypt messages with that board (do the same there)
```

| Command | Usage |
|---|---|
| `arp`, `netstat` | hosts and connections this board knows |
| `nmap` | `nmap host [-p 22,80,1-1000]` open TCP ports, `nmap -sn` hosts on this network (ARP) |
| `traceroute`, `dig` | `traceroute [-m hops] host`, `dig name [A\|AAAA\|MX\|TXT\|NS\|CNAME\|SOA\|SRV\|PTR] [@server]` |
| `nc` | `nc [-u] [-w seconds] host port [text]`, `nc -l [-u] port` |
| `iperf` | `iperf -c host [-t s]`, `iperf -s`: TCP speed, works with iperf 2 |
| `wol` | `wol aa:bb:cc:dd:ee:ff` wakes a computer |

Python: `uart.open(tx, rx, baud, fmt, port)`, `uart.write/read/any/close`, and MicroPython's `machine.UART(1, 115200, tx=17, rx=18)`; `espnow.send(mac, text)`, `espnow.recv()` -> `(mac, text)` or `None`, `espnow.on/peer`; `ws.connect(url)`, `ws.send`, `ws.recv()` (a message or `None`), `ws.close`, and for the server `ws.broadcast(text)`, `ws.next()` -> `(client, text)`, `ws.clients()`; `usb.type/key/move/click/scroll/media/ready`.

```sh
ble scan 5                     # address, signal, name and services of the devices nearby
ble services "Mi Band"         # what a device offers (address or name); then read / write / notify one characteristic
ble read aa:bb:cc:dd:ee:ff 2a19 -x;  ble write DEV UUID -x 01ff;  ble notify DEV 2a37 30
ble serve on my-board          # be a device: a serial service (Nordic UART) for phone apps, from now on also after a reboot
ble send "23.5 C"; ble recv 30 # text to and from the phone. No pairing, no password
ble add 181a 2a6e rn 21.5      # own service and characteristic (r read, w write, n notify), there after `ble serve on` or a reboot
ble set 2a6e 22.0; ble get 2a6e

modbus read 192.168.1.50 0 10             # 10 holding registers over TCP; -t ir|co|di, -i unit, -f s16|hex|u32|s32|f32, -w low word first
modbus write 192.168.1.50 20 3.25 -f f32
uart open 17 18 9600 8E1 21               # RTU: open the port; 21 is the RS-485 transceiver's DE/RE pin (hardware controlled)
modbus read uart1 -i 7 0 2
modbus serve tcp; modbus serve rtu 1 9    # be a device (unit 9 on UART 1): hr, ir, co and di 0-255; `modbus serve off`
modbus set hr 0 215; modbus get co 0 8    # the registers of this board's server

coap get coap://host/path;  coap put coap://host/path text;  coap observe coap://host/path 60
coap serve on [port] [ro]      # /var/NAME values (read, write, observe), /sys/uptime free temp version, /.well-known/core
coap var lamp on; coap var lamp   # set (observers are told) and read a value here

can open 4 5 500               # TX RX kbit/s, through a transceiver (SN65HVD230, TJA1051); -l only listen, -t self test with TX wired to RX
can send 123#DEADBEEF 18DAF110#0201; can recv 10 -i 123; can status

audio pins 15 16 17            # BCLK LRC DIN of an I2S amplifier (MAX98357A) or DAC (PCM5102)
audio beep; audio tone 440:200 0:50 880:200; audio volume 60
audio play song.mp3 -b         # MP3 or PCM WAV; -b returns at once, -o out.wav writes a file instead of playing
audio voice get; audio say 現在溫度25度   # Chinese speech; the voice (2.9 MB) is Espressif's and is fetched from their esp-sr repository once
```

Python: `modbus.read(target, addr, count, type="hr", unit=1)` -> list, `modbus.write(target, addr, value or list, ...)`, `modbus.get/set(type, addr)` for the own server; `coap.get(url)`, `coap.put/post(url, text)`, `coap.var(name[, value])`; `can.open(tx, rx, 500)`, `can.send(id, [bytes])`, `can.recv()` -> `(id, [bytes])` or `None`; `ble.serve(name)`, `ble.send(text)`, `ble.recv()` -> `(characteristic or "uart", text)` or `None`, `ble.set/get(uuid)`; `audio.tone(hz, ms)`, `audio.play(file)`, `audio.say(text)`, `audio.busy()`, `audio.stop()`, `audio.volume(n)`. Sounds play in the background.

Modbus, CoAP without DTLS and the Bluetooth serial service have no password: use them on networks you trust.

With PSRAM, lists from `range()` and generators may have 100000 items instead of 2000, and `free` shows the chip's own RAM and the PSRAM separately. Small objects move to PSRAM when the chip's RAM falls below 110 KB, so WiFi and TLS keep working next to a big program.

#### Database: SQLite

```sh
sqlite data.db "CREATE TABLE t(id INTEGER PRIMARY KEY, at TEXT, temp REAL)"
sqlite data.db "INSERT INTO t(at, temp) VALUES(datetime('now'), ?1)" 21.5     # values after the SQL fill ?1 ?2 ...: safe with any text
sqlite -header data.db "SELECT * FROM t WHERE temp > 20"      # -csv or -json for other programs
sqlite data.db .tables                # .schema shows how they were made
echo "SELECT count(*) FROM t;" | sqlite data.db
sqlite :memory: "SELECT json_extract('{\"a\":[1,2]}', '$.a[1]')"
```

SQLite 3.54.1 with JSON, on the internal flash or the SD card. Each user reaches only files they may read or write; `ATTACH` is off. On the internal flash a change copies the rest of the file, so put many changes into one `BEGIN; ... COMMIT;` and keep databases there below a few hundred KB. A power cut leaves the old or the new content.

Python has the usual module: `import sqlite3; con = sqlite3.connect("data.db")`, `execute`, `executemany`, `executescript`, `fetchone/fetchall`, `commit`, `rollback`, `row_factory = sqlite3.Row`. Integers beyond 32 bits come back as text, and one statement may take 20 seconds at most.

#### JavaScript and WebAssembly

```sh
js -e '[1,2,3].map(function(x) { return x * x })'
js app.js one two                     # args is ["one", "two"]
echo 'print(6 * 7)' | js              # -m KB: memory (1024)

wasm run app.wasm one two             # a WASI program (C, C++, Rust, Zig, TinyGo ...)
wasm call lib.wasm add 2 3            # one exported function
wasm run -t 10 -m 512 unknown.wasm    # at most 10 s and 512 KB
wasm info app.wasm                    # what it imports and exports
```

`js` is MicroQuickJS: ES5 with some newer parts, always in strict mode. There are `print` / `console.log`, `sh("cmd")`, `readFile`, `writeFile`, `appendFile`, `load`, `sleep(ms)`, `setTimeout`, `exit(n)`, `gpio.read(pin)`, `gpio.write(pin, v)`, `gpio.mode(pin, "in|out|up|od")` and `gpio.adc(pin)`.

`wasm` is a sandbox: a program only computes, prints and reads its input. It has no files and no network. `-g` lets it use GPIO, `-s` lets it run shell commands as you. It gets 2048 KB of memory unless `-m` says otherwise. Build Rust with `--target wasm32-wasip1`. The board's own functions are in the module `liftcate`: `gpio_mode(pin, 0 in | 1 out | 2 pull-up | 3 open drain)`, `gpio_write(pin, v)`, `gpio_read(pin)`, `adc_read(pin)`, `delay(ms)`, `millis()`, `print(ptr, len)`, `sh(cmd, len, buf, size)`. One program at a time; very long code without a loop or a call can end in "stack overflow".

Programs of both kinds run on the second core, so the shell and the services go on.

#### Automation: events

Next to `let` and `when`, `/etc/rules.conf` can react to events. The command gets the message as `$1` and its source as `$2` (write `"$1"`):

```sh
when temp > 30 for 5m do gpio write 5 1            # only when it stays true for 5 minutes (s, m, h)
on gpio 4 falling pullup 50ms do ws send doorbell  # rising falling change; 50ms: ignore bouncing contacts
on time 07:30 weekdays do audio say 早安            # or mon,wed,sun / weekend
on mqtt home/+/set do sh /root/set.sh "$1" "$2"    # broker from /etc/mqtt.conf
on ws = lamp on do gpio write 5 1                  # "= TEXT": only this message
on ble do echo "$1" >> /root/phone.txt             # also: on espnow [MAC], on uart1, on uart2, on coap NAME
on hook door key s3cret do gpio write 5 1          # http://BOARD/hook/door?key=s3cret&d=message
```

`rules check` tells which lines it understands, `rules` how often each ran, `rules fire ws - "lamp on"` tries one. Commands run as root. A line that wants `ws`, `ble`, `espnow` or `uart1` takes those messages, so `ws recv` and Python no longer see them. A hook without a `key` needs the root login.

#### Several boards: `cluster`

```sh
cluster join my-long-key kitchen      # on every board: the same key (8 or more characters), a name of its own
cluster nodes                         # who is there; cluster add IP for a board in another network
cluster run uptime                    # on every board; -n kitchen: on one
cluster map "python /root/work.py {}" 1..100       # one job per item, shared among the boards, answers in order
cluster push work.py                  # copy a file to all others
```

Python: `import cluster; cluster.map("python /root/work.py {}", range(100))`, `cluster.run("uptime")`, `cluster.nodes()`. If a board disappears, another one does its item again, so an item may run twice. **Whoever has the key can run commands as root on every board.** Requests are signed and cannot be replayed, but the content is not encrypted. TCP 5691, UDP 5690.

### Low level

```sh
devmem 0x60000318          # read a register or RAM word (root); devmem ADDR 8|16|32 VALUE writes
devmem GPIO_IN             # register names work too
regs                       # every named register and its value (regs GPIO lists only the GPIO ones)
memdump 0x3FFE8000 64      # hex dump of RAM, IRAM or mapped flash
flashread 0 64             # read the flash chip itself by offset (root), up to 4096 bytes
rtcmem write 0 123         # 64 RTC memory slots (0-63) that survive reset and deep sleep
rtcmem read 0 4
deepsleep 60               # sleep 60 s (root); wire D0 to RST so the board wakes and boots again
cpufreq 160                # 80 or 160 MHz
```

Register names: `GPIO_OUT`, `GPIO_OUT_W1TS`, `GPIO_OUT_W1TC`, `GPIO_ENABLE` (+ `_W1TS`, `_W1TC`), `GPIO_IN`, `GPIO_STATUS`, `GPIO_STATUS_W1TC`, `GP16_OUT`, `GP16_ENABLE`, `GP16_IN`, `IOMUX_GPIO0`...`IOMUX_GPIO15`, `TIMER1_LOAD/COUNT/CTRL`, `TIMER2_LOAD/COUNT/CTRL`, `UART0_CLKDIV/STATUS/CONF0`, `UART1_CLKDIV/STATUS/CONF0`, `RTC_USER_MEM`. Only RAM, IRAM, mapped flash and the peripheral registers can be read, so a typo cannot crash the board; writes are limited to RAM and registers.

Turn an LED on D1 on and off straight through the registers:

```sh
devmem GPIO_ENABLE_W1TS 32 0x20   # bit 5 = GPIO5 as output
devmem GPIO_OUT_W1TS 32 0x20      # high
devmem GPIO_OUT_W1TC 32 0x20      # low
```

The bus number in the i2c commands is optional (there is one bus). I2C uses SDA=GPIO4 (D2) and SCL=GPIO5 (D1); change them in `/etc/i2c.conf` with lines like `sda=D3` and `scl=D4` (read when the bus is first used, so reboot after a change).

A shell loop that blinks an LED on D1 and stops when a button on D3 is pressed:

```sh
gpio mode D3 pullup
while gpio read D3 > /dev/null; do gpio toggle D1 > /dev/null; sleep 0.5; done
```

### Python: `gpio`

| Function | Meaning |
|---|---|
| `gpio.mode(pin, m)` | `gpio.OUT`, `gpio.IN`, `gpio.PULLUP`, or `"out"`, `"in"`, `"pullup"`, `"opendrain"` |
| `gpio.write(pin, v)`, `gpio.read(pin)` | digital out / in |
| `gpio.toggle(pin)` | flips the output, returns the new level |
| `gpio.pwm(pin, duty[, freq])` | duty 0-1023 |
| `gpio.adc()` | A0, 0-1023 |
| `gpio.led(on)` | the on-board LED |
| `gpio.tone(pin, hz[, ms])` | square wave; `hz` 0 stops it |
| `gpio.servo(pin, angle)` | 0-180; `None` releases the servo |
| `gpio.pin("D2")` | the GPIO number of a pin name (4) |
| `gpio.i2c_scan()` | list of addresses that answer |
| `gpio.i2c_read(addr, n[, reg])` | list of `n` bytes (writes `reg` first if given) |
| `gpio.i2c_write(addr, data)` | `data` is a list of bytes, a number or a string |
| `gpio.edge(pin, e)`, `gpio.count(pin[, reset])` | edge counter: `"rising"`, `"falling"`, `"both"`, `"none"` |
| `gpio.pulse_in(pin, level[, timeout_us])` | pulse length in us, -1 on timeout (at most 1 s) |
| `gpio.shift_out(data, clk, value[, bits, lsb])`, `gpio.shift_in(data, clk[, bits, lsb])` | shift registers |
| `gpio.is_output(pin)` | the real direction from the registers |
| `gpio.dht(pin[, 11\|22])` | `(temperature, humidity)` |
| `gpio.ds18b20(pin)` | `[(id, temperature), ...]` for every sensor on the pin |
| `gpio.neopixel(pin, colors)` | `colors` is a list of `(r, g, b)` |
| `gpio.spi(data[, hz, mode, cs])` | full-duplex transfer, returns the bytes read; `cs` `None` = drive CS yourself (default 15) |
| `gpio.rtc_mem(slot[, v])` | RTC memory slot 0-63 |
| `gpio.flash_read(offset, n)` | bytes from the flash chip (root) |
| `gpio.deepsleep(ms)` | deep sleep (root); the board boots again when it wakes |
| `gpio.mem8/mem16/mem32(addr[, v])` | register access (root) |
| `gpio.freq([hz])`, `gpio.ticks_cpu()`, `gpio.unique_id()`, `gpio.flash_id()`, `gpio.reset()` | system |
| constants | `gpio.OUT`, `gpio.IN`, `gpio.PULLUP`, `gpio.HIGH`, `gpio.LOW`, `gpio.LED` |

Pins are numbers or names: `gpio.write("D1", 1)`. A bad pin raises `ValueError`, a missing I2C device `OSError`.

```python
import gpio, time
# read a BH1750 light sensor at 0x23
gpio.i2c_write(0x23, [0x10])          # continuous high-resolution mode
time.sleep_ms(180)
hi, lo = gpio.i2c_read(0x23, 2)
print("lux", (hi << 8 | lo) / 1.2)
```

### Python: `display` and the new `gpio` functions (0.13.0)

| Function | Meaning |
|---|---|
| `display.init("ssd1306"[, addr])`, `display.init("st7789", cs, dc[, rst, w, h])` | set up a display (or use the one from `/etc/display.conf`) |
| `display.text(s, x, y[, colour][, size][, bg=])` | text, like MicroPython's `framebuf` |
| `display.pixel(x, y[, c])`, `display.line(x0, y0, x1, y1[, c])`, `display.rect(x, y, w, h[, c][, fill=True])` | drawing |
| `display.clear([c])`, `display.fill(c)`, `display.print(s)`, `display.show()`, `display.power(on)` | screen |
| `display.width()`, `display.height()`, `display.rgb(r, g, b)` | size; RGB565 colour |
| `gpio.ir_recv(pin)` | `None` or `(address, command)`; starts listening on the first call |
| `gpio.ir_send(pin, address, command)` | NEC code |
| `gpio.stepper_init(m, [in1, in2, in3, in4])` or `[step, dir]` | motor 0 or 1 |
| `gpio.stepper_move(m, steps[, speed])`, `gpio.stepper_left(m)`, `gpio.stepper_stop(m[, off])` | steps run in the background |
| `gpio.encoder(a, b)`, `gpio.encoder(a)`, `gpio.encoder_reset(a)` | start an encoder and read its count |
| `gpio.touch(pin)` | touch value (ESP32 boards); `ValueError` on other pins |

`from ssd1306 import SSD1306_I2C` gives MicroPython's `ssd1306` driver API (`fill`, `pixel`, `text`, `rect`, `fill_rect`, `hline`, `vline`, `line`, `show`, `poweroff`, `contrast`, `invert`) on top of `display`. In Lua, `display` is available as a global with the same functions (`display.text("hi", 0, 0)`).

### Python: MicroPython-style `machine`, `neopixel`, `dht`, `ds18x20`

`/lib/machine.py` and friends give the usual MicroPython classes on top of `gpio`, so most ESP8266 MicroPython examples run as they are:

```python
from machine import Pin, PWM, ADC, I2C, SPI, Signal, RTC
import machine, neopixel, dht, time

led = Pin(2, Pin.OUT, value=1)
led.off(); led(1); led.toggle()
btn = Pin(0, Pin.IN, Pin.PULL_UP)
btn.irq(handler=lambda p: print("pressed"), trigger=Pin.IRQ_FALLING)
PWM(Pin(14), freq=1000, duty=512)
print(ADC(0).read(), I2C(scl=Pin(5), sda=Pin(4)).scan())
spi = SPI(1, baudrate=1000000); cs = Pin(15, Pin.OUT, value=1)
cs(0); spi.write([0x9f]); print(spi.read(3)); cs(1)
np = neopixel.NeoPixel(Pin(4), 8); np.fill((0, 0, 30)); np[0] = (255, 0, 0); np.write()
d = dht.DHT22(Pin(5)); d.measure(); print(d.temperature(), d.humidity())
print(hex(machine.mem32[0x60000318]))   # GPIO_IN
RTC().memory(0, 42)
while True:
    machine.poll()        # runs the irq handlers of pins that saw an edge
    time.sleep_ms(20)
```

Differences from MicroPython: interrupts count edges in the background and the Python handlers run when you call `machine.poll()` or `pin.poll_irq()`; `pin.count()` gives the number of edges. I2C pins come from `/etc/i2c.conf`. Bytes are lists of ints. `machine.unique_id()` is a hex string. `machine` used to be another name for `gpio`; use `gpio` for its functions.

### BASIC

`PINMODE p, m` (0 in, 1 out, 2 pull-up), `DWRITE p, v`, `DREAD(p)`, `AREAD`, `LED v`, `PWM p, duty[, hz]`, `TONE p, hz[, ms]`, `SERVO p, angle`, `EDGE p, k` (0 none, 1 rising, 2 falling, 3 both), `COUNT(p[, reset])`, `PULSE(p, level[, timeout_us])`, `SHIFTOUT data, clk, value[, bits, lsb]`, `SHIFTIN(data, clk[, bits, lsb])`, `NEOPIXEL p, r, g, b[, count]`, `PEEK(addr)`, `POKE addr, v` (root), `RTCMEM slot, v`, `RTCMEM(slot)`, `DEEPSLEEP ms`. BASIC takes GPIO numbers (D1 is 5).

---

## 4. Python (lpy)

`python file.py [args]` or `python -c 'code'`. lpy compiles Python to bytecode and runs it as a job (`&`, Ctrl-C, `kill` work). `import x` loads built-in modules or `/lib/x.py` (put your own modules there).

### Language

- **Types:** `int` (32-bit), `float` (32-bit), `str` (UTF-8), `list`, `tuple`, `dict` (keeps insertion order), `set`, `frozenset`, `bool`, `None`, `range`. `str.encode()` / `.decode()` work on strings (there is no separate `bytes` type).
- **Statements:** `if/elif/else`, `while`, `for` (with `else`), `break`, `continue`, `pass`, `def`, `return`, `class`, `try/except/else/finally` (`finally` also runs on `return`, `break` and `continue`), `raise`, `raise X from Y`, `with` (any object with `__enter__`/`__exit__`; files close themselves), `assert`, `del`, `global`, `nonlocal`, `import`, `from x import y`, `async def`, `await`, `yield`, `yield from`, `lambda`, `match`/`case`.
- **match/case:** literals, captures, `_`, dotted values (`Color.RED`), sequences with `*rest`, mappings (`{"k": v, **rest}`), class patterns (`Point(x=0, y=y)`, positional through `__match_args__` or dataclass fields), `|` alternatives, `as`, and `if` guards.
- **Expressions:** `a if c else b`, chained comparisons (`1 < x < 5`), `in`, `not in`, `is`, `is not`, `and`, `or`, `not`, `**`, `//`, `%`, bit operators, slices with steps (`s[::-1]`), list/dict/set comprehensions and generator expressions, starred unpacking (`a, *rest = xs`), star displays (`[*a, *b]`, `{**d1, **d2}`), the walrus operator (`while (n := f()) > 0`), tuple keys (`d[x, y]`), `*args`, `**kwargs`, keyword-only arguments, default values.
- **Type hints:** annotations on arguments, return values and variables (`x: int = 0`, `def f(a: list[str]) -> dict[str, int]:`) are accepted and ignored; `typing` (`List`, `Optional`, `Any`…) and `from __future__ import annotations` import without error.
- **Strings:** f-strings with format specs (`f"{x:03d}"`, `f"{n:,}"`, `f"{x:.2e}"`), `!r` / `!s`, self-documenting `f"{x=}"`, `%` formatting, `.format()`, `\n \t \x41 \u00e9`, triple quotes, raw strings.
- **Generators:** functions with `yield` are lazy: infinite generators, `next(g)`, `next(g, default)`, `yield from`, `return` inside a generator, `try/finally` inside a generator, and `__iter__` written as a generator. `enumerate`, `zip`, `map`, `filter` and `itertools` stay lazy when given a generator.
- **Classes:** inheritance, `super()`, `@property` with `.setter`, `@staticmethod`, `@classmethod`, decorators, dunder methods (`__init__ __str__ __repr__ __eq__ __lt__ __add__ __len__ __getitem__ __setitem__ __iter__ __next__ __contains__ __call__ __bool__ __enter__ __exit__`…), class attributes visible inside the class body, `type(x).__name__`.
- **Exceptions:** built-in classes such as `ValueError`, `KeyError`, `IndexError`, `TypeError`, `ZeroDivisionError`, `OSError`, `StopIteration` with their parents (`except LookupError` catches `KeyError`), custom exceptions with extra fields, `e.args`, `str(e)`, `repr(e)`.
- **dataclasses:** `@dataclass` (with `field(default=…, default_factory=…)`, `__post_init__`, generated `__init__`, `__repr__`, `__eq__`) and `asdict`.
- **enum:** `Enum`, `IntEnum`, `auto()`; `Color.RED.name`, `.value`, `Color(1)`, `Color["RED"]`, iteration and `len(Color)`.
- **Not supported:** `bytes` / `bytearray` as separate types, `exec` / `eval`, `async for` / `async with`, multiple inheritance from built-in types. Floats are 32-bit (about 7 digits). Recursion depth is 64 on the ESP8266 and 160 on other boards.

### Built-in functions

`print input len str int float bool list tuple dict set frozenset range abs min max sum round pow divmod sorted reversed enumerate zip map filter any all ord chr hex oct bin repr type isinstance hasattr getattr setattr delattr callable iter next id hash format open exit super object property staticmethod classmethod Exception`, `dict.fromkeys`, `str.casefold`, plus `sleep(s)`, `sleep_ms(ms)` and `ticks_ms()`.

`open(path, mode)` supports `r`, `w`, `a` with `read`, `readline`, `readlines`, `write`, `writelines`, iteration and `with`.

### Modules

| Module | Contents |
|---|---|
| `time` | `sleep`, `sleep_ms`, `time`, `ticks_ms`, `ticks_diff`, `monotonic`, `localtime`, `mktime`, `strftime` |
| `math` | `sqrt sin cos tan asin acos atan atan2 floor ceil trunc log log10 log2 exp fabs pow hypot degrees radians isnan isinf isclose gcd factorial fmod`, `pi e tau inf nan` |
| `random` | `random randint randrange uniform choice choices shuffle sample gauss getrandbits seed` |
| `os`, `os.path` | `system popen listdir getenv environ remove rename mkdir rmdir getcwd chdir stat uname`, `path.join exists isdir isfile basename dirname split splitext getsize` |
| `sys` | `argv exit platform version version_info maxsize implementation stdout stderr` (`.write`, `.flush`) |
| `json` | `dumps loads dump load` |
| `re` | `match search fullmatch findall sub split compile escape`, flags `I M`; groups, named groups, `\d \w \s \b`, `* + ? {m,n}` and lazy forms, `(?:...)` |
| `collections` | `Counter defaultdict OrderedDict deque namedtuple` |
| `string` | `ascii_letters ascii_lowercase ascii_uppercase digits hexdigits punctuation whitespace printable` |
| `base64` | `b64encode b64decode hexlify unhexlify` |
| `struct` | `pack unpack unpack_from calcsize` (`<>!=@ b B h H i I l L q Q f d s x ?`) |
| `requests` | `get post put delete`, response `.status_code .text .json()` |
| `mqtt` | `connect publish subscribe check disconnect` |
| `asyncio` | `run sleep sleep_ms create_task gather wait_for Event Queue current_task` |
| `shelve` | `open(path)`: a dict stored on flash |
| `gc` | `mem_free collect` |
| `gpio` | see [GPIO](#python-gpio) |
| `machine`, `neopixel`, `dht`, `ds18x20` | MicroPython-style hardware classes, see [GPIO](#python-micropython-style-machine-neopixel-dht-ds18x20) |
| `dataclasses` | `dataclass field asdict` |
| `typing`, `__future__` | accepted so type-hinted code runs; names are placeholders |
| `/lib` | `heapq`, `bisect`, `functools` (`reduce partial lru_cache`), `itertools` (`count cycle repeat chain accumulate islice takewhile dropwhile filterfalse starmap compress pairwise product permutations combinations zip_longest groupby`, all lazy), `enum`, `abc` (`ABC abstractmethod`), `io` (`StringIO BytesIO`), `datetime` (`datetime date timedelta`) |

The 2M and 1M builds leave out `/lib/enum.py`, `abc.py`, `io.py` and `datetime.py` to save flash: install them with `apt install pystd`.

The files in `/lib` that come with liftcate are rewritten when the firmware version changes, so an upgrade brings their new versions. Keep your own modules under other names. When the filesystem is smaller than 512 KB (4 MB ESP32 boards, 2M and 1M ESP8266 builds) these modules stay in the firmware instead: `import` finds them, but `ls /lib` does not list them. A file of the same name in `/lib` is used first.

### Lua

`lua file.lua [args]`, `lua -e 'code'`, or a `.lua` / `#!/bin/lua` script. liftcate translates Lua 5.3 to Python and runs it on the same VM, so Lua programs are jobs too (`&`, Ctrl-C, `kill`). Errors name the Lua line: `lua: line 3: attempt to index a nil value (field 'x')`. Lua is in the ESP32, ESP32-S2, S3, C3 and Pico 2 W firmware; the ESP8266 and Pico W images have no room for it (about 55 KB).

- **Syntax:** `local`, functions with closures and varargs (`...`, `select`), several return values, `if/elseif`, `while`, `repeat/until`, numeric and generic `for` (`pairs`, `ipairs`, your own iterators), `break`, `goto continue`, `and`/`or`/`not`, `..`, `#`, `//`, `^`, bit operators, long strings `[[...]]`, methods with `:`
- **Tables:** constructors, `t.x`, `t[k]`, `t.x = nil`, `setmetatable` with `__index` and `__tostring` (enough for classes)
- **Libraries:** `print`, `type`, `tostring`, `tonumber`, `pairs`, `ipairs`, `next`, `select`, `unpack`, `error`, `assert`, `pcall`, `rawget`/`rawset`/`rawequal`/`rawlen`; `string` (`len sub upper lower rep reverse byte char format find match gmatch gsub`, Lua patterns without `%b` and `%f`), `table` (`insert remove concat sort unpack pack`), `math`, `os` (`time clock date getenv remove rename execute exit`), `io.write`, `io.read`, `io.open`, `io.lines`; plus `sleep(sec)` and `gpio` as in Python
- **Not supported:** coroutines, `require`, `goto` other than `goto continue`, metamethods other than `__index` and `__tostring` (no operator overloading), integer/float subtypes (numbers are the 32-bit ints and floats of lpy). Tables are Python dicts, so `#t` counts the keys 1, 2, 3... until the first gap.

---

## 5. BASIC

`basic file.bas` runs a program; `basic` alone opens the interactive editor. Programs compile to the same bytecode as Python.

### Program and editor

Lines start with a number (`10 PRINT "HI"`); typing a number alone deletes that line. A file without line numbers is numbered 10, 20, 30… Several statements go on one line with `:`. Interactive commands: `RUN`, `LIST [a-b]`, `NEW`, `SAVE "name"`, `LOAD "name"`, `FILES`, `HELP`, `BYE`. Other lines run at once (`PRINT 2+2`).

### Values

Numbers (`A`, `COUNT`), strings (`N$`), arrays (`DIM A(10)`, `DIM M(3,3)`, `DIM N$(5)`; without `DIM`, 0 to 10). Arrays start at index 0. Numbers are 32-bit; `&HFF` is hexadecimal.

Operators: `+ - * /`, `^` (power), `\` (integer divide), `MOD`, `= <> < > <= >=`, `AND OR NOT`. True is -1, false is 0. `+` joins strings.

### Statements

| Statement | Meaning |
|---|---|
| `PRINT a; b, c` or `? ...` | `;` joins, `,` moves to the next 14-column zone, a trailing `;` keeps the line; `TAB(n)`, `SPC(n)` |
| `INPUT ["prompt";] A, B$` | read values (comma separated) |
| `LET A = 1` or `A = 1` | assignment |
| `IF c THEN ... [ELSE ...]` | `THEN 100` / `ELSE 200` jump to a line |
| `GOTO n`, `GOSUB n`, `RETURN` | jumps and subroutines |
| `FOR I = a TO b [STEP s]` … `NEXT [I]` | counted loop |
| `WHILE c` … `WEND` | loop while true |
| `DIM A(n[, m])` | array |
| `DATA 1, "x"`, `READ A, B$`, `RESTORE` | constants in the program |
| `END`, `STOP` | stop the program |
| `REM text` or `' text` | comment |
| `CLS`, `SLEEP s`, `PAUSE ms`, `RANDOMIZE [seed]` | screen and time |
| `PINMODE p,m` `DWRITE p,v` `LED v` `PWM p,d[,hz]` `TONE p,hz[,ms]` `SERVO p,a` `EDGE p,k` `SHIFTOUT d,c,v` `NEOPIXEL p,r,g,b[,n]` `POKE a,v` `RTCMEM s,v` `DEEPSLEEP ms` | hardware |
| `SHELL "cmd"` or `SYSTEM "cmd"` | run a shell command; `SYSTEM` alone leaves BASIC |

### Functions

`ABS INT FIX SGN SQR SIN COS TAN ATN EXP LOG RND MIN MAX` (math; `RND(6)` is 1-6, `RND` 0-1), `LEN VAL ASC CHR$ STR$ LEFT$ RIGHT$ MID$ INSTR UCASE$ LCASE$ STRING$ SPACE$` (strings), `TIMER TIME$ DATE$` (time), `DREAD(p) AREAD COUNT(p) PULSE(p,l) SHIFTIN(d,c) PEEK(a) RTCMEM(s)` (pins and memory; `COUNT` without parentheses is an ordinary variable).

Errors name the BASIC line: `?division by zero in line 25`.

```basic
10 REM thermostat with a buzzer on D7 (GPIO13)
20 T = AREAD / 10
30 PRINT "level"; T
40 IF T > 60 THEN TONE 13, 880, 200
50 PAUSE 1000
60 GOTO 20
```

---

## 6. Files under /etc

| File | Purpose |
|---|---|
| `/etc/wifi.conf` | SSID and password, one per line (written by `wifi connect`) |
| `/etc/hostname`, `/etc/timezone` | board name; time zone like `CST-8` |
| `/etc/passwd`, `/etc/shadow`, `/etc/group`, `/etc/perms` | users, password hashes, groups, file permissions |
| `/etc/limits.conf` | per-user limits: `who jobs mem(KB) disk(KB)`, see [Users and permissions](#users-and-permissions) |
| `/etc/services.conf` | `disabled=telnetd ftpd vncd` |
| `/etc/rc.local` | shell script run at boot |
| `/etc/crontab` | scheduled commands; each run is logged in `/var/log/cron.log` |
| `/etc/services/<name>.conf` | your services: `exec=`, `user=`, `restart=always\|on-failure\|no`, `delay=` seconds, `enabled=yes\|no`; output in `/var/log/<name>.log`; given up after 5 exits in a minute |
| `/etc/rules.conf` | `interval N`, `let NAME[n] = command` (the n-th number it prints), `when A op B [and\|or ...] do command`; built-in values `hour minute weekday uptime heap`; actions are logged in `/var/log/rules.log` |
| `/etc/motd` | message after login |
| `/etc/cpu.conf` | `80` or `160` (written by `cpufreq`) |
| `/etc/watchdog.conf` | `lowmem=2500`: reboot when free memory stays below it |
| `/etc/ai.conf` | `key=`, `model=`, `effort=`, `max_tokens=` for `ai` |
| `/etc/mqtt.conf` | `host=`, `port=`, `user=`, `pass=` |
| `/etc/git.conf`, `/etc/apt/sources.list` | where git lite and apt download from |
| `/etc/ota.conf` | `repo=URL` to take `ota github` updates from another place |
| `/etc/vnc.conf` | VNC desktop settings |
| `/etc/i2c.conf` | `sda=` and `scl=` pins for I2C |
| `/etc/display.conf` | the display set up by `display init` |
| `/etc/fstab` | `sd [cs-pin]`: mount the SD card at `/sd` at boot |
| `/etc/secret.conf` | salt and key check for `/secret` (no key in it) |
| `/etc/ssh/` | SSH host key |
