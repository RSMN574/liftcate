# liftcate 完整語法參考

liftcate 認得的所有東西都在這一頁：shell 語法、每個內建指令、GPIO 與硬體、Python、Lua 和 BASIC。
English: [REFERENCE.md](REFERENCE.md)

- [1. Shell（lsh）](#1-shelllsh)
- [2. 指令](#2-指令)
- [3. GPIO 與硬體](#3-gpio-與硬體)
- [4. Python（lpy）](#4-pythonlpy)
- [5. BASIC](#5-basic)
- [6. /etc 設定檔](#6-etc-設定檔)

---

## 1. Shell（lsh）

`lsh` 是精簡的 POSIX 風格 shell。序列埠、telnet、SSH、瀏覽器終端機（`/term`）和腳本用的都是同一個 shell。

### 指令、串接與管線

| 語法 | 意思 |
|---|---|
| `cmd arg1 arg2` | 執行指令 |
| `a ; b` 或換行 | 先執行 `a` 再執行 `b` |
| `a && b` | `a` 成功（結束碼 0）才執行 `b` |
| `a \|\| b` | `a` 失敗才執行 `b` |
| `a \| b \| c` | 管線：`a` 的輸出是 `b` 的輸入 |
| `cmd &` | 背景執行；`$!` 是它的 PID，可用 `jobs`、`fg`、`bg`、`kill` |
| `cmd > file` | 輸出寫入檔案 |
| `cmd >> file` | 附加到檔案後面 |
| `cmd < file` | 從檔案讀輸入 |
| `cmd 2> file`、`2>&1` | 接受此寫法；錯誤訊息和一般輸出走同一個地方 |
| `# 註解` | 到行尾都忽略 |

### 引號與展開

| 語法 | 意思 |
|---|---|
| `'文字'` | 原樣文字，不展開任何東西 |
| `"文字 $x"` | 會展開變數和 `$( )` |
| `\x` | 字元 x 本身 |
| `$NAME`、`${NAME}` | 變數 |
| `$1` … `$9` | 腳本或函式的參數，`$0` 是名稱 |
| `$#` | 參數個數 |
| `$@`、`$*` | 全部參數 |
| `$?` | 上一個指令的結束碼 |
| `$!` | 最後一個背景工作的 PID |
| `$$` | 這個 shell 的 PID |
| `$(cmd)` | 指令的輸出 |
| `$((運算式))` | 整數運算 |
| `*.txt`、`file?.log` | 檔名萬用字元 |

`$(( ))` 支援 `+ - * / %`、比較 `< <= > >= == !=`（結果 1 或 0）、`&& || !`、括號，變數可加或不加 `$`（`$((n + 1))`），也可用 `$1`、`$#`。

### 變數

```sh
name=world            # 等號兩邊不能有空格
echo "hello $name"
export PATH=/bin      # 接受 export；所有變數由 shell 的工作共用
unset name
env                   # 列出變數
read answer           # 從終端機讀一行到 $answer（沒給名稱就是 REPLY）
```

### 流程控制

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
# while、until、for 裡都能用 break 和 continue
```

### 函式

```sh
greet() {
  local who=$1           # 接受 local，但變數是全域的
  echo "hello $who ($# args)"
  return 3               # 函式的結束碼
}
greet Nick; echo $?      # 印出 hello Nick (1 args)，然後 3
add() { echo $(( $1 + $2 )); }
x=$(add 2 5)
```

函式在讀入腳本（或那一行）時定義，重開機前所有連線都能用。請當成一般指令呼叫（不要放在管線裡）。

### 別名

```sh
alias ll='ls -l'
alias                    # 列出
unalias ll               # 或 unalias -a
```

把別名、函式、變數寫進 `~/.profile`，每次登入都會執行。

### 條件判斷：`test` 和 `[ ]`

| 判斷 | 成立的條件 |
|---|---|
| `-e f`、`-f f`、`-d f`、`-s f` | 存在、是檔案、是資料夾、不是空檔 |
| `-z s`、`-n s` | 字串是空的、不是空的 |
| `a = b`、`a != b` | 字串相同／不同 |
| `a -eq b` `-ne` `-lt` `-le` `-gt` `-ge` | 整數比較 |
| `a < b`、`a > b` | 兩邊都是數字就比數字，否則比字串 |
| `! 判斷` | 反過來 |

### 腳本

```sh
#!/bin/sh                 # 第一行可寫可不寫
echo "args: $@"
```

用 `sh script.sh 參數`、`source script.sh`（或 `. script.sh`，在目前的 shell 裡執行）執行，放在 `/bin` 的腳本可以直接打名稱。開頭是 `#!/bin/python` 的檔案用 Python 執行，`#!/bin/basic` 用 BASIC。腳本和 Python 程式都是「工作」，可以放背景，`ps`、`top` 看得到。

有 `if`、`while`、`until`、`for` 的腳本會編譯成和 Python、BASIC 同一種位元組碼：流程控制在虛擬機上跑，每個指令再呼叫回 shell，所以指令、alias、函式、`read`、`sleep`、`top`、背景工作都和以前一樣。`NAME=$((運算式))` 和 `[ a 運算子 b ]`（數字、文字或 `$變數`）直接執行、不經過完整的指令解析，計數迴圈快約 4 倍。`export LSH_BYTECODE=0` 可改回逐行直譯。

### 按鍵

Tab 補完指令和檔名、上下鍵翻歷史（`history`）、Ctrl-C 停止、Ctrl-Z 暫停（`fg`、`bg`）、Ctrl-D 登出。

---

## 2. 指令

在板子上打 `help` 看簡短清單，或不加參數執行指令看用法。

### 檔案

| 指令 | 用法 |
|---|---|
| `ls` | `ls [-l] [-a] [路徑]` |
| `cd`、`pwd` | `cd [資料夾]`（只打 `cd` 回家目錄，`cd -` 回上一個） |
| `cat` | `cat [檔案...]` |
| `touch`、`mkdir`、`rmdir` | `touch f...`、`mkdir [-p] dir...`、`rmdir dir` |
| `rm` | `rm [-r] [-f] 路徑...` |
| `cp`、`mv` | `cp [-r] 來源... 目的`、`mv 來源... 目的` |
| `tree`、`find` | `tree [dir]`、`find [dir] [-name '*.py'] [-type f\|d]` |
| `du`、`df`、`stat` | `du [-s] [路徑]`、`df`、`stat 路徑` |
| `realpath`、`basename`、`dirname` | 路徑工具 |
| `mktemp` | `mktemp [-d]`：建立 `/tmp/tmp.XXXXXXXX` |
| `nano` | `nano 檔案`：全螢幕編輯器（0.13.0）。方向鍵、Home/End、PgUp/PgDn；`^S` 存檔、`^O` 另存、`^X` 離開、`^K` 剪下整行、`^U` 貼上、`^W` 搜尋、`^C` 目前位置、`^G` 說明。可以打 UTF-8 和中文。檔案上限 ESP8266 16 KB、其他板子 64 KB。ESP8266 的標準 4M／16M／2M／1M 韌體沒有（請用 4M-hw） |
| `edit`、`vi` | `edit 檔案`：行編輯器（輸入的行會加到後面，`:p` 顯示、`:d` 刪最後一行、`:wq` 存檔、`:q` 離開）；瀏覽器的 `/edit` 比較好用 |
| `tar` | `tar -cf out.tar 路徑...`、`tar -xf in.tar [-C dir]`、`tar -tf in.tar`（`-v` 列出檔名） |
| `backup`、`restore` | `backup [檔名.tar]` 備份 /etc /root /home /lib；`restore 檔名.tar` |
| `chmod`、`chown`、`chgrp` | `chmod [-R] 755\|u+x\|go-w 路徑...`、`chown [-R] 使用者[:群組] 路徑...` |
| `mount`、`umount`、`mkfs` | `mount` 顯示掛載；`mount /sd [CS腳位]` 掛載 SD 卡（root，見 [SD 卡](#sd-卡0130)）；`umount /sd`；`mkfs` 清除整個檔案系統（root） |
| `secret` | 加密資料夾 `/secret`，見 [加密的 /secret](#加密的-secret0130) |

### 文字

| 指令 | 用法 |
|---|---|
| `echo`、`printf` | `echo [-n] 文字`；`printf 格式 參數...`（`%s %d %x %f %c %%`、`\n \t \e`，參數多於格式時會重複套用） |
| `head`、`tail` | `head [-n N] [檔案]`、`tail [-n N] [檔案]` |
| `wc` | `wc [-l] [-w] [-c] [檔案]` |
| `grep` | `grep [-i -v -n -c -q -o -w -l -F] 正規表示式 [檔案...]`（Python 正規表示式語法，類似 `grep -E`） |
| `sed` | `sed [-n] [-i] [-e 腳本]... '腳本' [檔案]`，見下面 |
| `sort`、`uniq` | `sort [-r] [-n] [-u]`、`uniq [-c] [-d]` |
| `cut` | `cut -d , -f 1,3 [檔案]`、`cut -c 1-5 [檔案]` |
| `tr` | `tr [-d] 集合1 [集合2]`（可用 `a-z` 範圍） |
| `rev`、`tac`、`nl` | 每行反轉、行序反轉、加行號 |
| `tee` | `tee [-a] 檔案...` |
| `diff`、`cmp` | `diff f1 f2`（逐行比較）、`cmp f1 f2`（第一個不同的位元組） |
| `paste` | `paste [-d 分隔] f1 f2...`（把檔案並排成欄） |
| `shuf` | `shuf [-n N] [檔案]`（打亂順序） |
| `hexdump` | `hexdump [檔案]`（位移、十六進位與文字） |
| `base64` | `base64 [-d] [檔案]` |
| `md5sum`、`sha1sum`、`sha256sum` | 檔案或輸入的雜湊值 |
| `xargs` | `... \| xargs 指令` |
| `seq`、`yes` | `seq [起點 [間隔]] 終點`、`yes [文字]` |
| `expr` | `expr 3 + 4`、`expr length 字串` |

**sed 腳本。** 指令用 `;` 或換行分開，前面可以加位址：`N`（行號）、`$`（最後一行）、`/正規表示式/`，或範圍 `起,迄`；位址後加 `!` 表示反向。

| sed 指令 | 意思 |
|---|---|
| `s/規則/取代/旗標` | 取代；旗標 `g`（全部）、`N`（第 N 個）、`i`（不分大小寫）、`p`（有取代就印出）。取代文字裡 `&` 是整個符合的字，`\1`…`\9` 是群組 |
| `p`、`d`、`q`、`=` | 印出、刪除、結束、印行號 |
| `a 文字`、`i 文字`、`c 文字` | 在後面加一行、在前面插一行、換掉這一行 |
| `y/abc/xyz/` | 逐字元替換 |

```sh
sed 's/foo/bar/g' f.txt          # 全部取代
sed -n '2,4p' f.txt               # 印第 2 到 4 行
sed '/^#/d' /etc/crontab          # 去掉註解行
sed -i 's/^model=.*/model=x/' /etc/ai.conf   # 直接修改檔案
sed 's/([a-z]+) ([0-9]+)/\2=\1/'  # 群組用 ( )，同 sed -E
```

### Shell 與行程

| 指令 | 用法 |
|---|---|
| `sh`、`source`、`.` | 執行腳本（`source` 在目前的 shell） |
| `test`、`[`、`true`、`false` | 條件判斷 |
| `read`、`export`、`unset`、`env`、`printenv` | 變數 |
| `alias`、`unalias` | 別名 |
| `which`、`type` | 指令從哪裡來 |
| `history`、`clear`、`sleep`、`time`、`watch` | `sleep 1.5`、`time 指令`、`watch [-n 秒] 指令` |
| `exit`、`logout` | 離開 shell，或以結束碼結束腳本 |
| `ps`、`top` | `ps`、`top [-b] [-n 次數] [-d 秒]` |
| `jobs`、`fg`、`bg`、`wait` | 工作控制 |
| `kill`、`killall`、`pidof` | `kill [-9\|-STOP\|-CONT] pid...`、`killall 名稱` |
| `nohup` | `nohup 指令 &` 登出後繼續執行 |
| `service` | `service 名稱 start\|stop\|restart\|status\|enable\|disable`（telnetd、ftpd、sshd、httpd、vncd、crond、ntpd、svcd，以及 `/etc/services/` 裡自己的服務；自己的服務還有 `log`） |
| `crontab` | `crontab -l`、`crontab -e`（分 時 日 月 星期 指令；`@reboot @hourly @daily @weekly @monthly @yearly @every 秒數`） |
| `rules` | `rules` 顯示 `/etc/rules.conf` 與目前數值，`rules check` 只計算，`rules run` 也執行該跑的動作 |

### 系統

| 指令 | 用法 |
|---|---|
| `uname`、`hostname`、`uptime`、`date`、`cal` | `uname -a`、`hostname [名稱]`、`date [+%Y-%m-%d %H:%M]`、`cal [月 年]` |
| `free`、`meminfo`、`df` | 記憶體與 flash |
| `lscpu`、`nproc`、`cpufreq` | CPU 資訊；`cpufreq [80\|160]`（存在 /etc/cpu.conf） |
| `dmesg`、`logger` | 系統紀錄；`logger 文字` 加一筆 |
| `crashlog`、`watchdog` | 最近的當機紀錄；`watchdog [lowmem 位元組]` |
| `devmem`、`memdump` | `devmem 位址\|名稱 [8\|16\|32 [值]]`、`memdump 位址 [長度]`（root） |
| `regs`、`flashread` | `regs [名稱...]`、`flashread 偏移 [長度]`（root），見[底層](#底層) |
| `rtcmem`、`deepsleep` | `rtcmem read 格 [數量]`、`rtcmem write 格 值...`、`deepsleep 秒`（root） |
| `sync`、`reboot`、`poweroff` | |
| `liftfetch` | 系統摘要和 logo |
| `apps` | 編進韌體的 C++ 程式 |

### 使用者與權限

`whoami`、`id`、`who`、`passwd [使用者] 新密碼`、`useradd 使用者 密碼`、`userdel 使用者`、`usermod -aG 群組 使用者`、`groups [使用者]`、`groupadd`、`groupdel`、`su 使用者 密碼`、`vncpasswd 密碼`。

每個家目錄（`/home/<使用者>`）預設是私有的（`drwx------`），擁有者執行 `chmod 755 ~` 才會開放給別人看。

**多使用者限制**（`/etc/limits.conf`，root 不受限制；2 MB 版沒有這個功能）：

```
# 誰        工作數  記憶體(KB)  磁碟(KB)     0 或 - 表示不限制；越精確的那一行優先
*           4       24          512          root 以外的所有人
@users      6       24          1024         某個群組的成員
nick        8       32          2048         某一個使用者
```

- `jobs`：同時能跑幾個背景工作（`指令 &`、cron、服務）。超過時新工作會顯示 `job limit reached`。
- `mem`：一個工作最多佔用多少 heap。超過會被終止並顯示原因（結束碼 137）。數字就是 `ps` 顯示的工作記憶體。
- `disk`：`/home/<使用者>` 的大小上限。滿了以後在裡面開檔寫入會失敗，顯示 `Disk quota exceeded`（Python 丟出 `OSError`）。家目錄滿之前就開著的檔案還能繼續寫，超過上限。
- `ulimit -a` 看自己的限制；`ulimit -u 數量`、`ulimit -m KB` 只能把這個 shell 和它啟動的工作調得更嚴（調得比 `/etc/limits.conf` 寬只有 root 可以）。
- 記憶體限制目前只在模擬器測過，還沒在實體板子上測。
- `quota` 看家目錄用了多少；root 可以用 `quota 使用者` 和 `quota -a`。

### 網路

| 指令 | 用法 |
|---|---|
| `ifconfig`、`ip` | 位址 |
| `wifi` | `wifi scan`、`wifi connect SSID [密碼]`、`wifi status`、`wifi forget`、`wifi ap` |
| `ping`、`nslookup` | `ping [-c 次數] 主機` 送 ICMP echo（0.13.0；`-c 0` 一直送到 Ctrl-C）；`ping -p 埠 主機` 改成量 TCP 連線時間；`nslookup 主機` |
| `wget`、`curl` | `wget [-q] [-k] 網址 [-O 檔案\|-]`、`curl [-k] [-o 檔案] 網址` |
| `httpd` | 網頁伺服器狀態 |
| `ota` | `ota check`、`ota github`、`ota http://主機/檔案.bin` |
| `mqtt` | `mqtt pub [-r] 主題 訊息`、`mqtt sub 主題...`、`mqtt config` |
| `ai` | `ai [-m 模型] [-e effort] 問題`（需要 /etc/ai.conf） |

`ping`、`wifi scan`、`mqtt sub`、`ir recv`、`stepper wait` 會在自己的工作裡一小步一小步地跑（0.13.0）：等待的時候其他工作、shell 和網路照常運作，所以 `mqtt sub a/b &` 和 `ping -c 0 路由器 &` 可以同時跑。放在 `$(...)`、`&&` 或管線裡時還是會原地等。ESP32 板子上 `ping` 查主機名稱時仍會等 DNS 回覆。

### 套件

`apt update`、`apt install 名稱`、`apt remove 名稱`、`apt list [--installed]`、`apt search 關鍵字`、`apt show 名稱`、`apt upgrade`。
`git clone 擁有者/repo [資料夾] [-b 分支] [-p 路徑]`、`git pull [-f]`、`git status`、`git log`。

### 程式

`python 檔案.py [參數]`、`python -c '程式碼'`、`lua 檔案.lua [參數]`、`lua -e '程式碼'`、`basic [檔案.bas]`。

---

## 3. GPIO 與硬體

### 腳位

| GPIO | NodeMCU / D1 mini | 說明 |
|---|---|---|
| 16 | D0 | 不能 PWM、不能中斷；深度睡眠喚醒 |
| 5 | D1 | I2C SCL（預設） |
| 4 | D2 | I2C SDA（預設） |
| 0 | D3 | FLASH 按鈕；開機時必須是高電位 |
| 2 | D4 | 藍色 LED（低電位亮）；開機時必須是高電位 |
| 14 | D5 | |
| 12 | D6 | |
| 13 | D7 | |
| 15 | D8 | 開機時必須是低電位 |
| 3、1 | RX、TX | 序列埠主控台 |
| A0 | A0 | 類比輸入 0-1023（NodeMCU 約 0-3.2 V） |

GPIO 6-11 接著 flash 晶片，不能使用。需要腳位的地方都可以寫 `4`、`D2`、`GPIO4` 或 `LED`。

**其他板子（0.9.0）**：腳位用晶片的 GPIO 編號，也可以寫 `GPIO4`、`IO4`、`GP4`，`LED` 是板子上的 LED。接 flash 或 PSRAM 的腳不能用：ESP32 是 6-11、ESP32-S2/S3 是 26-32、ESP32-C3 是 12-17。I2C 預設用板子的 `SDA`／`SCL`（ESP32 是 21／22，Pico 是 4／5），`A0` 是板子的第一個類比腳（ESP32 GPIO 36，Pico GP26）。`regs` 列出各晶片自己的 GPIO 暫存器（ESP32 的 GPIO 區塊、Pico 的 SIO），`devmem`／`memdump` 只開放該晶片的 RAM、周邊與 flash 範圍。Pico 的 `deepsleep` 是等待後重開機，因為 RP2040 沒有計時喚醒的深度睡眠。`rtcmem` 的 64 格在每塊板子重開後都保留，但只有 ESP 晶片在深度睡眠後還保留。

### Shell

```sh
gpio                       # 所有腳位的模式與電位（同 gpio readall）
gpio mode D5 in            # in | out | pullup | opendrain
gpio write D1 1            # 需要時自動設成輸出
gpio toggle LED            # 反轉並印出新的電位
gpio read D5               # 印 0 或 1，高電位時結束碼是 0
gpio pwm D6 512            # 工作週期 0-1023
gpio pwm D6 512 1000       # 同時把 PWM 頻率設成 1000 Hz（100-40000，所有 PWM 腳共用）
adc                        # A0 數值 0-1023；adc -v 也顯示電壓
led on | off | toggle | blink 3
tone D7 440 500            # 440 Hz 方波 500 毫秒（不給毫秒就一直響，tone D7 off 停止）
servo D8 90                # 伺服馬達角度 0-180（最多 4 個）；servo D8 off 放開
i2cdetect -y 1             # 掃描 I2C，和 i2c-tools 一樣
i2cget -y 1 0x48 0x00      # 讀暫存器（加 w 讀 16 位元）
i2cset -y 1 0x3c 0x00 0xaf # 寫暫存器（可接多個值）
spi -c D8 0x9f 0 0 0       # HSPI 傳輸，印出讀回的位元組（-f 頻率、-m 0-3、-c none 不控制 CS）
```

邊緣、脈衝與移位暫存器：

```sh
gpio edge D3 falling       # 用中斷計數下降緣（rising | falling | both | none；D0 不行）
gpio count D3              # 到目前的次數；gpio count D3 -r 印出後歸零
gpio wait D3 falling 10    # 最多等 10 秒（也可等 high | low）；逾時結束碼 1
gpio pulse D5 1 500        # 下一個高電位脈衝多長（微秒，逾時 500 毫秒），例如 HC-SR04 的 echo
gpio shiftout D7 D5 0xA5   # data clock 值 [位元數 1-32] [lsb]，例如 74HC595
gpio shiftin D6 D5 8       # data clock [位元數] [lsb]，例如 74HC165
```

`gpio readall` 從 GPIO 暫存器讀實際方向，所以 Python、BASIC、Arduino 程式或 `devmem` 設的腳位也會正確顯示；模式後面的 `+r`、`+f`、`+b` 代表邊緣計數器開著。腳本裡的 `gpio wait` 像 `sleep` 一樣讓其他工作繼續跑；在 `$(...)` 或管線裡最多等 10 秒。

感測器與燈條（`LC_WITH_SENSORS`，所有版本都有）：

```sh
dht D2 22                  # DHT22/AM2302（DHT11 用 11）：temperature 23.4 C  humidity 51.0 %
ds18b20 D2                 # 這支 1-Wire 腳上的每顆 DS18B20：28-0316a2794bff  23.56 C
neopixel D2 255,0,0 #00ff00 off   # WS2812 燈條，每顆 LED 一個顏色
neopixel D2 -n 30 0,0,40   # 30 顆都用同一個顏色
```

DHT 需要 10k、DS18B20 需要 4.7k 上拉電阻到 3.3 V。`neopixel` 可用 GPIO 0-15（D0 不行），最多 256 顆；5 V 燈條的資料線通常要加電位轉換。

### 顯示器（0.13.0）

`LC_WITH_DISPLAY`：ESP32 各板、Pico W／2 W 和 ESP8266 的 4M-hw 韌體有。

```sh
display init ssd1306           # I2C 的 128x64 OLED，位址 0x3c（1.3 吋 OLED 用 sh1106）
display init ssd1306 0x3d 32   # 其他位址、128x32 面板
display init st7789 5 16 17    # SPI 彩色 LCD：CS DC [RST] [寬 高]（預設 240x240；135x240、172x320 也可以）
display text 0 0 "Hello" 2     # x y 文字 [大小 1-8] [顏色] [背景色]
display print "一行"           # 主控台：自動換行和捲動（也可以 echo hi | display print）
display pixel 10 10            # pixel X Y [顏色]
display line 0 0 127 63        # line X0 Y0 X1 Y1 [顏色]
display rect 0 0 40 20 fill    # rect X Y 寬 高 [顏色] [fill]
display clear | fill red | on | off | info | dump
```

`display init` 會把設定存到 `/etc/display.conf`，之後的指令（以及 Python、Lua、其他 shell）重開機後也找得到。每個畫圖指令都會立刻更新畫面。顏色：`white`、`black`、`red`、`green`、`blue`、`yellow`、`cyan`、`magenta`、`orange`、`gray`、`#rrggbb` 或數字（OLED 用 0 或 1）。`display dump` 把 OLED 畫面用文字印出來（每個字元代表 2x2 像素）。I2C 用 `/etc/i2c.conf` 的腳位（預設 SDA／SCL）；LCD 用板子的硬體 SPI 腳位。文字是 5x7 字型、6x8 格子，只有 ASCII，不能顯示中文。

### 紅外線遙控、步進馬達、旋轉編碼器（0.13.0）

`LC_WITH_IO2`：ESP32 各板、Pico W／2 W 和 ESP8266 的 4M-hw 韌體有。

```sh
ir recv D5 10                  # 最多等 10 秒收 NEC 遙控器按鍵：addr=0x00 cmd=0x45
ir listen D5; ir read          # 在背景解碼；讀最後一個按鍵（沒有就 exit 1）
ir send D2 0x00 0x45           # 送 NEC 碼（腳位接電晶體推紅外線 LED）
stepper init D1 D2 D5 D6       # 28BYJ-48 + ULN2003：四條線圈腳（半步）
stepper init D1 D2             # 或 STEP／DIR 驅動板（A4988、DRV8825）
stepper move 2048 500          # 相對步數，速度 步/秒（1-2000，預設 300）
stepper wait; stepper status   # 等到停；目前位置和剩餘步數
stepper stop | off             # 停止；off 會順便關掉線圈電流
stepper -m 1 ...               # 第二顆馬達
encoder init D5 D6             # 旋轉編碼器 A B（KY-040）：用中斷計數
encoder read | reset           # 第二個用 encoder -e 1 ...
```

腳本執行時馬達在背景走。雙核心的 ESP32 和 ESP32-S3 上，步進和紅外線解碼跑在 core 0、腳本跑在 core 1；其他板子在主迴圈裡跑，腳本很忙時馬達可能會有點不平順。

### SD 卡（0.13.0）

`LC_WITH_SD`：ESP32 各板和 Pico 2 W 有（ESP8266 和 Pico W 放不下）。

```sh
mount /sd                      # SD 卡接硬體 SPI 腳位，CS = 板子的 SS 腳
mount /sd 13                   # 用別的 CS 腳
ls /sd; cp log.csv /sd/; df    # /sd 底下的檔案就在卡上（FAT）
umount /sd
```

在 `/etc/fstab` 寫一行 `sd` 或 `sd 13`，開機時就會自動掛載。卡上的檔案不保留權限（`chmod`、擁有者）。

### 加密的 /secret（0.13.0）

`LC_WITH_SECRET`：ESP32 各板、Pico 2 W 和 ESP8266 的 4M-hw 韌體有（Pico W 沒有）。

```sh
secret init                    # /secret 裡的檔案用這顆晶片產生的金鑰加密
secret init 密碼               # 或再加一組密碼：每次開機後要先解鎖
secret unlock 密碼; secret lock
secret passwd 舊密碼 新密碼    # 改密碼（"" 代表沒有密碼）；所有檔案會重新加密
secret status
```

除了 `secret status` 之外都只有 root 能用；`/secret` 本身是 `drwx------ root`。檔案用 ChaCha20 加密（每個檔案有自己的隨機 nonce）；金鑰由隨機 salt、晶片 ID、flash ID 和密碼推導。沒有設密碼時，它保護的是檔案系統的複本（`backup` 的 tar 檔、在別塊板子上讀取的 flash 映像），但擋不住拿到這塊板子本身的人。設了密碼的話，`secret unlock` 之前檔案都是鎖住的。沒有完整性檢查（MAC），改密碼時每個檔案最多 32 KB。

### ESP32：BLE、觸控、雙核心（0.13.0）

```sh
ble scan 5                     # 掃描 5 秒的藍牙 LE 裝置：位址、RSSI、名稱（S3 16 MB 版，或自己編譯，見下方）
touchread 4                    # 電容觸控值（ESP32、S2、S3；ESP32 是摸到時數值變小）
```

`ble scan` 需要 `LC_WITH_BLE=1`，只有 ESP32-S3 16 MB 版（下一節）有開，其他韌體是關閉的：藍牙堆疊約 340 KB，和其他功能放不下。要用請自己替 ESP32-S3 或 C3 編譯，分割選 Huge APP（就不能 OTA 更新）；傳統 ESP32 的 IRAM 不夠。

### ESP32-S3 16 MB 版：連接其他裝置（尚未發佈）

只有 `esp32s3-16M` 韌體有（16 MB Flash、8 MB PSRAM，用 `tools/build-s3-16m.sh` 編譯）。

```sh
uart open 17 18 115200 8N1     # TX 腳、RX 腳、速度、格式，會記在 /etc/uart.conf。-u 2 是第二個埠
uart cmd AT+GMR                # 送出一行並印出回應（ESP8266 AT 韌體、STM32、GPS…）
uart send hello; uart recv 5   # 送出一行；印出 5 秒內收到的資料（-x：十六進位）
uart write \x01\x03\x00        # 原始位元組
uart bridge on 3001            # TCP 3001 = 第 1 埠、3002 = 第 2 埠，給 PuTTY 等工具用。沒有密碼！關閉：uart bridge off

usb type "hello\n"            # 在 S3 原生 USB 接上的電腦打字（美式鍵盤，只能打 ASCII）
usb key CTRL+ALT+T GUI+r F5    # 組合鍵；usb media play|next|prev|mute|volup|voldown
usb move 100 -20; usb click right; usb scroll -3     # 只有 root 能用

ws connect wss://host/path -m hello -n 1   # WebSocket 用戶端：送出並印出訊息（-n 幾則、-t 秒數、-k 不檢查憑證）
ws serve on 81 secret          # 伺服器在 ws://板子:81/?key=secret，之後開機自動啟動；關閉：ws serve off
ws send "給所有用戶端"; ws recv 10

espnow send all "hi"           # ESP-NOW：不用路由器，傳最多 250 位元組給一塊板子或全部
espnow recv 30                 # 印出位址、訊號、內容
espnow on 6                    # 頻道；兩塊板子要在同一個頻道（連上 WiFi 時就是路由器的頻道）
espnow peer aa:bb:cc:dd:ee:ff 通關密語   # 和那塊板子的訊息加密（對方也要設定）
```

| 指令 | 用法 |
|---|---|
| `arp`、`netstat` | 板子知道的主機與連線 |
| `nmap` | `nmap host [-p 22,80,1-1000]` 找開著的 TCP 埠，`nmap -sn` 找同網路的主機（ARP） |
| `traceroute`、`dig` | `traceroute [-m 躍點] host`、`dig 名稱 [A\|AAAA\|MX\|TXT\|NS\|CNAME\|SOA\|SRV\|PTR] [@伺服器]` |
| `nc` | `nc [-u] [-w 秒] host port [文字]`、`nc -l [-u] port` |
| `iperf` | `iperf -c host [-t 秒]`、`iperf -s`：測 TCP 速度，可和電腦上的 iperf 2 互測 |
| `wol` | `wol aa:bb:cc:dd:ee:ff` 喚醒電腦 |

Python：`uart.open(tx, rx, baud, fmt, port)`、`uart.write/read/any/close`，以及 MicroPython 的 `machine.UART(1, 115200, tx=17, rx=18)`；`espnow.send(mac, text)`、`espnow.recv()` 回傳 `(mac, text)` 或 `None`、`espnow.on/peer`；`ws.connect(url)`、`ws.send`、`ws.recv()`（一則訊息或 `None`）、`ws.close`，伺服器端是 `ws.broadcast(text)`、`ws.next()` 回傳 `(用戶端, text)`、`ws.clients()`；`usb.type/key/move/click/scroll/media/ready`。

```sh
ble scan 5                     # 附近裝置的位址、訊號、名稱和服務
ble services "Mi Band"         # 列出一個裝置（位址或名稱）的服務，再對其中一個特徵 read / write / notify
ble read aa:bb:cc:dd:ee:ff 2a19 -x;  ble write 裝置 UUID -x 01ff;  ble notify 裝置 2a37 30
ble serve on my-board          # 讓板子當藍牙裝置：給手機 App 用的序列服務（Nordic UART），之後開機也會自動開啟
ble send "23.5 C"; ble recv 30 # 和手機互傳文字。沒有配對、沒有密碼
ble add 181a 2a6e rn 21.5      # 自己的服務和特徵（r 讀、w 寫、n 通知），在 ble serve on 或重開機後生效
ble set 2a6e 22.0; ble get 2a6e

modbus read 192.168.1.50 0 10             # 用 TCP 讀 10 個保持暫存器；-t ir|co|di、-i 站號、-f s16|hex|u32|s32|f32、-w 低字組在前
modbus write 192.168.1.50 20 3.25 -f f32
uart open 17 18 9600 8E1 21               # RTU：先開序列埠；21 是 RS-485 收發器的 DE/RE 腳（由硬體控制）
modbus read uart1 -i 7 0 2
modbus serve tcp; modbus serve rtu 1 9    # 讓板子當設備（UART 1、站號 9）：hr、ir、co、di 各 0-255；關閉：modbus serve off
modbus set hr 0 215; modbus get co 0 8    # 板子自己伺服器的暫存器

coap get coap://host/path;  coap put coap://host/path 文字;  coap observe coap://host/path 60
coap serve on [埠] [ro]        # /var/名稱 的值（可讀、寫、觀察）、/sys/uptime free temp version、/.well-known/core
coap var lamp on; coap var lamp   # 在板子上設定（會通知觀察者）和讀取一個值

can open 4 5 500               # TX RX kbit/s，要接收發器（SN65HVD230、TJA1051）；-l 只聽，-t 自我測試（TX 直接接 RX）
can send 123#DEADBEEF 18DAF110#0201; can recv 10 -i 123; can status

audio pins 15 16 17            # I2S 擴大機（MAX98357A）或 DAC（PCM5102）的 BCLK LRC DIN
audio beep; audio tone 440:200 0:50 880:200; audio volume 60
audio play song.mp3 -b         # MP3 或 PCM WAV；-b 立刻返回，-o out.wav 改成寫入檔案
audio voice get; audio say 現在溫度25度   # 中文語音；語音檔（2.9 MB）是 Espressif 的，第一次要從他們的 esp-sr 下載
```

Python：`modbus.read(target, addr, count, type="hr", unit=1)` 回傳 list、`modbus.write(target, addr, 值或 list, ...)`、自己的伺服器用 `modbus.get/set(type, addr)`；`coap.get(url)`、`coap.put/post(url, text)`、`coap.var(name[, value])`；`can.open(tx, rx, 500)`、`can.send(id, [位元組])`、`can.recv()` 回傳 `(id, [位元組])` 或 `None`；`ble.serve(name)`、`ble.send(text)`、`ble.recv()` 回傳 `(特徵或 "uart", text)` 或 `None`、`ble.set/get(uuid)`；`audio.tone(hz, ms)`、`audio.play(file)`、`audio.say(text)`、`audio.busy()`、`audio.stop()`、`audio.volume(n)`。聲音在背景播放。

Modbus、沒有 DTLS 的 CoAP、藍牙序列服務都沒有密碼：請在信任的網路使用。

有 PSRAM 時，`range()` 和產生器做出的 list 上限從 2000 項變成 100000 項，`free` 會分開顯示晶片內 RAM 和 PSRAM。晶片內 RAM 低於 110 KB 時，小物件會改放 PSRAM，所以大程式執行時 WiFi 和 TLS 仍能運作。

#### 資料庫：SQLite

```sh
sqlite data.db "CREATE TABLE t(id INTEGER PRIMARY KEY, at TEXT, temp REAL)"
sqlite data.db "INSERT INTO t(at, temp) VALUES(datetime('now'), ?1)" 21.5     # SQL 後面的值會填入 ?1 ?2 ...，任何文字都安全
sqlite -header data.db "SELECT * FROM t WHERE temp > 20"      # 給其他程式用：-csv 或 -json
sqlite data.db .tables                # .schema 顯示建表語法
echo "SELECT count(*) FROM t;" | sqlite data.db
sqlite :memory: "SELECT json_extract('{\"a\":[1,2]}', '$.a[1]')"
```

SQLite 3.54.1，含 JSON 函式，資料庫可放內建 Flash 或 SD 卡。使用者只能開自己有權限的檔案，`ATTACH` 關閉。在內建 Flash 上，每次修改都會重抄檔案後段，所以多筆修改請包在一個 `BEGIN; ... COMMIT;` 裡，資料庫最好保持在幾百 KB 以內。寫入時斷電，會保留舊內容或新內容其中之一。

Python 用一般的模組：`import sqlite3; con = sqlite3.connect("data.db")`，支援 `execute`、`executemany`、`executescript`、`fetchone/fetchall`、`commit`、`rollback`、`row_factory = sqlite3.Row`。超過 32 位元的整數會變成文字，一個敘述最多跑 20 秒。

#### JavaScript 和 WebAssembly

```sh
js -e '[1,2,3].map(function(x) { return x * x })'
js app.js one two                     # args 是 ["one", "two"]
echo 'print(6 * 7)' | js              # -m KB：記憶體（1024）

wasm run app.wasm one two             # WASI 程式（C、C++、Rust、Zig、TinyGo...）
wasm call lib.wasm add 2 3            # 呼叫一個匯出的函式
wasm run -t 10 -m 512 unknown.wasm    # 最多 10 秒、512 KB
wasm info app.wasm                    # 看它匯入、匯出什麼
```

`js` 用 MicroQuickJS：ES5 加上部分新語法，固定為嚴格模式。可用 `print` / `console.log`、`sh("指令")`、`readFile`、`writeFile`、`appendFile`、`load`、`sleep(ms)`、`setTimeout`、`exit(n)`、`gpio.read(腳)`、`gpio.write(腳, 值)`、`gpio.mode(腳, "in|out|up|od")`、`gpio.adc(腳)`。

`wasm` 是沙箱：程式只能計算、輸出、讀輸入，沒有檔案也沒有網路。`-g` 允許用 GPIO，`-s` 允許以你的身分跑 shell 指令。記憶體預設 2048 KB，用 `-m` 調整。Rust 用 `--target wasm32-wasip1` 編譯。板子的函式在 `liftcate` 模組：`gpio_mode(腳, 0 輸入 | 1 輸出 | 2 上拉 | 3 開汲極)`、`gpio_write(腳, 值)`、`gpio_read(腳)`、`adc_read(腳)`、`delay(ms)`、`millis()`、`print(ptr, len)`、`sh(cmd, len, buf, size)`。一次只能跑一個；很長又沒有迴圈或呼叫的程式碼，可能以 "stack overflow" 結束。

這兩種程式都在第二個核心執行，shell 和服務照常運作。

#### 自動化：事件

`/etc/rules.conf` 除了 `let` 和 `when`，也能對事件反應。指令的 `$1` 是訊息，`$2` 是來源（請寫成 `"$1"`）：

```sh
when temp > 30 for 5m do gpio write 5 1            # 持續成立 5 分鐘才執行（s、m、h）
on gpio 4 falling pullup 50ms do ws send doorbell  # rising falling change；50ms：忽略接點彈跳
on time 07:30 weekdays do audio say 早安            # 或 mon,wed,sun / weekend
on mqtt home/+/set do sh /root/set.sh "$1" "$2"    # broker 設定在 /etc/mqtt.conf
on ws = lamp on do gpio write 5 1                  # 「= 文字」：只在訊息相同時執行
on ble do echo "$1" >> /root/phone.txt             # 還有 on espnow [MAC]、on uart1、on uart2、on coap 名稱
on hook door key s3cret do gpio write 5 1          # http://板子/hook/door?key=s3cret&d=訊息
```

`rules check` 顯示哪些行看得懂，`rules` 顯示各跑了幾次，`rules fire ws - "lamp on"` 可以試跑。指令以 root 執行。用了 `ws`、`ble`、`espnow` 或 `uart1` 的行會取走那些訊息，`ws recv` 和 Python 就收不到。沒有 `key` 的 hook 需要用 root 登入。

#### 多塊板子：`cluster`

```sh
cluster join my-long-key kitchen      # 每塊板子都要：同一把金鑰（至少 8 個字元）、各自的名稱
cluster nodes                         # 目前有誰；其他網段的板子用 cluster add IP
cluster run uptime                    # 在每塊板子執行；-n kitchen：只在一塊
cluster map "python /root/work.py {}" 1..100       # 每個項目一個工作，分給各板子，結果照順序
cluster push work.py                  # 把檔案複製到其他板子
```

Python：`import cluster; cluster.map("python /root/work.py {}", range(100))`、`cluster.run("uptime")`、`cluster.nodes()`。有板子斷線時，會由別塊重做該項目，所以同一項目可能執行兩次。**拿到金鑰的人可以在每塊板子上以 root 執行指令。** 請求有簽章，也無法重送，但內容沒有加密。使用 TCP 5691、UDP 5690。

### 底層

```sh
devmem 0x60000318          # 讀暫存器或 RAM（root）；devmem 位址 8|16|32 值 是寫入
devmem GPIO_IN             # 也可以用暫存器名稱
regs                       # 所有具名暫存器與目前的值（regs GPIO 只列 GPIO 相關）
memdump 0x3FFE8000 64      # RAM、IRAM 或對映 flash 的十六進位傾印
flashread 0 64             # 依偏移直接讀 flash 晶片（root），最多 4096 位元組
rtcmem write 0 123         # 64 格 RTC 記憶體（0-63），重開與深度睡眠後還在
rtcmem read 0 4
deepsleep 60               # 深度睡眠 60 秒（root）；D0 接 RST 才會醒來並重新開機
cpufreq 160                # 80 或 160 MHz
```

暫存器名稱：`GPIO_OUT`、`GPIO_OUT_W1TS`、`GPIO_OUT_W1TC`、`GPIO_ENABLE`（與 `_W1TS`、`_W1TC`）、`GPIO_IN`、`GPIO_STATUS`、`GPIO_STATUS_W1TC`、`GP16_OUT`、`GP16_ENABLE`、`GP16_IN`、`IOMUX_GPIO0`...`IOMUX_GPIO15`、`TIMER1_LOAD/COUNT/CTRL`、`TIMER2_LOAD/COUNT/CTRL`、`UART0_CLKDIV/STATUS/CONF0`、`UART1_CLKDIV/STATUS/CONF0`、`RTC_USER_MEM`。只能讀 RAM、IRAM、對映的 flash 與周邊暫存器，打錯位址也不會讓板子當機；寫入只限 RAM 與暫存器。

直接用暫存器開關 D1 的 LED：

```sh
devmem GPIO_ENABLE_W1TS 32 0x20   # 第 5 位元 = GPIO5 設為輸出
devmem GPIO_OUT_W1TS 32 0x20      # 高電位
devmem GPIO_OUT_W1TC 32 0x20      # 低電位
```

i2c 指令裡的匯流排編號可省略（只有一條）。I2C 預設 SDA=GPIO4（D2）、SCL=GPIO5（D1），可在 `/etc/i2c.conf` 寫 `sda=D3`、`scl=D4` 修改（第一次用到時讀取，改完請重開機）。

用 shell 迴圈讓 D1 的 LED 閃爍，按下 D3 的按鈕就停：

```sh
gpio mode D3 pullup
while gpio read D3 > /dev/null; do gpio toggle D1 > /dev/null; sleep 0.5; done
```

### Python：`gpio`

| 函式 | 意思 |
|---|---|
| `gpio.mode(pin, m)` | `gpio.OUT`、`gpio.IN`、`gpio.PULLUP`，或 `"out"`、`"in"`、`"pullup"`、`"opendrain"` |
| `gpio.write(pin, v)`、`gpio.read(pin)` | 數位輸出／輸入 |
| `gpio.toggle(pin)` | 反轉輸出，回傳新的電位 |
| `gpio.pwm(pin, duty[, freq])` | duty 0-1023 |
| `gpio.adc()` | A0，0-1023 |
| `gpio.led(on)` | 板上 LED |
| `gpio.tone(pin, hz[, ms])` | 方波；`hz` 為 0 停止 |
| `gpio.servo(pin, angle)` | 0-180；`None` 放開 |
| `gpio.pin("D2")` | 腳位名稱對應的 GPIO 編號（4） |
| `gpio.i2c_scan()` | 有回應的位址清單 |
| `gpio.i2c_read(addr, n[, reg])` | 讀 `n` 個位元組成 list（有給 `reg` 會先寫入暫存器編號） |
| `gpio.i2c_write(addr, data)` | `data` 可以是位元組 list、數字或字串 |
| `gpio.edge(pin, e)`、`gpio.count(pin[, reset])` | 邊緣計數器：`"rising"`、`"falling"`、`"both"`、`"none"` |
| `gpio.pulse_in(pin, level[, timeout_us])` | 脈衝長度（微秒），逾時回傳 -1（最多 1 秒） |
| `gpio.shift_out(data, clk, value[, bits, lsb])`、`gpio.shift_in(data, clk[, bits, lsb])` | 移位暫存器 |
| `gpio.is_output(pin)` | 從暫存器讀到的實際方向 |
| `gpio.dht(pin[, 11\|22])` | `(溫度, 濕度)` |
| `gpio.ds18b20(pin)` | 這支腳上每顆感測器的 `[(id, 溫度), ...]` |
| `gpio.neopixel(pin, colors)` | `colors` 是 `(r, g, b)` 的 list |
| `gpio.spi(data[, hz, mode, cs])` | 全雙工傳輸，回傳讀到的位元組；`cs` 給 `None` 表示自己控制 CS（預設 15） |
| `gpio.rtc_mem(slot[, v])` | RTC 記憶體 0-63 格 |
| `gpio.flash_read(offset, n)` | 讀 flash 晶片的位元組（root） |
| `gpio.deepsleep(ms)` | 深度睡眠（root）；醒來後重新開機 |
| `gpio.mem8/mem16/mem32(addr[, v])` | 暫存器讀寫（root） |
| `gpio.freq([hz])`、`gpio.ticks_cpu()`、`gpio.unique_id()`、`gpio.flash_id()`、`gpio.reset()` | 系統 |
| 常數 | `gpio.OUT`、`gpio.IN`、`gpio.PULLUP`、`gpio.HIGH`、`gpio.LOW`、`gpio.LED` |

腳位可以用數字或名稱：`gpio.write("D1", 1)`。腳位錯誤會丟出 `ValueError`，I2C 裝置沒回應會丟出 `OSError`。

```python
import gpio, time
# 讀 0x23 的 BH1750 光感測器
gpio.i2c_write(0x23, [0x10])          # 連續高解析度模式
time.sleep_ms(180)
hi, lo = gpio.i2c_read(0x23, 2)
print("lux", (hi << 8 | lo) / 1.2)
```

### Python：`display` 和新的 `gpio` 函式（0.13.0）

| 函式 | 說明 |
|---|---|
| `display.init("ssd1306"[, 位址])`、`display.init("st7789", cs, dc[, rst, 寬, 高])` | 設定顯示器（或沿用 `/etc/display.conf`） |
| `display.text(s, x, y[, 顏色][, 大小][, bg=])` | 文字，和 MicroPython 的 `framebuf` 一樣 |
| `display.pixel(x, y[, c])`、`display.line(x0, y0, x1, y1[, c])`、`display.rect(x, y, w, h[, c][, fill=True])` | 畫圖 |
| `display.clear([c])`、`display.fill(c)`、`display.print(s)`、`display.show()`、`display.power(on)` | 畫面 |
| `display.width()`、`display.height()`、`display.rgb(r, g, b)` | 尺寸；RGB565 顏色 |
| `gpio.ir_recv(pin)` | `None` 或 `(位址, 指令)`；第一次呼叫時開始接收 |
| `gpio.ir_send(pin, 位址, 指令)` | NEC 碼 |
| `gpio.stepper_init(m, [in1, in2, in3, in4])` 或 `[step, dir]` | 馬達 0 或 1 |
| `gpio.stepper_move(m, 步數[, 速度])`、`gpio.stepper_left(m)`、`gpio.stepper_stop(m[, off])` | 在背景走 |
| `gpio.encoder(a, b)`、`gpio.encoder(a)`、`gpio.encoder_reset(a)` | 啟動編碼器並讀計數 |
| `gpio.touch(pin)` | 觸控值（ESP32 各板）；不是觸控腳會丟 `ValueError` |

`from ssd1306 import SSD1306_I2C` 提供 MicroPython `ssd1306` 驅動的寫法（`fill`、`pixel`、`text`、`rect`、`fill_rect`、`hline`、`vline`、`line`、`show`、`poweroff`、`contrast`、`invert`），底下用 `display`。Lua 裡 `display` 是全域變數，函式相同（`display.text("hi", 0, 0)`）。

### Python：相容 MicroPython 的 `machine`、`neopixel`、`dht`、`ds18x20`

`/lib/machine.py` 等模組在 `gpio` 之上提供 MicroPython 常用的類別，大部分 ESP8266 的 MicroPython 範例可以直接跑：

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
    machine.poll()        # 執行有邊緣發生的腳位的 irq handler
    time.sleep_ms(20)
```

和 MicroPython 的差別：中斷在背景計數邊緣，Python 的 handler 要在呼叫 `machine.poll()` 或 `pin.poll_irq()` 時才執行；`pin.count()` 是邊緣次數。I2C 腳位由 `/etc/i2c.conf` 決定。位元組資料用整數 list。`machine.unique_id()` 是十六進位字串。以前 `machine` 是 `gpio` 的別名，那些函式請改用 `gpio`。

### BASIC

`PINMODE p, m`（0 輸入、1 輸出、2 上拉）、`DWRITE p, v`、`DREAD(p)`、`AREAD`、`LED v`、`PWM p, duty[, hz]`、`TONE p, hz[, ms]`、`SERVO p, 角度`、`EDGE p, k`（0 關、1 上升、2 下降、3 兩者）、`COUNT(p[, reset])`、`PULSE(p, level[, timeout_us])`、`SHIFTOUT data, clk, value[, bits, lsb]`、`SHIFTIN(data, clk[, bits, lsb])`、`NEOPIXEL p, r, g, b[, 顆數]`、`PEEK(位址)`、`POKE 位址, v`（root）、`RTCMEM slot, v`、`RTCMEM(slot)`、`DEEPSLEEP ms`。BASIC 用 GPIO 編號（D1 是 5）。

---

## 4. Python（lpy）

`python 檔案.py [參數]` 或 `python -c '程式碼'`。lpy 把 Python 編譯成位元組碼，以工作方式執行（`&`、Ctrl-C、`kill` 都能用）。`import x` 載入內建模組或 `/lib/x.py`（自己的模組放這裡）。

### 語言

- **型別：** `int`（32 位元）、`float`（32 位元）、`str`（UTF-8）、`list`、`tuple`、`dict`（保留加入順序）、`set`、`frozenset`、`bool`、`None`、`range`。字串可用 `.encode()`／`.decode()`（沒有獨立的 `bytes` 型別）。
- **敘述：** `if/elif/else`、`while`、`for`（可加 `else`）、`break`、`continue`、`pass`、`def`、`return`、`class`、`try/except/else/finally`（`return`、`break`、`continue` 也會先執行 `finally`）、`raise`、`raise X from Y`、`with`（任何有 `__enter__`／`__exit__` 的物件；檔案會自動關閉）、`assert`、`del`、`global`、`nonlocal`、`import`、`from x import y`、`async def`、`await`、`yield`、`yield from`、`lambda`、`match`／`case`。
- **match/case：** 常值、捕捉變數、`_`、點號值（`Color.RED`）、序列與 `*rest`、對應（`{"k": v, **rest}`）、類別樣式（`Point(x=0, y=y)`，位置參數依 `__match_args__` 或 dataclass 欄位）、`|`、`as`、`if` 守衛。
- **運算式：** `a if c else b`、連續比較（`1 < x < 5`）、`in`、`not in`、`is`、`is not`、`and`、`or`、`not`、`**`、`//`、`%`、位元運算、含間隔的切片（`s[::-1]`）、list/dict/set 推導式與產生器運算式、星號解包（`a, *rest = xs`）、星號展開（`[*a, *b]`、`{**d1, **d2}`）、海象運算子（`while (n := f()) > 0`）、tuple 鍵（`d[x, y]`）、`*args`、`**kwargs`、限關鍵字參數、預設值。
- **型別註解：** 參數、回傳值、變數的註解（`x: int = 0`、`def f(a: list[str]) -> dict[str, int]:`）都可以寫，執行時忽略；`typing`（`List`、`Optional`、`Any`…）和 `from __future__ import annotations` 可以匯入。
- **字串：** f-string 與格式（`f"{x:03d}"`、`f"{n:,}"`、`f"{x:.2e}"`）、`!r`／`!s`、自我說明的 `f"{x=}"`、`%` 格式化、`.format()`、`\n \t \x41 \u00e9`、三引號、raw 字串。
- **產生器：** 含 `yield` 的函式是惰性的：無限產生器、`next(g)`、`next(g, 預設值)`、`yield from`、產生器裡的 `return` 與 `try/finally`、用產生器寫 `__iter__`。`enumerate`、`zip`、`map`、`filter` 和 `itertools` 收到產生器時也保持惰性。
- **類別：** 繼承、`super()`、`@property` 與 `.setter`、`@staticmethod`、`@classmethod`、裝飾器、特殊方法（`__init__ __str__ __repr__ __eq__ __lt__ __add__ __len__ __getitem__ __setitem__ __iter__ __next__ __contains__ __call__ __bool__ __enter__ __exit__`…）、類別本體內可讀類別屬性、`type(x).__name__`。
- **例外：** 內建 `ValueError`、`KeyError`、`IndexError`、`TypeError`、`ZeroDivisionError`、`OSError`、`StopIteration` 等，含父類別關係（`except LookupError` 接得到 `KeyError`）、帶欄位的自訂例外、`e.args`、`str(e)`、`repr(e)`。
- **dataclasses：** `@dataclass`（`field(default=…, default_factory=…)`、`__post_init__`、自動產生 `__init__`、`__repr__`、`__eq__`）和 `asdict`。
- **enum：** `Enum`、`IntEnum`、`auto()`；`Color.RED.name`、`.value`、`Color(1)`、`Color["RED"]`、迭代與 `len(Color)`。
- **不支援：** 獨立的 `bytes`／`bytearray` 型別、`exec`／`eval`、`async for`／`async with`、從內建型別多重繼承。浮點數是 32 位元（約 7 位有效數字）。遞迴深度上限：ESP8266 為 64，其他板子 160。

### 內建函式

`print input len str int float bool list tuple dict set frozenset range abs min max sum round pow divmod sorted reversed enumerate zip map filter any all ord chr hex oct bin repr type isinstance hasattr getattr setattr delattr callable iter next id hash format open exit super object property staticmethod classmethod Exception`、`dict.fromkeys`、`str.casefold`，另外有 `sleep(秒)`、`sleep_ms(毫秒)`、`ticks_ms()`。

`open(路徑, 模式)` 支援 `r`、`w`、`a`，以及 `read`、`readline`、`readlines`、`write`、`writelines`、逐行迭代和 `with`。

### 模組

| 模組 | 內容 |
|---|---|
| `time` | `sleep`、`sleep_ms`、`time`、`ticks_ms`、`ticks_diff`、`monotonic`、`localtime`、`mktime`、`strftime` |
| `math` | `sqrt sin cos tan asin acos atan atan2 floor ceil trunc log log10 log2 exp fabs pow hypot degrees radians isnan isinf isclose gcd factorial fmod`、`pi e tau inf nan` |
| `random` | `random randint randrange uniform choice choices shuffle sample gauss getrandbits seed` |
| `os`、`os.path` | `system popen listdir getenv environ remove rename mkdir rmdir getcwd chdir stat uname`、`path.join exists isdir isfile basename dirname split splitext getsize` |
| `sys` | `argv exit platform version version_info maxsize implementation stdout stderr`（`.write`、`.flush`） |
| `json` | `dumps loads dump load` |
| `re` | `match search fullmatch findall sub split compile escape`、旗標 `I M`；群組、具名群組、`\d \w \s \b`、`* + ? {m,n}` 與非貪婪、`(?:...)` |
| `collections` | `Counter defaultdict OrderedDict deque namedtuple` |
| `string` | `ascii_letters ascii_lowercase ascii_uppercase digits hexdigits punctuation whitespace printable` |
| `base64` | `b64encode b64decode hexlify unhexlify` |
| `struct` | `pack unpack unpack_from calcsize`（`<>!=@ b B h H i I l L q Q f d s x ?`） |
| `requests` | `get post put delete`，回應有 `.status_code .text .json()` |
| `mqtt` | `connect publish subscribe check disconnect` |
| `asyncio` | `run sleep sleep_ms create_task gather wait_for Event Queue current_task` |
| `shelve` | `open(路徑)`：存在 flash 上的 dict |
| `gc` | `mem_free collect` |
| `gpio` | 見 [GPIO](#pythongpio) |
| `machine`、`neopixel`、`dht`、`ds18x20` | 相容 MicroPython 的硬體類別，見 [GPIO](#python相容-micropython-的-machineneopixeldhtds18x20) |
| `dataclasses` | `dataclass field asdict` |
| `typing`、`__future__` | 讓有型別註解的程式能執行；名稱只是佔位 |
| `/lib` | `heapq`、`bisect`、`functools`（`reduce partial lru_cache`）、`itertools`（`count cycle repeat chain accumulate islice takewhile dropwhile filterfalse starmap compress pairwise product permutations combinations zip_longest groupby`，全部惰性）、`enum`、`abc`（`ABC abstractmethod`）、`io`（`StringIO BytesIO`）、`datetime`（`datetime date timedelta`） |

2M 和 1M 版本為了省 flash 不內建 `/lib/enum.py`、`abc.py`、`io.py`、`datetime.py`：用 `apt install pystd` 安裝。

liftcate 內建的 `/lib` 檔案在韌體版本改變時會重寫，所以升級後會拿到新版。自己的模組請用別的名字。檔案系統小於 512 KB 時（4 MB 的 ESP32 板子、ESP8266 的 2M 和 1M 版本），這些模組會留在韌體裡：`import` 照常可用，但 `ls /lib` 不會列出。`/lib` 裡有同名檔案時會優先使用。

### Lua

`lua 檔案.lua [參數]`、`lua -e '程式碼'`，或 `.lua`／`#!/bin/lua` 腳本。liftcate 把 Lua 5.3 轉成 Python，在同一個 VM 上執行，所以 Lua 程式也是工作（`&`、Ctrl-C、`kill` 都能用）。錯誤訊息會標出 Lua 的行號：`lua: line 3: attempt to index a nil value (field 'x')`。ESP32、ESP32-S2、S3、C3 和 Pico 2 W 的韌體有 Lua；ESP8266 和 Pico W 放不下（約 55 KB），所以沒有。

- **語法：** `local`、閉包與可變參數（`...`、`select`）、多個回傳值、`if/elseif`、`while`、`repeat/until`、數字與泛型 `for`（`pairs`、`ipairs`、自訂迭代器）、`break`、`goto continue`、`and`/`or`/`not`、`..`、`#`、`//`、`^`、位元運算、長字串 `[[...]]`、`:` 方法呼叫
- **Table：** 建構式、`t.x`、`t[k]`、`t.x = nil`、`setmetatable` 搭配 `__index` 和 `__tostring`（足夠寫類別）
- **函式庫：** `print`、`type`、`tostring`、`tonumber`、`pairs`、`ipairs`、`next`、`select`、`unpack`、`error`、`assert`、`pcall`、`rawget`/`rawset`/`rawequal`/`rawlen`；`string`（`len sub upper lower rep reverse byte char format find match gmatch gsub`，Lua pattern 但不支援 `%b`、`%f`）、`table`（`insert remove concat sort unpack pack`）、`math`、`os`（`time clock date getenv remove rename execute exit`）、`io.write`、`io.read`、`io.open`、`io.lines`；另外有 `sleep(秒)` 和跟 Python 一樣的 `gpio`
- **不支援：** coroutine、`require`、`goto continue` 以外的 `goto`、`__index` 和 `__tostring` 以外的 metamethod（沒有運算子多載）、整數/浮點子型別（數字就是 lpy 的 32 位元整數和浮點數）。Table 是 Python 的 dict，所以 `#t` 從 1、2、3… 數到第一個空缺為止。

---

## 5. BASIC

`basic 檔案.bas` 執行程式；只打 `basic` 進入互動編輯。程式會編譯成和 Python 相同的位元組碼。

### 程式與編輯

每行以行號開頭（`10 PRINT "HI"`）；只打行號會刪掉那一行。沒有行號的檔案會自動編成 10、20、30…。一行可用 `:` 放多個敘述。互動指令：`RUN`、`LIST [a-b]`、`NEW`、`SAVE "名稱"`、`LOAD "名稱"`、`FILES`、`HELP`、`BYE`。其他輸入會立刻執行（`PRINT 2+2`）。

### 數值

數字變數（`A`、`COUNT`）、字串變數（`N$`）、陣列（`DIM A(10)`、`DIM M(3,3)`、`DIM N$(5)`；沒有 `DIM` 時是 0 到 10）。陣列從 0 開始。數字是 32 位元；`&HFF` 是十六進位。

運算子：`+ - * /`、`^`（次方）、`\`（整數除法）、`MOD`、`= <> < > <= >=`、`AND OR NOT`。真是 -1，假是 0。`+` 也可以接字串。

### 敘述

| 敘述 | 意思 |
|---|---|
| `PRINT a; b, c` 或 `? ...` | `;` 直接接、`,` 跳到下一個 14 欄區、結尾 `;` 不換行；`TAB(n)`、`SPC(n)` |
| `INPUT ["提示";] A, B$` | 讀入數值（逗號分隔） |
| `LET A = 1` 或 `A = 1` | 指定 |
| `IF 條件 THEN ... [ELSE ...]` | `THEN 100`／`ELSE 200` 跳到該行 |
| `GOTO n`、`GOSUB n`、`RETURN` | 跳行與副程式 |
| `FOR I = a TO b [STEP s]` … `NEXT [I]` | 計數迴圈 |
| `WHILE 條件` … `WEND` | 條件迴圈 |
| `DIM A(n[, m])` | 陣列 |
| `DATA 1, "x"`、`READ A, B$`、`RESTORE` | 程式內的資料 |
| `END`、`STOP` | 結束程式 |
| `REM 文字` 或 `' 文字` | 註解 |
| `CLS`、`SLEEP 秒`、`PAUSE 毫秒`、`RANDOMIZE [種子]` | 畫面與時間 |
| `PINMODE p,m` `DWRITE p,v` `LED v` `PWM p,d[,hz]` `TONE p,hz[,ms]` `SERVO p,a` `EDGE p,k` `SHIFTOUT d,c,v` `NEOPIXEL p,r,g,b[,n]` `POKE a,v` `RTCMEM s,v` `DEEPSLEEP ms` | 硬體 |
| `SHELL "指令"` 或 `SYSTEM "指令"` | 執行 shell 指令；只打 `SYSTEM` 離開 BASIC |

### 函式

`ABS INT FIX SGN SQR SIN COS TAN ATN EXP LOG RND MIN MAX`（數學；`RND(6)` 是 1-6，`RND` 是 0-1）、`LEN VAL ASC CHR$ STR$ LEFT$ RIGHT$ MID$ INSTR UCASE$ LCASE$ STRING$ SPACE$`（字串）、`TIMER TIME$ DATE$`（時間）、`DREAD(p) AREAD COUNT(p) PULSE(p,l) SHIFTIN(d,c) PEEK(a) RTCMEM(s)`（腳位與記憶體；不加括號的 `COUNT` 仍是一般變數）。

錯誤訊息會標出 BASIC 行號：`?division by zero in line 25`。

```basic
10 REM 讀 A0，數值太高時 D7（GPIO13）的蜂鳴器會響
20 T = AREAD / 10
30 PRINT "level"; T
40 IF T > 60 THEN TONE 13, 880, 200
50 PAUSE 1000
60 GOTO 20
```

---

## 6. /etc 設定檔

| 檔案 | 用途 |
|---|---|
| `/etc/wifi.conf` | SSID 和密碼各一行（`wifi connect` 會寫入） |
| `/etc/hostname`、`/etc/timezone` | 板子名稱；時區，例如 `CST-8` |
| `/etc/passwd`、`/etc/shadow`、`/etc/group`、`/etc/perms` | 使用者、密碼雜湊、群組、檔案權限 |
| `/etc/limits.conf` | 每個使用者的限制：`誰 工作數 記憶體(KB) 磁碟(KB)`，見[使用者與權限](#使用者與權限) |
| `/etc/services.conf` | `disabled=telnetd ftpd vncd` |
| `/etc/rc.local` | 開機時執行的 shell 腳本 |
| `/etc/crontab` | 排程指令；每次執行記在 `/var/log/cron.log` |
| `/etc/services/名稱.conf` | 自己的服務：`exec=`、`user=`、`restart=always\|on-failure\|no`、`delay=` 秒、`enabled=yes\|no`；輸出在 `/var/log/名稱.log`；1 分鐘內結束 5 次就放棄 |
| `/etc/rules.conf` | `interval 秒數`、`let 名稱[n] = 指令`（輸出的第 n 個數字）、`when A 運算子 B [and\|or ...] do 指令`；內建 `hour minute weekday uptime heap`；動作記在 `/var/log/rules.log` |
| `/etc/motd` | 登入後的訊息 |
| `/etc/cpu.conf` | `80` 或 `160`（`cpufreq` 寫入） |
| `/etc/watchdog.conf` | `lowmem=2500`：可用記憶體一直低於此值就重開機 |
| `/etc/ai.conf` | `ai` 用的 `key=`、`model=`、`effort=`、`max_tokens=` |
| `/etc/mqtt.conf` | `host=`、`port=`、`user=`、`pass=` |
| `/etc/git.conf`、`/etc/apt/sources.list` | git 精簡版和 apt 的下載來源 |
| `/etc/ota.conf` | `repo=網址`，讓 `ota github` 改從別處更新 |
| `/etc/vnc.conf` | VNC 桌面設定 |
| `/etc/i2c.conf` | I2C 的 `sda=`、`scl=` 腳位 |
| `/etc/display.conf` | `display init` 設定的顯示器 |
| `/etc/fstab` | `sd [CS腳位]`：開機時把 SD 卡掛到 `/sd` |
| `/etc/secret.conf` | `/secret` 的 salt 和金鑰檢查值（不含金鑰） |
| `/etc/ssh/` | SSH 主機金鑰 |
