# liftcate reference

Everything liftcate understands, in one page: the shell language, every built-in command, GPIO and hardware, Python and BASIC.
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
| `edit`, `vi` | `edit file`: line editor (type lines to append, `:p` print, `:d` delete last line, `:wq` save, `:q` quit); the browser editor at `/edit` is easier |
| `tar` | `tar -cf out.tar paths...`, `tar -xf in.tar [-C dir]`, `tar -tf in.tar` (`-v` lists) |
| `backup`, `restore` | `backup [file.tar]` saves /etc /root /home /lib; `restore file.tar` |
| `chmod`, `chown`, `chgrp` | `chmod [-R] 755\|u+x\|go-w path...`, `chown [-R] user[:group] path...` |
| `mount`, `mkfs` | show mounts; `mkfs` erases the file system (root) |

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
| `service` | `service name start\|stop\|restart\|status\|enable\|disable` (telnetd, ftpd, sshd, httpd, vncd, crond, ntpd) |
| `crontab` | `crontab -l`, `crontab -e` (min hour day month weekday command) |

### System

| Command | Usage |
|---|---|
| `uname`, `hostname`, `uptime`, `date`, `cal` | `uname -a`, `hostname [name]`, `date [+%Y-%m-%d %H:%M]`, `cal [month year]` |
| `free`, `meminfo`, `df` | memory and flash |
| `lscpu`, `nproc`, `cpufreq` | CPU info; `cpufreq [80\|160]` (saved in /etc/cpu.conf) |
| `dmesg`, `logger` | kernel log; `logger text` adds to it |
| `crashlog`, `watchdog` | last crashes; `watchdog [lowmem bytes]` |
| `devmem`, `memdump` | `devmem ADDR [8\|16\|32 [VALUE]]`, `memdump ADDR [LEN]` (root) |
| `sync`, `reboot`, `poweroff` | |
| `liftfetch` | system summary with the logo |
| `apps` | C++ programs built into the firmware |

### Users and permissions

`whoami`, `id`, `who`, `passwd [user] new`, `useradd user pass`, `userdel user`, `usermod -aG group user`, `groups [user]`, `groupadd`, `groupdel`, `su user pass`, `vncpasswd pass`.

### Network

| Command | Usage |
|---|---|
| `ifconfig`, `ip` | addresses |
| `wifi` | `wifi scan`, `wifi connect SSID [pass]`, `wifi status`, `wifi forget`, `wifi ap` |
| `ping`, `nslookup` | `ping [-c n] [-p port] host` (TCP connect time), `nslookup host` |
| `wget`, `curl` | `wget [-q] [-k] url [-O file\|-]`, `curl [-k] [-o file] url` |
| `httpd` | web server status |
| `ota` | `ota check`, `ota github`, `ota http://host/file.bin` |
| `mqtt` | `mqtt pub [-r] topic msg`, `mqtt sub topic...`, `mqtt config` |
| `ai` | `ai [-m model] [-e effort] question` (needs /etc/ai.conf) |

### Packages

`apt update`, `apt install name`, `apt remove name`, `apt list [--installed]`, `apt search word`, `apt show name`, `apt upgrade`.
`git clone owner/repo [dir] [-b branch] [-p path]`, `git pull [-f]`, `git status`, `git log`.

### Programs

`python file.py [args]`, `python -c 'code'`, `basic [file.bas]`.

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
devmem 0x60000318          # raw register access (root), see the README
```

The bus number in the i2c commands is optional (there is one bus). I2C uses SDA=GPIO4 (D2) and SCL=GPIO5 (D1); change them in `/etc/i2c.conf` with lines like `sda=D3` and `scl=D4` (read when the bus is first used, so reboot after a change).

A shell loop that blinks an LED on D1 and stops when a button on D3 is pressed:

```sh
gpio mode D3 pullup
while gpio read D3 > /dev/null; do gpio toggle D1 > /dev/null; sleep 0.5; done
```

### Python: `gpio` (also importable as `machine`)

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

### BASIC

`PINMODE p, m` (0 in, 1 out, 2 pull-up), `DWRITE p, v`, `DREAD(p)`, `AREAD`, `LED v`, `PWM p, duty[, hz]`, `TONE p, hz[, ms]`, `SERVO p, angle`. BASIC takes GPIO numbers (D1 is 5).

---

## 4. Python (lpy)

`python file.py [args]` or `python -c 'code'`. lpy compiles Python to bytecode and runs it as a job (`&`, Ctrl-C, `kill` work). `import x` loads built-in modules or `/lib/x.py` (put your own modules there).

### Language

- **Types:** `int` (32-bit), `float` (32-bit), `str` (UTF-8), `list`, `tuple`, `dict` (keeps insertion order), `set`, `frozenset`, `bool`, `None`, `range`. `str.encode()` / `.decode()` work on strings (there is no separate `bytes` type).
- **Statements:** `if/elif/else`, `while`, `for` (with `else`), `break`, `continue`, `pass`, `def`, `return`, `class`, `try/except/else/finally`, `raise`, `with`, `assert`, `del`, `global`, `nonlocal`, `import`, `from x import y`, `async def`, `await`, `yield`, `yield from`, `lambda`.
- **Expressions:** `a if c else b`, chained comparisons (`1 < x < 5`), `in`, `not in`, `is`, `is not`, `and`, `or`, `not`, `**`, `//`, `%`, bit operators, slices with steps (`s[::-1]`), list/dict/set comprehensions and generator expressions, starred unpacking (`a, *rest = xs`), `*args`, `**kwargs`, keyword-only arguments, default values.
- **Strings:** f-strings with format specs (`f"{x:03d}"`), `%` formatting, `.format()`, `\n \t \x41 \u00e9`, triple quotes, raw strings.
- **Classes:** inheritance, `super()`, `@property`, `@staticmethod`, `@classmethod`, decorators, dunder methods (`__init__ __str__ __repr__ __eq__ __lt__ __add__ __len__ __getitem__ __setitem__ __iter__ __next__ __contains__ __call__ __bool__ __enter__ __exit__`…), custom exceptions.
- **Not supported:** `match`, the walrus operator `:=`, `exec` / `eval`, `async for` / `async with`, multiple inheritance from built-in types. Recursion depth is 32.

### Built-in functions

`print input len str int float bool list tuple dict set frozenset range abs min max sum round pow divmod sorted reversed enumerate zip map filter any all ord chr hex oct bin repr type isinstance hasattr getattr setattr delattr callable iter next id hash format open exit super object property staticmethod classmethod Exception`, plus `sleep(s)`, `sleep_ms(ms)` and `ticks_ms()`.

`open(path, mode)` supports `r`, `w`, `a` with `read`, `readline`, `readlines`, `write`, `writelines`, iteration and `with`.

### Modules

| Module | Contents |
|---|---|
| `time` | `sleep`, `sleep_ms`, `time`, `ticks_ms`, `ticks_diff`, `monotonic`, `localtime`, `mktime`, `strftime` |
| `math` | `sqrt sin cos tan asin acos atan atan2 floor ceil trunc log log10 log2 exp fabs pow hypot degrees radians isnan isinf isclose gcd factorial fmod`, `pi e tau inf nan` |
| `random` | `random randint randrange uniform choice choices shuffle sample gauss getrandbits seed` |
| `os`, `os.path` | `system popen listdir getenv remove rename mkdir rmdir getcwd chdir stat uname`, `path.join exists isdir isfile basename dirname split splitext getsize` |
| `sys` | `argv exit platform version version_info maxsize implementation` |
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
| `gpio` / `machine` | see [GPIO](#python-gpio-also-importable-as-machine) |
| `/lib` | `heapq`, `bisect`, `functools` (`reduce partial lru_cache`), `itertools` |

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
| `PINMODE p,m` `DWRITE p,v` `LED v` `PWM p,d[,hz]` `TONE p,hz[,ms]` `SERVO p,a` | hardware |
| `SHELL "cmd"` or `SYSTEM "cmd"` | run a shell command; `SYSTEM` alone leaves BASIC |

### Functions

`ABS INT FIX SGN SQR SIN COS TAN ATN EXP LOG RND MIN MAX` (math; `RND(6)` is 1-6, `RND` 0-1), `LEN VAL ASC CHR$ STR$ LEFT$ RIGHT$ MID$ INSTR UCASE$ LCASE$ STRING$ SPACE$` (strings), `TIMER TIME$ DATE$` (time), `DREAD(p) AREAD` (pins).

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
| `/etc/services.conf` | `disabled=telnetd ftpd vncd` |
| `/etc/rc.local` | shell script run at boot |
| `/etc/crontab` | scheduled commands |
| `/etc/motd` | message after login |
| `/etc/cpu.conf` | `80` or `160` (written by `cpufreq`) |
| `/etc/watchdog.conf` | `lowmem=2500`: reboot when free memory stays below it |
| `/etc/ai.conf` | `key=`, `model=`, `effort=`, `max_tokens=` for `ai` |
| `/etc/mqtt.conf` | `host=`, `port=`, `user=`, `pass=` |
| `/etc/git.conf`, `/etc/apt/sources.list` | where git lite and apt download from |
| `/etc/ota.conf` | `repo=URL` to take `ota github` updates from another place |
| `/etc/vnc.conf` | VNC desktop settings |
| `/etc/i2c.conf` | `sda=` and `scl=` pins for I2C |
| `/etc/ssh/` | SSH host key |
