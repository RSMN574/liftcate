<p align="center">
  <img src="docs/img/banner.svg" alt="liftcate：ESP8266 上的迷你類 Linux 系統" width="100%">
</p>

<p align="center">
  <a href="https://github.com/RSMN574/liftcate/actions/workflows/build.yml"><img src="https://github.com/RSMN574/liftcate/actions/workflows/build.yml/badge.svg" alt="build"></a>
  <a href="https://github.com/RSMN574/liftcate/releases/latest"><img src="https://img.shields.io/github/v/release/RSMN574/liftcate?color=39c5cf" alt="release"></a>
  <img src="https://img.shields.io/badge/platform-ESP8266%20%7C%20ESP32%20%7C%20Pico%20W-3fb950" alt="ESP8266 | ESP32 | Pico W">
  <img src="https://img.shields.io/badge/RAM-80%20KB-d2a8ff" alt="80 KB RAM">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-MIT-blue" alt="MIT license"></a>
</p>

<p align="center">
  <a href="README.md">English</a> · <b>繁體中文</b>
</p>

# liftcate

liftcate 是跑在 **ESP8266** 上的類 Linux 系統，0.9.0 起也能跑在 **ESP32、ESP32-S2、ESP32-S3、ESP32-C3、Raspberry Pi Pico W 和 Pico 2 W**。它有這些功能：

- 核心訊息（`dmesg`）與 `/proc`
- 根檔案系統（LittleFS）
- 多使用者登入，以及類 POSIX 的 shell（`lsh`）
- **多工**（背景工作、`ps`/`top`/`kill`、`cron`）
- 內建的**迷你 Python**（支援 class、closure、lambda、generator，以及 `json`、`re`、`collections` 等模組）
- **`apt` 套件管理**：`apt install cowsay`
- **SSH、scp、sftp、FTP** 傳檔
- **瀏覽器終端機與檔案管理**
- **VNC 圖形桌面**：用 VNC Viewer 連線，有視窗、終端機、系統監視器、檔案
- 用 C++ 寫的外掛程式
- 呼叫 **Claude AI** 的 `ai` 指令
- **OTA 無線更新**：`ota github` 一個指令就從 GitHub 更新到最新版
- **MQTT**：接 Home Assistant、Node-RED 等智慧家庭系統
- **150 多個 Linux 指令**：`grep` 正規表示式、`sed`、shell 函式與 `alias` 等
- **GPIO 與硬體**：`gpio readall` 讀真實暫存器、PWM、邊緣計數與 `gpio wait`、脈衝量測、移位暫存器、蜂鳴器 `tone`、伺服馬達 `servo`、I2C、SPI、DHT11/22、DS18B20、WS2812 NeoPixel；Python 有相容 MicroPython 的 `machine.Pin` 等類別
- **底層**：`devmem`（可用暫存器名稱）、`regs`、`memdump`、`flashread`、RTC 記憶體、深度睡眠、`cpufreq`
- 1、2、4、16 MB flash 各有對應的韌體

> 📖 **完整語法參考**：shell 語法、所有指令與選項、GPIO、Python、BASIC 都在 [docs/REFERENCE.zh-TW.md](docs/REFERENCE.zh-TW.md)（[English](docs/REFERENCE.md)）。

可以從 USB 序列埠、Telnet、SSH 或瀏覽器登入。

> 為什麼不是「真的」Linux？ESP8266 只有約 80 KB RAM，也沒有 MMU，Linux 核心放不進去。所以 liftcate 自己做了一套小型系統，用起來跟 Linux 很像。

<p align="center">
  <img src="docs/img/hero.svg" alt="登入並執行 liftfetch" width="720">
</p>

## 畫面

以下都是 liftcate 在 ESP8266 核心的主機模擬器上實際執行的畫面，所以晶片 ID、記憶體和 IP 會跟真的板子不同。

**背景工作與 `top`**：Python 無窮迴圈在背景跑，shell 一樣順暢。

<img src="docs/img/multitask.svg" alt="背景工作、top、迴圈與 kill" width="720">

**在晶片上跑 Python**：遞迴、list comprehension、dict、f-string、中文字串。

<img src="docs/img/python.svg" alt="執行 Python 程式" width="720">

**系統工具與 C++ 程式**

<img src="docs/img/system.svg" alt="ls、df、/proc/meminfo、apps" width="720">

**VNC 桌面**：用 VNC Viewer 連到板子，有終端機、系統監視器、檔案，視窗可以拖曳。

<img src="docs/img/vnc-desktop.png" alt="liftcate 的 VNC 桌面" width="720">

**瀏覽器終端機（`/term`）**：跟 telnet、SSH 一樣的 shell，用瀏覽器就能操作。

<img src="docs/img/web-term.png" alt="瀏覽器終端機執行 liftfetch 與 Python" width="720">

**檔案管理（`/files`）**：上傳、下載、預覽、刪除板子上的檔案。

<img src="docs/img/web-files.png" alt="瀏覽器檔案管理顯示 /etc" width="720">

<details>
<summary><b>所有內建指令（<code>help</code>）</b></summary>

<img src="docs/img/help.svg" alt="help 輸出" width="720">
</details>

## 架構

<img src="docs/img/architecture.svg" alt="liftcate 架構圖" width="760">

---

## 0.13.0 "willow"：顯示器、馬達、SD 卡、加密資料夾、nano

- **顯示器**：`display init ssd1306`（或 `sh1106`、`st7789` 彩色 LCD）、`display text 0 0 "Hi" 2`、`display print`、`pixel`／`line`／`rect`。Python 有 `display` 模組和 MicroPython 寫法的 `from ssd1306 import SSD1306_I2C`，Lua 也能用 `display`。
- **紅外線、步進馬達、編碼器**：`ir recv D5`／`ir send`（NEC 遙控器）、`stepper init D1 D2 D5 D6` + `stepper move 2048`（兩顆馬達在背景走）、`encoder init D5 D6`；Python 用 `gpio.ir_recv`、`gpio.stepper_move`、`gpio.encoder`。
- **SD 卡**：`mount /sd`，或在 `/etc/fstab` 寫 `sd` 開機自動掛載（ESP32 各板和 Pico 2 W；ESP8266 和 Pico W 放不下）。
- **加密的 `/secret`**：`secret init [密碼]` 之後放進 `/secret` 的檔案在 flash 上是加密的（ChaCha20，金鑰來自晶片 ID 和可選的密碼）。
- **`nano`**：終端機裡的全螢幕編輯器，有搜尋、剪下貼上，可以打中文。
- **ESP32**：`touchread`，雙核心的 ESP32／S3 把馬達和紅外線解碼放在 core 0。`ble scan` 的程式碼有，但藍牙堆疊約 340 KB，標準韌體放不下，要自己編譯（S3、C3 選 Huge APP 分割）。
- **Pico W** 的程式區只有 1 MB，沒有 SD 卡和 `/secret`；Pico 2 W 全部都有。
- **ESP8266 2 MB 版本**為了維持 OTA 更新，拿掉 `dht`／`ds18b20`／`neopixel`，`ping` 維持量 TCP 連線。
- **不會卡住的網路指令**：`ping` 改送真正的 ICMP；`ping`、`wifi scan`、`mqtt sub`、`ir recv`、`stepper wait` 等待時不再擋住其他工作。
- **ESP8266 新增 4M-hw 韌體**：ESP8266 的程式區只有 1 MB，標準版已經快滿，所以新功能放在另一個檔案 `liftcate-0.13.0-nodemcu-4M-hw.bin`：拿掉 VNC、FTP、git，換成顯示器、紅外線／步進／編碼器、nano、`/secret`。原本的 4M 檔案內容不變。
- 這些新硬體功能目前只在模擬器和編譯中測過，還沒接真的零件測試，歡迎回報。

## 0.12.0 "thicket"：Lua 與多使用者隔離

- **Lua 5.3**：`lua 檔案.lua`、`lua -e '程式碼'` 或 `#!/bin/lua` 腳本。Lua 會轉成 Python 在同一個 VM 上跑，支援 table、`__index`／`__tostring` metatable、閉包、可變參數、多個回傳值、Lua pattern 的 `string`、`table`、`math`、`os`、`io`、`pcall`／`error`，錯誤會標出 Lua 行號。沒有 coroutine 和 `require`。只在 ESP32、S2、S3、C3 和 Pico 2 W 上有；ESP8266 和 Pico W 放不下（約 55 KB）。
- **每個使用者的限制**：`/etc/limits.conf` 設定背景工作數、每個工作的記憶體、家目錄大小（`*`、`@群組` 或使用者，root 不受限）；超過時顯示 `job limit reached`、`Disk quota exceeded` 或砍掉工作（代碼 137）。`ulimit -a`、`quota` 查看。家目錄預設只有自己能讀（`drwx------`）。2 MB 版本沒有這個功能。記憶體限制目前只在模擬器測過。
- **修正**：韌體升級後 `/lib` 裡 liftcate 內建的檔案會更新（之前升級的板子會留著舊版）。

## 0.11.0 "fern"：更多標準 Python 3 寫法

- **照 Python 3 正規寫法寫的程式能直接跑**：`try/finally`（`return`、`break`、`continue` 也會先執行 `finally`）、任何有 `__enter__`／`__exit__` 的 `with`、`raise X from Y`、`match`／`case`（序列、對應、類別樣式、`|`、`as`、`if` 守衛）、海象運算子 `:=`、`[*a, *b]`／`{**d1, **d2}`、型別註解（`x: int = 0`、`def f(a: list[str]) -> dict:`）、`typing`、f-string 的 `!r`、`{x=}`、`{n:,}`、`{x:.2e}`。
- **惰性產生器**：無限產生器、`next(g, 預設值)`、產生器裡的 `return`；`zip`／`map`／`filter`／`enumerate` 收到產生器不會一次展開；`itertools` 改成產生器，多了 `islice`、`product`、`permutations`、`combinations`、`groupby` 等。
- **例外與類別**：內建例外類別含父類別（`except LookupError` 接得到 `KeyError`）、`e.args`、`repr(e)`；`@dataclass`（`field()`、`__post_init__`、`asdict`）、`Enum`／`IntEnum`／`auto()`、`abc`、`io.StringIO`、`datetime`、`@property` 的 setter、`dict.fromkeys`、`sys.stdout.write`、`os.environ`。遞迴上限 ESP8266 從 32 提高到 64，其他板子 160。
- 還不支援：獨立的 `bytes`／`bytearray`、`exec`／`eval`、`async for`／`async with`；浮點數是 32 位元。
- **韌體變小**：網頁終端機、檔案管理、編輯器網頁改存 gzip（省約 11 KB）。ESP32 系列關掉 C++ 例外（`build_opt.h`），每個 ESP32 韌體約小 200 KB，**ESP32-C3 補回 FTP、mDNS、Arduino IDE 網路上傳和 git**。
- **2 MB／1 MB ESP8266**：不內建 `/lib/enum.py`、`abc.py`、`io.py`、`datetime.py`，需要時 `apt install pystd`。

## 0.10.0 "harvest"：統一位元組碼、自訂服務、規則自動化

- **shell 腳本也跑統一位元組碼**：有 `if`／`while`／`until`／`for` 的腳本會編譯成和 Python、BASIC 一樣的位元組碼，在同一個虛擬機執行。指令、alias、函式、`read`、`sleep`、`top`、背景工作照舊。`i=$((i+1))` 和 `[ $i -lt 100 ]` 這類常見寫法直接執行、不經過完整的指令解析，計數迴圈在模擬器上快約 4 倍。要用舊的直譯器：`export LSH_BYTECODE=0`。
- Python 與 BASIC 的模組呼叫（`time.sleep`、`gpio.write`⋯）會記住查找結果，BASIC 測試程式在模擬器上從 87 ms 變成 6 ms。
- **自己的背景服務**：在 `/etc/services/名稱.conf` 寫
  ```
  exec = python /root/logger.py
  restart = on-failure     # always | on-failure | no
  delay = 5                # 幾秒後重開
  enabled = yes            # 開機自動啟動
  ```
  `service 名稱 start|stop|restart|status|enable|disable|log`。程式結束會自動重開，1 分鐘內結束 5 次就放棄（避免一直重開）；輸出寫到 `/var/log/名稱.log`。
- **規則自動化（不用寫程式）**：`/etc/rules.conf`
  ```
  let temp = dht 4                   # 指令輸出的第一個數字
  let hum[2] = dht 4                 # [2] 取第二個數字
  when temp > 30 do gpio write 5 1   # 溫度 > 30 開風扇（條件「變成成立」時執行一次）
  when temp < 28 do gpio write 5 0
  when hour >= 22 and heap > 8000 do led off
  ```
  每 5 秒檢查一次（`interval 秒數` 可改）。內建數值 `hour minute weekday uptime heap`。`rules` 顯示規則與目前數值，`rules check` 只計算不執行。執行紀錄在 `/var/log/rules.log`。
- **cron 加強**：支援 `@reboot @hourly @daily @weekly @monthly @yearly @every 秒數`；每次執行的時間、輸出、結束碼都記在 `/var/log/cron.log`。紀錄檔超過 16 KB 會換成 `.log.1`。
- **自動化回歸測試**：`test/run.py` 在電腦上模擬一塊 ESP8266（用 ESP8266 核心的 host 模擬），透過 telnet 跑 shell、Python、BASIC、服務、規則、cron 的測試，GitHub CI 每次推送都會跑。

## 0.9.0 "meadow"：支援更多板子

- 新增 **ESP32、ESP32-S2、ESP32-S3、ESP32-C3、Raspberry Pi Pico W、Pico 2 W** 的韌體，同一份原始碼透過 `lc_port.h`／`lc_port.cpp`／`lc_hwport.h` 這層硬體抽象編給每塊板子。
- `uname -a`、`lscpu`、`/proc/cpuinfo`、Python 的 `sys.platform` 會顯示實際的晶片；`ota github` 會挑這塊板子的韌體。
- 0.9.1 起 ESP32 系列也有 SSH、scp、sftp（加密改用晶片內建的 mbedTLS，有硬體 AES／SHA）；ESP32-C3 有 VNC（0.11.0 起 FTP、mDNS、Arduino IDE 網路上傳也都有）。
- 腳位用晶片的 GPIO 編號（`gpio write 2 1`，也可寫 `GP2`、`IO2`）；`D1` 這種名稱只有 ESP8266 有。
- Arduino Uno／Nano 只有 2 KB RAM，跑不動 liftcate，不支援。
- 新板子目前只在編譯階段驗證過，還沒在實體板子上跑過，有問題請回報。

## 0.8.0 "pulse"：更完整的 GPIO 與底層操作

- **GPIO**：`gpio readall` 從暫存器讀實際方向；`gpio edge 腳 rising|falling|both` 用中斷在背景計數、`gpio count`；`gpio wait 腳 falling 10` 等邊緣或電位時不會卡住其他工作；`gpio pulse` 量脈衝長度（超音波感測器）；`gpio shiftout`／`shiftin`（74HC595／74HC165）。
- **感測器與燈條**：`dht D2 22`（DHT11/22）、`ds18b20 D2`（同一支腳上的多顆 DS18B20）、`neopixel D2 -n 8 0,0,40`（WS2812）、`spi`（HSPI 傳輸）。
- **底層**：`devmem GPIO_IN` 可用暫存器名稱、`regs` 列出所有具名暫存器、`flashread` 直接讀 flash 晶片、`rtcmem` 讀寫 64 格重開後仍保留的 RTC 記憶體、`deepsleep 秒`（D0 接 RST 會自動醒來）。
- **Python**：新的 `gpio.edge/count/pulse_in/shift_out/shift_in/dht/ds18b20/neopixel/spi/rtc_mem/flash_read/deepsleep/is_output`；`/lib/machine.py` 提供相容 MicroPython 的 `Pin`、`Signal`、`PWM`、`ADC`、`I2C`、`SPI`、`RTC`、`mem32[...]`，還有 `neopixel`、`dht`、`ds18x20` 模組，大部分 ESP8266 MicroPython 範例可以直接跑。
- **BASIC**：`EDGE`、`COUNT()`、`PULSE()`、`SHIFTOUT`、`SHIFTIN()`、`NEOPIXEL`、`PEEK()`、`POKE`、`RTCMEM`、`DEEPSLEEP`。
- 2 MB 版為了繼續能 OTA，這版再拿掉 SSH 和 SPI（還有網頁終端機與 Telnet）。
- DHT、DS18B20、NeoPixel、SPI 與深度睡眠還沒在實體板子上測過，有問題請回報。

## 0.7.0 "bloom"：更多 Linux 指令與 GPIO

- **新指令**：`sed`（`s///g`、`-n`、`-i`、位址與範圍、`p d q = a i c y`）、`grep` 改用正規表示式（加 `-o -w -l -F`、多個檔案）、`tac`、`cmp`、`paste`、`shuf`、`sha256sum`、`realpath`、`mktemp`、`lscpu`；`printf` 支援 `\n \t`。
- **shell**：函式 `name() { ...; }`（`$1`、`$#`、`return`、`local`）、`alias`／`unalias`；修正 `$(( $1 + $2 ))` 算錯、腳本的結束碼沒傳回 `$?`。
- **GPIO**：`gpio` 或 `gpio readall` 顯示所有腳位、可以寫 `D1`、`LED` 這類名稱、`gpio toggle`、`gpio pwm 腳 值 頻率`、`tone`（蜂鳴器）、`servo`（伺服馬達，最多 4 個）、`i2cdetect`／`i2cget`／`i2cset`、`adc -v` 顯示電壓、`led toggle`。
- Python：`gpio.toggle`、`gpio.pwm(pin, duty, freq)`、`gpio.tone`、`gpio.servo`、`gpio.pin("D2")`、`gpio.i2c_scan/i2c_read/i2c_write`；BASIC：`PWM`、`TONE`、`SERVO`。
- `watch` 和 `led blink` 改成工作方式等待，不會像以前的 `top` 一樣讓板子當機。
- 2 MB 版為了能 OTA，拿掉 mDNS（`.local` 名稱）和 Arduino IDE 網路上傳；`ota github` 照常可用。

## 0.6.2：BASIC 跑在 Python 虛擬機上

- `RUN` 會把 BASIC 程式編譯成和 Python 一樣的位元組碼，在同一個虛擬機執行。這是「Python、BASIC、shell 共用一種位元組碼」的第一步。
- 迴圈比舊的直譯器快約 25%（在模擬器量測）；BASIC 程式也是一般工作，Ctrl-C、`&`、`ps`、`kill` 都能用。
- 錯誤訊息照樣標出 BASIC 行號，例如 `?division by zero in line 25`。

## 0.6.1 修正

- `top` 不會再讓板子當機（改成以工作方式定時刷新，不再在指令裡面跑網路）。
- Telnet、FTP、VNC 預設不開，省記憶體；要用時 `service 名稱 enable`。
- 更多文字從 RAM 搬到 flash，常駐記憶體比 0.6.0 少約 1.1 KB。
- **底層操作（root）**：`devmem 位址 [8|16|32 [值]]` 讀寫暫存器或記憶體，`memdump 位址 [長度]` 看十六進位內容。例如 `devmem 0x60000318` 讀所有腳位，`devmem 0x60000310 32 4` 再 `devmem 0x60000308 32 4` 點亮 GPIO2 的藍色 LED。
- Python：`machine.mem32[位址]` 讀、`machine.mem32[位址] = 值` 寫（也有 mem8、mem16，`gpio.mem32(位址[, 值])` 也可以），`machine.freq()`、`machine.unique_id()`、`machine.reset()`、`machine.deepsleep(ms)`、`gpio.ticks_cpu()`（CPU 週期數）、`gpio.flash_id()`、`gpio.flash_read(偏移, n)`。
- ESP8266 沒有記憶體保護，讀錯位址會直接重開機，所以只開放 RAM、周邊暫存器、DPORT、IRAM 和 flash（後兩者唯讀）。寫 RAM 仍可能讓系統當掉，建議只寫暫存器。

## 0.6.0 "canopy" 新功能

- **網頁版程式編輯器**：瀏覽器開 `http://板子IP/edit`，有語法顏色、行號、自動縮排，Ctrl-S 存檔、Ctrl-Enter 直接執行，輸出和 `input()` 就在下方。`.py`、`.sh`、`.bas` 都能跑。

  ![網頁編輯器](docs/img/web-editor.png)

- **BASIC**：`basic` 進入互動模式（`LIST`、`RUN`、`SAVE "名稱"`、`LOAD`、`BYE`），或 `basic game.bas` 直接跑。有 `INPUT`、`GOSUB`、`FOR/WHILE`、`DATA/READ`、`DIM`，以及 `LED`、`DWRITE`、`DREAD`、`AREAD` 控制腳位。
- **git 精簡版**：`git clone 擁有者/repo [-p 子資料夾]`、`git pull`、`git status`、`git log`，從 GitHub 拉檔案。自己改過的檔案會保留，`git pull -f` 才會蓋掉。不支援 push 和歷史紀錄。
- **Python 新模組**：`async def`／`await` 與 `asyncio`（`run`、`sleep`、`create_task`、`gather`、`wait_for`、`Event`、`Queue`），`struct`，`random.choices`／`gauss`，`binascii.hexlify`；`/lib` 內建 `heapq`、`bisect`、`functools`、`itertools`。
- **shelve（取代 swap 的做法）**：ESP8266 沒有 MMU，無法像 Linux 那樣把記憶體換到 flash。改用 `shelve.open('/root/data.db')`，資料存在 flash，RAM 只放索引（每個 key 8 bytes）。
- **權限**：`chmod`、`chown`、`chgrp`、`groups`、`groupadd`、`usermod -aG`，shell、SSH、FTP、網頁和 Python 都會檢查。
- **備份與還原**：`backup` 把 `/etc /root /home /lib` 打包成一個 tar 檔，`restore 檔案` 還原；另有 `tar cf/tf/xf`。
- **看門狗**：當機原因和堆疊會存進 RTC 記憶體，重開後寫到 `/var/log/crash.log`（`crashlog` 查看）；記憶體長時間太低時自動乾淨重開，所有服務會重新啟動（`watchdog` 查看狀態）。
- **top 與 meminfo**：`top` 即時更新，顯示每個行程用的記憶體；`meminfo` 看各服務佔多少。`service ftpd disable` 可以讓服務開機不啟動。

## 0.5.0 "forest" 新功能

- **VNC 圖形桌面**：任何 VNC Viewer 連 `板子IP:5900` 就能看到桌面，有圖示、工作列、時鐘，以及可以拖曳的終端機、系統監視器、檔案、關於視窗。

## 0.4.0 "orchard" 新功能

- **`ota github`**：自動依照板子的 flash 大小，從 GitHub 下載最新韌體更新，檔案都會保留。`ota check` 只檢查有沒有新版。
- **MQTT**：shell 的 `mqtt pub`／`mqtt sub` 指令，以及 Python 的 `mqtt` 模組。
- **省記憶體**：指令表和預設檔案搬到 flash，多出約 2 KB 的 RAM。

## 0.3.0 "grove" 新功能

- **Python 大幅擴充**：
  - 語法：`class`、繼承、`super()`、各種 dunder 方法、`@property`/`@staticmethod`/`@classmethod`、decorator、closure 與 `nonlocal`、`lambda`、generator（`yield`、`yield from`）、`*args`/`**kwargs`、set、星號解包、`try/finally`、自訂例外。
  - 模組：`json`、`re`、`collections`（`Counter`、`defaultdict`、`namedtuple`、`deque`）、`string`、`os.path`、`base64`、`gc`、`requests`。
  - 自己寫的模組放在 `/lib` 就能 `import`。
- **`apt` 套件管理**：`apt update`、`search`、`install`（自動裝相依套件）、`upgrade`、`remove`。套件庫在本專案的 `packages/` 資料夾。
- **SSH 伺服器**：互動式 shell、遠端執行指令、`scp`、`sftp`，加密用 curve25519、AES-CTR、HMAC-SHA256，主機金鑰是 ECDSA。
- **FTP 伺服器**：被動模式、port 21，FileZilla 或檔案總管都能連。
- **瀏覽器終端機與檔案管理**：`http://板子IP/term` 和 `/files`。
- **四種 flash 大小的韌體**：1、2、4、16 MB。

## 0.2.0 "sapling" 新功能

- **真正的多工**：用 `cmd &` 把工作丟到背景，前景工作可以按 `Ctrl-C` 中止、按 `Ctrl-Z` 暫停。
  - 工作控制：`jobs`、`fg`、`bg`、`wait`、`nohup`。
  - 行程管理：`ps`、`top`（看 CPU 使用率與 load average）、`kill`、`killall`、`pidof`。
  - 背景跑無窮迴圈時，shell 一樣順暢。
- **POSIX shell 語法**：
  - 流程控制：`if/elif/else/fi`、`while`、`until`、`for … in`、`break`、`continue`。
  - 展開：算術 `$(( ))`、指令替換 `$( )`、萬用字元 `*` `?`。
  - 腳本相關：`read`、`test`/`[ ]`、腳本參數 `$1 $# $@`、`$?`、`$$`、`$!`。
  - 其他：`&&`、`||`、`!`、`<` 輸入導向，以及 `~/.profile`、`PS1`。
  - 輸入：按 Tab 補完指令與檔名，`!!`、`!n` 重複執行歷史指令。
- **約 110 個指令**，新增的有：
  - 文字處理：`sort` `uniq` `cut` `tr` `rev` `tee` `nl` `diff` `xargs` `seq` `printf` `expr` `basename` `dirname`。
  - 編碼與雜湊：`base64` `md5sum` `sha1sum`。
  - 其他：`find` `du` `stat` `cal` `watch` `time`。
  - 網路：`ping` `curl` `crontab`。
  - `/proc`：`/proc/cpuinfo`、`meminfo`、`loadavg`、`<pid>/status` 等。
- **迷你 Python（lpy）**：`python app.py` 可以在背景跑，也能控制 GPIO。
- **C++ 程式**：寫成 `app_*.cpp` 編進韌體，就會變成新指令。
- **`ai` 指令**：從 shell 直接問 Claude，回答會即時串流顯示。
- **OTA 更新**：可以用指令從網址更新、從瀏覽器上傳，或用 Arduino IDE 透過網路更新。
- **網頁伺服器**：`/var/www` 裡的檔案會放到網路上。
- **HTTPS 會驗證憑證**：韌體內建 Google Trust Services 與 Let's Encrypt 的根憑證。
- **兩種韌體**：4 MB 完整版，以及給 ESP-01 這類 1 MB 板子用的精簡版。

## 1. 硬體與韌體檔

| Flash | 板子 | 韌體檔 | 檔案系統 | 內容 |
|---|---|---|---|---|
| **4 MB** | NodeMCU、Wemos D1 mini、大部分 ESP-12E/F | `firmware/liftcate-0.13.0-nodemcu-4M.bin` | 2 MB | Lua 和 0.13 的硬體新功能以外全部（要那些請用 4M-hw） |
| **4 MB 硬體版** | 同上 | `firmware/liftcate-0.13.0-nodemcu-4M-hw.bin` | 2 MB | 拿掉 VNC、FTP、git 精簡版，換成 `display`、`ir`／`stepper`／`encoder`、`nano`、`/secret`（沒有 Lua 和 SD 卡） |
| **16 MB** | Wemos D1 mini Pro | `firmware/liftcate-0.13.0-d1minipro-16M.bin` | 14 MB | Lua 和 0.13 的硬體新功能以外全部 |
| **2 MB** | ESP-WROOM-02、部分 ESP-12 模組 | `firmware/liftcate-0.13.0-generic-2M.bin` | 256 KB | 沒有 VNC、FTP、SSH、SPI、git 精簡版、自訂服務與規則（svcd）、mDNS（`.local` 名稱）、Arduino IDE 網路上傳、每個使用者的限制、`dht`／`ds18b20`／`neopixel`、ICMP `ping`（改量 TCP 連線）和內建的 `enum`／`abc`／`io`／`datetime` 模組（可 `apt install pystd`），`ota github` 更新才放得下（DOUT 模式） |
| **1 MB** | ESP-01 / ESP-01S、Sonoff 等 | `firmware/liftcate-0.13.0-lite-1M.bin` | 64 KB | 沒有 HTTPS／`ai`／mDNS，`enum`／`abc`／`io`／`datetime` 要 `apt install pystd`（DOUT 模式） |

**其他板子（0.9.0 新增）：**

| 板子 | 韌體檔 | 燒錄方式 | 檔案系統 | 少了什麼 |
|---|---|---|---|---|
| **ESP32**（DevKit、WROOM／WROVER，4 MB 以上） | `firmware/liftcate-0.13.0-esp32.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-S2**（4 MB 以上） | `firmware/liftcate-0.13.0-esp32s2.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-S3**（4 MB 以上） | `firmware/liftcate-0.13.0-esp32s3.bin` | `esptool write_flash 0x0` | 128 KB | |
| **ESP32-C3**（4 MB 以上） | `firmware/liftcate-0.13.0-esp32c3.bin` | `esptool write_flash 0x0` | 128 KB | |
| **Raspberry Pi Pico W** | `firmware/liftcate-0.13.0-picow.uf2` | 按住 BOOTSEL 插上 USB，把檔案拖進 RPI-RP2 磁碟 | 1 MB | Lua |
| **Raspberry Pi Pico 2 W** | `firmware/liftcate-0.13.0-pico2w.uf2` | 同 Pico W | 2 MB | |

- 檔名有 `-ota` 的是給 `ota github` 和 `/update` 網頁用的，不用手動燒。
- ESP32 的序列終端機在 UART0，也就是大部分開發板上的 USB 轉序列晶片。

- 不知道板子的 flash 多大？執行 `python -m esptool --port COM3 flash_id`，看 "Detected flash size"。
- 1 MB 精簡版因為空間不夠放兩份韌體，**不能用 OTA 更新**，只能接線燒錄。

## 2. 燒錄

### 方法 A：直接燒入編好的韌體（最快）

```powershell
pip install esptool
python -m esptool --port COM3 write_flash 0x0 firmware\liftcate-0.13.0-nodemcu-4M.bin
```

- `COM3` 換成你的序列埠，可以在「裝置管理員 → 連接埠 (COM 和 LPT)」查到。找不到的話，先裝 CH340 或 CP2102 驅動。
- 韌體也可以從 [Releases](https://github.com/RSMN574/liftcate/releases/latest) 下載。
- 從舊版升級時，檔案系統裡原本的檔案（密碼、WiFi 設定、腳本）都會保留。
- 已經在跑舊版的 2、4、16 MB 板子，可以用 `ota`、瀏覽器 `/update` 或 Arduino IDE 的網路連接埠升級（OTA 密碼 `liftcate`）。

### 方法 B：Arduino IDE

1. 在「偏好設定 → 額外的開發板管理員網址」加入 `https://arduino.esp8266.com/stable/package_esp8266com_index.json`。
2. 在開發板管理員安裝 **esp8266**（3.1.2 版已測試）。
3. 打開 `liftcate.ino`，資料夾名稱必須是 `liftcate`。
4. 選擇開發板與設定：
   - 4 MB 板子：開發板選 **NodeMCU 1.0**，Flash Size 選 **4MB (FS:2MB OTA:~1019KB)**，lwIP Variant 選 **v2 Lower Memory (no features)**。
   - 16 MB 板子：開發板選 **LOLIN(WEMOS) D1 mini Pro**，Flash Size 選 **16MB (FS:14MB OTA:~1019KB)**。
   - 2 MB 板子：開發板選 **Generic ESP8266 Module**，Flash Mode 選 **DOUT**，Flash Size 選 **2MB (FS:256KB OTA:~896KB)**，並在 `lc_config.h` 把 `LC_WITH_VNC`、`LC_WITH_FTPD`、`LC_WITH_MDNS`、`LC_WITH_OTA`、`LC_WITH_SSHD`、`LC_WITH_SPI`、`LC_WITH_SVC`、`LC_WITH_GIT`、`LC_WITH_PYLIB`、`LC_WITH_LIMITS`、`LC_WITH_SENSORS`、`LC_WITH_ICMP` 改成 0，韌體才小於 896 KB、之後能 OTA 更新。
   - 1 MB 板子（ESP-01）：開發板選 **Generic ESP8266 Module**，Flash Size 選 **1MB (FS:64KB OTA:~470KB)**，並把 `lc_config.h` 裡的 `LC_WITH_TLS`、`LC_WITH_MDNS`、`LC_WITH_PYLIB` 改成 0。
5. 上傳。

### 方法 C：PlatformIO

```bash
pio run -e nodemcuv2 -t upload     # 4 MB 完整版
pio run -e d1minipro16m -t upload  # 16 MB
pio run -e generic2m -t upload     # 2 MB
pio run -e lite1m -t upload        # 1 MB 精簡版
```

（`platformio.ini` 已設定好，不過我只用 Arduino 工具鏈實際編譯過。）

### 方法 D：ESP32 與 Pico W 自己編譯

- **ESP32**：開發板管理員網址加 `https://espressif.github.io/arduino-esp32/package_esp32_index.json`，安裝 **esp32 3.3.13**，Partition Scheme 選 **Minimal SPIFFS (1.9MB APP with OTA)**。資料夾裡的 `build_opt.h` 會在 ESP32 系列關掉 C++ 例外，韌體約小 200 KB（複製原始碼時請一起帶上）。
- **Pico W／Pico 2 W**：網址加 `https://github.com/earlephilhower/arduino-pico/releases/download/global/package_rp2040_index.json`，安裝 **Raspberry Pi Pico/RP2040/RP2350 6.5.0**，Pico W 的 Flash Size 選 **2MB (Sketch: 1MB, FS: 1MB)**，Pico 2 W 選 **4MB (Sketch: 2MB, FS: 2MB)**。

## 3. 第一次開機

1. 用序列埠終端機連線，鮑率 **115200**。
2. 登入：帳號 **root**，密碼 **liftcate**。
3. **立刻改密碼**：`passwd 你的新密碼`
4. 連上 WiFi：`wifi connect "我家WiFi" 密碼`。設定會存起來，之後開機自動連線。
   - 30 秒內連不上時，會自己開熱點 `liftcate-XXXXXX`（密碼 `liftcate`）。連上熱點後，裝置的 IP 是 `192.168.4.1`。
5. 從電腦登入，任選一種：
   - `ssh root@liftcate.local`（Windows 10 以上內建 ssh）
   - 瀏覽器開 `http://liftcate.local/term`
   - `telnet liftcate.local`（Telnet、FTP、VNC 預設關閉以節省記憶體，要用時先 `service telnetd enable` 再 `service telnetd start`）
   - 找不到 `liftcate.local` 時，改用板子的 IP（`ifconfig` 可以查）。

## 4. 多工

ESP8266 只有一個 CPU 核心，liftcate 用「合作式多工」：每個工作最多連續執行 15 毫秒，就把 CPU 交給下一個工作、終端機和網路服務。

```
root@liftcate:~# python blink.py &          # 丟到背景
[12]
root@liftcate:~# for i in 1 2 3; do echo bg $i; sleep 1; done &
root@liftcate:~# jobs
root@liftcate:~# top                         # 按 Ctrl-C 離開
root@liftcate:~# kill 12                     # 或 killall python
root@liftcate:~# python loop.py              # 前景執行
^Z                                           # Ctrl-Z 暫停
[15]+  Stopped                 python loop.py
root@liftcate:~# bg                          # 讓它在背景繼續跑
```

`/etc/rc.local` 會在開機時以背景工作執行。排程用 `crontab -e` 或直接編輯 `/etc/crontab`，支援三種寫法：
- 標準 5 欄位格式
- `@reboot`
- `@every 秒數`

## 5. Shell 腳本

```sh
# /bin/check  （存好後直接打 check 執行）
n=0
for f in /etc/*; do
  n=$((n + 1))
done
echo "/etc 有 $n 個檔案"
if [ $n -gt 5 ]; then echo 很多; else echo 很少; fi
echo -n "你的名字? "; read name
echo "哈囉 $name，今天是 $(date +%A)"
```

用 `edit 檔名` 編輯檔案，指令說明見 `help`。

## 6. 迷你 Python（lpy）

`python 檔案.py`、`python3`、`python -c '程式'` 都可以用。

- 程式會先編譯成位元組碼再執行，跟 shell 一樣能多工，也可以放到背景（`python app.py &`）。
- 開頭寫 `#!/bin/python` 的檔案放在 `/bin`，可以直接用檔名執行。
- 範例在 `/root/hello.py` 與 `/root/blink.py`。

```python
import gpio, time, os
gpio.mode(5, 'out')                      # D1
for i in range(10):
    gpio.write(5, i % 2)
    print(f'第 {i} 次，A0 = {gpio.adc()}')
    time.sleep(0.5)
temp = {'room': 24.5}
with open('/tmp/log.txt', 'a') as f:
    f.write(str(temp) + '\n')
print(os.popen('uptime').read())         # 執行 shell 指令並取得輸出
```

```python
import json, re
from collections import Counter

class Sensor:
    def __init__(self, name):
        self.name = name
        self.values = []
    def add(self, v):
        self.values.append(v)
        return self
    @property
    def avg(self):
        return sum(self.values) / len(self.values)

s = Sensor('room').add(24).add(26)
print(s.avg, json.dumps({'name': s.name, 'avg': s.avg}))
print(Counter('hello world').most_common(2))
print(re.findall(r'\d+', 'pin 4 and pin 12'))
squares = (x * x for x in range(5))       # generator
print(sorted(squares, key=lambda v: -v))
```

**支援的語法**：
- 型別：int、float（32 位元）、str（中文長度正確）、list、tuple、dict、set、None、bool。
- 運算：`+ - * / // % **`、位元運算、比較（可串接 `0 < x < 10`）、`and/or/not`、`in`、`x if c else y`、切片 `a[::2]`。
- 字串格式：f-string、`%` 與 `.format()`。
- 流程控制：`if/elif/else`、`while`、`for`、`break/continue`、`for…else`。
- 函式：`def`（預設值、關鍵字參數、`*args`、`**kwargs`、keyword-only）、`lambda`、closure、`global`、`nonlocal`、decorator、generator（`yield`、`yield from`）。
- 類別：`class`、繼承、`super()`、`__init__`、`__str__`、`__eq__`、`__len__`、`__iter__`、`__next__`、`__getitem__`、`__contains__`、`__bool__` 等、`@property`、`@staticmethod`、`@classmethod`。
- 其他：`try/except/else/finally/raise`、自訂例外、`assert`、`with`、`del`、`import`、list/dict/set comprehension、多重指定與星號解包 `a, *rest = xs`。

**內建函式**：
- 一般：`print input len str int float bool range abs min max sum sorted reversed enumerate zip list tuple dict ord chr round hex bin any all divmod pow repr type open exit`。
- 字串、list、dict 常用的方法都有。

**模組**：

| 模組 | 內容 |
|---|---|
| `time` | `sleep`、`sleep_ms`、`time`、`ticks_ms`、`localtime` |
| `math` | `sqrt`、`sin`、`cos`、`floor`、`pi` 等 |
| `random` | `randint`、`random`、`choice` |
| `os` | `system`、`popen`、`listdir`、`getenv`、`remove`、`mkdir`、`getcwd` |
| `sys` | `argv`、`exit`、`stdout.write` |
| `dataclasses`、`typing` | `dataclass`、`field`、`asdict`；型別註解用的名稱 |
| `/lib` | `heapq`、`bisect`、`functools`、`itertools`、`enum`、`abc`、`io`、`datetime` |
| `gpio` | `mode`、`write`、`read`、`toggle`、`adc`、`pwm`、`tone`、`servo`、`pin`、`i2c_scan`、`i2c_read`、`i2c_write`、`led` |
| `json` | `loads`、`dumps`（可縮排）、`load`、`dump` |
| `re` | `match`、`search`、`findall`、`sub`、`split`、`compile`、群組與具名群組、旗標 |
| `collections` | `Counter`、`defaultdict`、`namedtuple`、`deque`、`OrderedDict` |
| `string`、`os.path`、`base64`、`gc` | 常用函式 |
| `requests` | `get`、`post`、`put`、`delete`，回應有 `.status_code`、`.text`、`.json()` |

自己寫的模組放在 `/lib/名稱.py`，就能用 `import 名稱` 載入。

**0.11.0 起支援的標準 Python 3 寫法**：`match`／`case`、海象運算子 `:=`、型別註解、`@dataclass`、`Enum`、`raise … from`、`return`／`break` 也會執行的 `try/finally`、f-string 的 `!r` 和 `{x=}`、惰性產生器與 `itertools`、`[*a, *b]`／`{**d}`、`abc`、`io.StringIO`、`datetime`（2 MB／1 MB 板子先 `apt install pystd`）。完整清單見 [語法參考](docs/REFERENCE.zh-TW.md)。

**不支援**：獨立的 `bytes`／`bytearray` 型別、`exec`／`eval`、`async for`／`async with`、內建型別的多重繼承，以及上面以外的標準函式庫。遞迴上限 ESP8266 為 64 層，其他板子 160 層。

## 7. 套件管理（apt）

```sh
apt update                 # 下載套件清單
apt search json            # 搜尋
apt install todo           # 會自動一起裝相依的 pyutils
todo add "幫植物澆水"
apt list --installed
apt upgrade                # 更新已安裝的套件
apt remove todo
```

- 預設套件庫是本專案的 [`packages/`](packages) 資料夾，設定在 `/etc/apt/sources.list`。
- 目前有：`cowsay`、`fortune`、`greet`、`jsonpp`、`pyutils`、`sysinfo`、`todo`、`weather`。
- 套件就是一個文字檔：開頭是 `Package:`、`Version:`、`Description:`、`Depends:`，後面接 `=== /檔案路徑` 區塊。
- `apt install ./我的套件.pkg` 可以裝本機檔案。
- 想做自己的套件庫：把 `.pkg` 放進資料夾，執行 `python3 packages/mkindex.py`，再把網址加進 `sources.list`。歡迎發 pull request 分享套件。

## 8. SSH、scp、sftp、FTP

```sh
ssh root@liftcate.local                    # 互動式 shell
ssh root@liftcate.local 'df; free'         # 遠端執行指令
scp notes.txt root@liftcate.local:/root/   # 傳檔到板子
scp root@liftcate.local:/etc/motd .        # 從板子下載
sftp root@liftcate.local                   # get / put / ls / mkdir / rm / rename
ftp liftcate.local                         # 先 service ftpd enable; service ftpd start，也可以用 FileZilla（被動模式、port 21）
```

- 第一次開機時板子會產生 SSH 主機金鑰。`dmesg | grep sshd` 可以看到指紋，第一次連線時請核對。
- 帳號密碼跟序列埠登入一樣。
- SSH 和 FTP 一次各服務一個連線。
- Windows 可以用內建的 `ssh`/`scp`，或 WinSCP、FileZilla。

## 9. 瀏覽器終端機與檔案管理

開 `http://liftcate.local/`（或板子 IP），用板子上的帳號登入：

- `/term`：完整的 shell，手機上也有 Ctrl-C、Ctrl-Z、Tab、上一筆的按鈕。
- `/files`（限 root）：瀏覽、上傳、下載、預覽、刪除、建資料夾。
- `/var/www` 裡的檔案會放到 `http://板子IP/`：
  - 支援 HTML、CSS、JS、SVG、JPG、PNG、GIF、WebP、MP3、WAV、OGG、MP4、字型等，瀏覽器可以直接開網頁、看圖、聽音樂、看影片。
  - `.md` 會排版成網頁（標題、清單、表格、程式碼、連結、圖片），網址加 `?raw` 看原始文字。
  - 沒有 `index.html` 的資料夾會列出檔案清單。
  - 傳檔：`scp 圖片.png root@板子IP:/var/www/`（**IP 後面要加冒號和路徑**），或用 `/files` 頁面、sftp、FTP、`wget -O /var/www/cat.jpg 網址`。
  - `/files` 裡可以直接預覽圖片、音樂、影片、Markdown，`/var/www` 的檔案旁邊有「open」可以開網頁。

## 10. VNC 圖形桌面

1. 安裝 VNC Viewer（RealVNC Viewer、TightVNC、TigerVNC 都可以，macOS 內建「螢幕共享」也行）。
2. VNC 預設關閉，先用 root 執行一次 `service vncd enable; service vncd start`，再連線到 `板子IP:5900`（有些程式要寫成 `板子IP::5900`）。
3. 預設 VNC 密碼是 `liftcate`，請馬上用 root 執行 `vncpasswd 新密碼` 改掉（VNC 只用前 8 個字元）。

- 畫面 480×320，左邊有「Terminal」「Monitor」「Files」「About」圖示，下方是工作列和時鐘。
- 點一下圖示開視窗，拖曳標題列移動，按紅色 × 關閉。
- 終端機就是一般的 shell（以 `/etc/vnc.conf` 的 `user=` 登入，預設 root），可以打字、按 Ctrl-C，也能貼上電腦剪貼簿的文字。
- 板子沒有記憶體放整張畫面，所以畫面是一行一行邊畫邊送，只重送有變動的部分，並用 RRE 壓縮，整個畫面約 30 KB。
- 一次只能一個人連，`service vncd stop` 可以關掉。
- 連線需要約 15 KB 可用記憶體（用 `free` 查看）。不夠時 Viewer 會顯示訊息，可以先關掉不用的服務，例如 `service ftpd stop`。
- VNC 不加密，密碼機制也比較弱，只在自己的網路使用。

## 11. MQTT（智慧家庭）

把 broker 寫進 `/etc/mqtt.conf`（`host=`、`port=`、`user=`、`pass=`），或每次用 `-h -p -u -P` 指定。

```sh
mqtt pub home/room/temp 24.5            # 發佈（加 -r 會保留為最新值）
adc | mqtt pub home/room/light          # 把指令的輸出發佈出去
mqtt sub 'home/#'                       # 顯示收到的訊息，Ctrl-C 結束
mqtt sub home/led/set &                 # 也可以在背景聽
```

Python（每個程式一條連線，QoS 0）：

```python
import mqtt, gpio, time
mqtt.connect('192.168.0.10')            # 或 mqtt.connect(None) 使用 /etc/mqtt.conf
mqtt.subscribe('home/led/set')
while True:
    m = mqtt.check()                    # 有訊息回傳 (topic, 內容)，沒有就回傳 None，不會卡住
    if m:
        gpio.led(m[1] == 'on')
        mqtt.publish('home/led/state', m[1])
    time.sleep(0.1)
```

## 12. 用 C++ 寫程式

板子上沒辦法編譯 C++，所以 C++ 程式要和系統一起編譯進韌體。

1. 在 `liftcate.ino` 旁邊新增 `app_名稱.cpp`。
2. 寫好後重新編譯、燒錄，它就變成一個新指令。
3. 新指令可以用在管線、重新導向，也可以用 `&` 放到背景。

範例在 `app_hello.cpp` 和 `app_blink.cpp`：

```cpp
#include "lc_app.h"
LC_APP(hello, "print a greeting") {
  out.println("Hello, " + (argc > 1 ? argv[1] : s.user));
  return 0;                      // 結束碼 $?
}
```

需要等待時，請用 `lcSleep(毫秒)` 取代 `delay()`。這樣其他工作才能繼續執行，而且在使用者按 `Ctrl-C` 時會回傳 false。輸入 `apps` 可以列出編進去的 C++ 程式。

## 13. AI 指令（Claude）

1. 到 https://console.anthropic.com 申請 API key。
2. 用 root 登入後執行：`echo key=sk-ant-你的key > /etc/ai.conf`
3. 開始使用：

```
ai 用一句話解釋 ESP8266
ai -e high 幫我寫一個讀取 DHT11 的 Python 範例
dmesg | ai 這些開機訊息有沒有問題？
cat /tmp/log.txt | ai 幫我整理成表格
ai config                        # 查看目前設定
```

- **預設設定**：模型 `claude-opus-5-5`，思考程度 `low`，最多 2048 tokens。
  - 可以在 `/etc/ai.conf` 改 `model=`、`effort=`（low/medium/high/xhigh/max）、`max_tokens=`、`system=`。
  - 也可以用 `-m`、`-e`、`-t`、`-s` 參數臨時指定。
- **備援模型**：已開啟。如果 Claude 的安全機制拒答，會自動改用其他模型回答。
- **記憶體**：HTTPS 連線需要約 22 KB 空閒記憶體。不夠時，先用 `service httpd stop` 或 `service mdnsd stop` 釋放。
- **時間要正確**：憑證檢查需要正確的時間，連上 WiFi 後 ntpd 會自動校時。如果還是連不上，可以加 `-k` 跳過憑證檢查。
- **安全提醒**：`/etc/ai.conf` 裡的 key 其他使用者也讀得到，不要在共用的板子上放 key。

## 14. OTA 無線更新（2 MB 以上的板子）

| 方法 | 怎麼做 |
|---|---|
| GitHub | `ota check` 檢查新版，`ota github` 下載並安裝（自動選對 flash 大小的檔案） |
| 指令 | `ota http://192.168.1.10:8000/liftcate.bin`（也支援 https；用 `ota` 查看目前版本與剩餘空間） |
| 瀏覽器 | 開 `http://板子IP/update`，用 root 帳密登入後選擇 `.bin` 上傳 |
| Arduino IDE | 連接埠選網路上的 `liftcate`，密碼 `liftcate` |

`ota github` 讀的是本專案的 [`firmware/manifest.txt`](firmware/manifest.txt)。HTTPS 需要約 22 KB 連續記憶體，不夠時會暫停 sshd、ftpd。想改用自己 fork 的版本，在 `/etc/ota.conf` 寫 `repo=https://raw.githubusercontent.com/你的帳號/liftcate/main/firmware`。

從電腦提供韌體檔最簡單的方法是在韌體所在的資料夾執行 `python -m http.server 8000`。

## 15. 網頁伺服器

`httpd` 預設開啟，會把 `/var/www` 裡的檔案放到 `http://板子IP/`。不需要的話，可以用 `service httpd stop` 關掉來省記憶體。

## 16. 縮小體積與功能開關

`lc_config.h` 可以關掉不需要的功能：

| 開關 | 功能 | 約佔 flash |
|---|---|---|
| `LC_WITH_TLS` | HTTPS 與 `ai` | 110 KB |
| `LC_WITH_HTTPD` | 網頁伺服器、瀏覽器終端機、檔案管理 | 25 KB |
| `LC_WITH_SSHD` | SSH、scp、sftp | 25 KB |
| `LC_WITH_VNC` | VNC 桌面 | 15 KB |
| `LC_WITH_FTPD` | FTP | 8 KB |
| `LC_WITH_MDNS` | mDNS | 25 KB |
| `LC_WITH_OTA` | Arduino OTA | 15 KB |
| `LC_WITH_I2C` | I2C 指令與 Python I2C | 4 KB |
| `LC_WITH_SERVO` | `servo` | 2 KB |
| `LC_WITH_SENSORS` | `dht`、`ds18b20`、`neopixel` 與 Python 模組 | 6 KB |
| `LC_WITH_SPI` | `spi` 與 `gpio.spi` | 4 KB |
| `LC_WITH_GIT` | git 精簡版 | 8 KB |
| `LC_WITH_SVC` | svcd：自訂服務與規則 | 8 KB |
| `LC_WITH_PYLIB` | 內建 `/lib/enum.py`、`abc.py`、`io.py`、`datetime.py`（關掉後可 `apt install pystd`） | 6 KB |
| `LC_WITH_LIMITS` | 每個使用者的工作數、記憶體、家目錄配額（`/etc/limits.conf`、`ulimit`、`quota`） | 幾 KB |
| `LC_WITH_LUA` | `lua`（ESP8266 和 Pico W 預設關閉） | 55 KB |
| `LC_WITH_DISPLAY` | `display` 與 Python／Lua 的 `display`（ESP8266 只有 4M-hw 有） | 12 KB |
| `LC_WITH_IO2` | `ir`、`stepper`、`encoder`（ESP8266 只有 4M-hw 有） | 7 KB |
| `LC_WITH_NANO` | `nano`（ESP8266 只有 4M-hw 有） | 10 KB |
| `LC_WITH_SECRET` | 加密的 `/secret`（ESP8266 只有 4M-hw 有） | 7 KB |
| `LC_WITH_SD` | SD 卡 `/sd`（ESP8266 沒有） | 20 KB |
| `LC_WITH_BLE` | `ble scan`（ESP32-S3、C3）：預設關閉，藍牙堆疊和其他功能放不下；要用請自己編譯並選 Huge APP 分割（沒有 OTA）。傳統 ESP32 的 IRAM 放不下 | 340 KB |
| `LC_WITH_ICMP` | 真正的 ICMP `ping`（2 MB 版本關閉，改量 TCP 連線） | 2 KB |
| `LC_HW_BUILD` | ESP8266 4M-hw：關掉 VNC、FTP、git，打開上面四項（不含 SD） | |

0.2.0 也改用 lwIP 的低記憶體版本，又省了約 10 KB。

## 17. 檔案系統配置

```
/bin            自己寫的腳本與 Python 程式（可以直接用檔名執行）
/etc/passwd     使用者與密碼雜湊
/etc/rc.local   開機時在背景執行的腳本
/etc/crontab    排程
/etc/ai.conf    ai 指令設定
/etc/wifi.conf  WiFi 設定
/etc/timezone   時區（預設 CST-8，台灣時間）
/var/www        網頁伺服器的檔案
/proc           系統資訊（cpuinfo、meminfo、loadavg、<pid>/status……）
/root  /home/<user>  /tmp  /var/log
```

## 18. 安全注意事項

- 一定要改掉預設的 root 密碼。
- Telnet、FTP、HTTP（包含瀏覽器終端機）都不加密，只能在信任的區域網路上使用。能用 SSH／scp／sftp 就用它們，Telnet、FTP、VNC 預設關閉，其他不用的服務可以用 `service 名稱 disable` 關掉。
- 第一次 SSH 連線時，請用 `dmesg | grep sshd` 核對主機金鑰指紋。
- OTA 與熱點密碼寫在 `lc_net.cpp` 的 `AP_PASSWORD`，正式使用前請改掉再自己編譯。
- 網頁上傳韌體需要 root 帳密。

## 19. 原始碼結構

| 檔案 | 內容 |
|---|---|
| `lc_main.cpp` | 開機流程、主迴圈 |
| `lc_kernel.*` | 行程表、排程器、服務、dmesg |
| `lc_shell.*` | 終端機、登入、行編輯、指令解析與展開 |
| `lc_job.*` | 腳本直譯器（if/for/while、背景工作） |
| `lc_lpy.*` | 迷你 Python 編譯器與虛擬機（asyncio、struct、shelve） |
| `lc_basic.*` | BASIC 編輯器與編譯器（編成 Python 位元組碼） |
| `lc_hw.*` | GPIO、PWM、邊緣計數、tone、servo、I2C、SPI、DHT、DS18B20、NeoPixel、RTC 記憶體、深度睡眠（指令與 Python、BASIC 共用） |
| `lc_git.cpp` | git 精簡版 |
| `lc_perm.*`、`lc_cmds_perm.cpp` | 檔案權限、群組、`chmod`／`chown` |
| `lc_tar.cpp` | `tar`、`backup`、`restore` |
| `lc_wdog.cpp` | 當機紀錄與記憶體看門狗 |
| `lc_mem.*` | `devmem`、`memdump`、`regs`、`flashread`、Python `gpio.mem32` |
| `lc_cmds*.cpp` | 內建指令 |
| `lc_procfs.cpp` | `/proc` 與 `/dev` |
| `lc_cron.cpp` | crond |
| `lc_svc.*` | svcd：自訂服務與 /etc/rules.conf 規則 |
| `test/` | 模擬器回歸測試（`test/run.py`，CI 會跑） |
| `lc_net.*` | WiFi、telnetd、ntpd、mDNS、OTA、httpd、TLS |
| `lc_web.cpp` | 瀏覽器終端機、檔案管理、程式編輯器 |
| `lc_vnc.cpp`、`lc_font.h` | VNC 桌面與 7×12 字型 |
| `lc_ssh.cpp` | SSH 伺服器、scp、sftp |
| `lc_ftp.cpp` | FTP 伺服器 |
| `lc_mqtt.*` | MQTT 用戶端與 `mqtt` 指令 |
| `lc_apt.cpp`、`packages/` | 套件管理與套件庫 |
| `lc_ai.cpp` | `ai` 指令 |
| `lc_app.h`、`app_*.cpp` | C++ 程式介面與範例 |
| `lc_config.h` | 功能開關 |

## 版本

- 0.12.0 "thicket"：ESP32 系列和 Pico 2 W 可跑 Lua 5.3（轉成共用位元組碼）；`/etc/limits.conf` 設定每個使用者的背景工作數、記憶體、家目錄配額，加上 `ulimit`、`quota`；家目錄預設私有；升級後 `/lib` 內建檔案會更新
- 0.11.0 "fern"：更完整的標準 Python 3：`match`／`case`、`:=`、型別註解、`@dataclass`、`Enum`、`try/finally` 遇到 `return`／`break`、`raise … from`、內建例外類別、惰性產生器與 `itertools`、f-string `!r`／`{x=}`、`abc`、`io`、`datetime`；網頁改存 gzip；ESP32 韌體約小 200 KB（關掉 C++ 例外），ESP32-C3 補回 FTP、mDNS、Arduino IDE 上傳和 git；2 MB／1 MB 版用 `apt install pystd` 取得新的 `/lib` 模組
- 0.10.0 "harvest"：shell 腳本改跑統一位元組碼（計數迴圈快約 4 倍）；Python／BASIC 模組呼叫加快；`/etc/services/*.conf` 自訂服務（開機啟動、自動重開）；`/etc/rules.conf` 規則自動化；cron `@hourly` 等與 `/var/log/cron.log`；GitHub CI 跑模擬器回歸測試
- 0.9.1：ESP32、S2、S3、C3 支援 SSH、scp、sftp（加密改用 mbedTLS）；ESP32-C3 加回 VNC，改拿掉 FTP
- 0.9.0 "meadow"：支援 ESP32、ESP32-S2／S3／C3、Raspberry Pi Pico W、Pico 2 W；uname／lscpu／cpuinfo 顯示實際晶片；ota github 依板子挑韌體；CI 一次編出 10 種韌體
- 0.8.0 "pulse"：gpio 讀真實暫存器、邊緣計數、gpio wait、pulse、shiftout／shiftin；dht、ds18b20、neopixel、spi；regs、flashread、rtcmem、deepsleep；相容 MicroPython 的 machine、neopixel、dht、ds18x20；BASIC 硬體指令；2 MB 版拿掉 SSH 與 SPI
- 0.7.0 "bloom"：sed、grep 正規表示式、shell 函式與 alias、tac／cmp／paste／shuf／sha256sum／lscpu 等指令；gpio readall、腳位名稱、PWM 頻率、tone、servo、I2C 工具；完整語法參考文件；2 MB 版拿掉 mDNS 與 Arduino IDE 上傳以保留 OTA
- 0.6.2：BASIC 改為編譯成 Python 位元組碼，在同一個虛擬機執行（Python、BASIC、shell 共用位元組碼的第一步），快約 25%
- 0.6.1：devmem／memdump 與 Python machine.mem32 等底層操作；修正 top 當機；Telnet、FTP、VNC 預設關閉；更多字串搬到 flash 省 RAM
- 0.6.0 "canopy"：網頁程式編輯器、BASIC、git 精簡版、Python asyncio／struct／shelve 與 /lib 模組、chmod／chown／群組、tar／backup／restore、當機紀錄與看門狗、即時 top 與 meminfo、service enable/disable
- 0.5.1：記憶體不夠時 VNC 不再讓板子當機（需要約 15 KB 可用記憶體，不夠時 Viewer 會顯示原因），VNC 少用 1.5 KB RAM，太長的剪貼簿會略過；CPU 改跑 160 MHz（`cpufreq 80` 可省電）；Python 大字典查找快約 20 倍
- 0.5.0 "forest"：VNC 圖形桌面（視窗、終端機、系統監視器、檔案）
- 0.4.1：網頁伺服器支援 Markdown、資料夾清單、音樂影片預覽與更多檔案格式
- 0.4.0 "orchard"：MQTT、`ota github`、多出約 2 KB RAM
- 0.3.1：修正記憶體零碎時 SSH 連線會讓系統當機（Abort called）的問題
- 0.3.0 "grove"：Python class／generator／json／re、apt、SSH／scp／sftp、FTP、瀏覽器終端機與檔案管理、1／2／4／16 MB 韌體
- 0.2.0 "sapling"：多工、POSIX shell、Python、C++ 程式、AI、OTA、精簡版
- 0.1.0 "sprout"：第一版

## 授權

[MIT](LICENSE)

喜歡的話請幫忙按個 ⭐，讓更多人看到這個專案。
