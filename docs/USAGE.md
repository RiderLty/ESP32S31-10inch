# 使用手册（USAGE）

这份文档把这块 **ESP32-P4 + 10.1" 800×1280 串口屏** 的所有用法集中在一起：
从烧录、传图、推流、OBS、testufo 抓帧，到熄屏/唤醒、无人值守恢复和串口命令。

其他文档的分工：

| 文档 | 内容 |
|---|---|
| `README.md` | 硬件参数、显示驱动原理、内存布局、构建验证 |
| `docs/stream_protocol.md` | 二进制协议规范（给写接收端/固件的人看） |
| `tools/bridge/README.md` | p4bridge 的完整参数表和部署细节 |
| `tools/mac-testufo-streamer/README.md` | testufo 抓帧端（Node/Puppeteer） |
| **本文档** | **所有用法 + 现成命令，按任务查** |

---

## 目录

1. [两个串口，先分清](#1-两个串口先分清)
2. [首次上手（10 分钟）](#2-首次上手10-分钟)
3. [方式一：GIF / 单张图片上传再播放](#3-方式一gif--单张图片上传再播放)
4. [方式二：p4bridge 实时视频](#4-方式二p4bridge-实时视频)
5. [方式三：OBS 推流](#5-方式三obs-推流)
6. [方式四：testufo 网页抓帧](#6-方式四testufo-网页抓帧)
7. [熄屏 / 唤醒](#7-熄屏--唤醒)
8. [串口命令速查](#8-串口命令速查)
9. [无人值守与自动恢复](#9-无人值守与自动恢复)
10. [参数速查](#10-参数速查)
11. [排障表](#11-排障表)
12. [常见工作流](#12-常见工作流)

---

## 1. 两个串口，先分清

板子插上后会枚举出**两个** COM 口（Linux 是两个 `/dev/ttyACM*`），用途完全不同：

| 口 | Windows | Linux | VID:PID | 用途 |
|---|---|---|---|---|
| 高速 CDC | `COM58` | `303A:4001` 对应的 ttyACM | `303A:4001` | **传帧、发命令、收回复**（唯一的数据通道） |
| USB-Serial/JTAG | `COM36` | `303A:1001` 对应的 ttyACM | `303A:1001` | **烧录、看日志、复位** |

> COM 号不是固定的，换 USB 口或换电脑会变。用下面这条命令确认哪个是哪个：

```powershell
.\tools\bridge\dist\p4bridge-windows-amd64.exe -list-ports
```

```text
COM58            USB 303A:4001 USB 串行设备 (COM58)   <- P4 screen
COM36            USB 303A:1001 USB 串行设备 (COM36)
```

Linux：

```sh
ls -l /dev/serial/by-id/
# 建议加 udev 规则固定成 /dev/p4screen 和 /dev/p4-jtag，见 tools/bridge/README.md
```

**关键点**：两个口可以**同时**打开。数据只走 4001，日志只走 1001，互不干扰。

---

## 2. 首次上手（10 分钟）

### 2.1 编译烧录

```powershell
. 'C:\Espressif\tools\Microsoft.master.PowerShell_profile.ps1'
cd E:\Documents\Projects\ESP32S31-10inch
idf.py build
idf.py -p COM36 flash
```

烧完板子会自动重启，**默认进入待机黑屏**（不会再闪白底开机界面）。

### 2.2 确认板子活着

```powershell
python tools/p4_cmd.py wake -p COM58 --reply 1.0
```

正常输出：

```text
EVT wake
OK 10 0 frames=0 free=25165824
```

看到 `EVT wake` 就说明协议通道正常，屏幕此刻是亮的黑屏（背光已开、画面全黑）。

### 2.3 传一张图试试

```powershell
python tools/send_gif.py poster.png -p COM58 --still
```

屏幕会显示这张图。这就通了。

### 2.4 进入下一节

想让画面动起来，用 [方式二 p4bridge](#4-方式二p4bridge-实时视频)。

---

## 3. 方式一：GIF / 单张图片上传再播放

**原理**：上位机把 GIF 拆帧、转 JPEG、全部传进板子的 24MB PSRAM 帧池，再让板子
按每帧的 delay **本地播放**。播放不受 USB 抖动影响，适合循环动画、看板、GIF 表情。

### 3.1 GIF

```powershell
python tools/send_gif.py 动画.gif -p COM58
```

### 3.2 单张静态图

```powershell
python tools/send_gif.py poster.png -p COM58 --still
```

### 3.3 常用参数

| 参数 | 作用 |
|---|---|
| `-p COM58` | 协议串口 |
| `-q 5` | JPEG 质量（数字越小越好，默认 5） |
| `-r auto` | 自动判断横竖图并旋转（默认） |
| `-r 0/90/180/270` | 强制旋转 |
| `--still` | 只显示一帧并停住 |
| `--loops 3` | 循环 3 次后停（默认 0 = 无限循环） |
| `--append` | 不清空已有帧，往后追加 |
| `--watch 10` | 播放后继续收 10 秒板子日志（看 fps/解码耗时） |
| `--no-ack` | 不等逐帧确认，传得更快但出错不重发 |

### 3.4 实测性能

```text
20 帧 4.3 MB，上传 0.5 秒（6.9 MB/s），随后按 GIF 节奏播放
```

### 3.5 限制

- 帧池 **24 MB**，按 240KB/帧约 100 帧；更长的 GIF 会报 `frame pool full`
- 单帧必须缩放到 **800×1280**（`send_gif.py` 自动做）
- 不支持 progressive JPEG

---

## 4. 方式二：p4bridge 实时视频

**原理**：p4bridge 调 ffmpeg 解码任意输入 → 裁切/旋转/缩放 → 固定 30fps → MJPEG →
USB CDC → 板子流式播放（双缓冲、硬件 JPEG 解码）。

```
任意输入 → ffmpeg → JPEG → p4bridge（额度控制）→ USB CDC → P4 屏
```

### 4.1 文件

```powershell
cd E:\Documents\Projects\ESP32S31-10inch

.\tools\bridge\dist\p4bridge-windows-amd64.exe -i movie.mp4
```

### 4.2 循环 + 原速

```powershell
p4bridge -i movie.mp4 -loop -re
```

### 4.3 横屏素材转竖屏

```powershell
# 铺满（裁掉多余）
p4bridge -i wide.mp4 -rotate 90 -fit fill

# 加黑边（不裁内容）
p4bridge -i wide.mp4 -rotate 90 -fit pad
```

### 4.4 桌面采集（实时）

```powershell
# Windows 全屏
p4bridge -f gdigrab -i desktop -iargs "-framerate 30" -fit fill

# Linux X11
p4bridge -f x11grab -i :0.0 -iargs "-framerate 30"
```

### 4.5 摄像头

```powershell
# Windows
p4bridge -f dshow -i "video=USB Camera"
# Linux
p4bridge -f v4l2 -i /dev/video0
```

### 4.6 网络输入

```powershell
p4bridge -i rtsp://user:pass@192.168.3.50:554/stream1
p4bridge -i "srt://0.0.0.0:9000?mode=listener"
p4bridge -i "udp://0.0.0.0:5000"
```

### 4.7 参数速查

| 参数 | 默认 | 说明 |
|---|---|---|
| `-i` | — | 输入：文件、URL、设备名 |
| `-f` | — | 设备输入格式：`dshow`/`v4l2`/`gdigrab`/`x11grab` |
| `-iargs` | — | 额外的 ffmpeg 输入参数 |
| `-rotate` | 0 | 顺时针 0/90/180/270 |
| `-fit` | pad | `pad` 黑边 / `fill` 铺满 / `stretch` 拉伸 |
| `-crop` | — | 先裁切，`w:h:x:y` |
| `-q` | 5 | JPEG 质量，2 最好 … 31 最差 |
| `-fps` | 30 | 输出帧率 |
| `-mode` | auto | `live` 丢旧帧不阻塞 / `file` 不丢帧 |
| `-prebuffer` | 30 | 开播前攒多少帧 |
| `-queue` | 60 | 主机侧队列长度 |
| `-port` | 自动 | 串口，默认按 `303A:4001` 找 |
| `-stats` | 5s | 统计输出间隔 |
| `-dry-run` | — | 只打印 ffmpeg 命令 |

### 4.8 正常日志

```text
board ready: 64 slots x 384 KB, prebuffer 30 frames
in 30.0 fps | sent 30.0 fps 5.63 MB/s avg 183 KB | queue 0 dropped 0 toobig 0 | board: fps=30.0 buffered=63 underruns=0
```

看 `board:` 后面的 `fps` 和 `underruns`，`fps=30.0 underruns=0` 就是健康。

---

## 5. 方式三：OBS 推流

有两条路，按 OBS 和板子是否同机来选。

### 5.1 路径 A：OBS → RTMP → p4bridge（跨机器，推荐）

p4bridge 自己当 RTMP 服务器。

**第 1 步：先停掉占用 COM58 的旧进程**

```powershell
Get-CimInstance Win32_Process |
  Where-Object { $_.Name -match 'p4bridge' -or ($_.Name -eq 'node.exe' -and $_.CommandLine -match 'stream\.js') } |
  ForEach-Object { taskkill /PID $_.ProcessId /T /F }
```

**第 2 步：启动 RTMP 监听**

```powershell
cd E:\Documents\Projects\ESP32S31-10inch

.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -i 'rtmp://0.0.0.0:1935/live/screen' `
  -iargs '-listen 1' `
  -fit fill `
  -q 5 `
  -stats 3s
```

看到 `input "rtmp://0.0.0.0:1935/live/screen" (live mode)` 就是在等 OBS。

**第 3 步：配置 OBS**

设置 → 直播：

| 项 | 值 |
|---|---|
| 服务 | 自定义 |
| 服务器 | `rtmp://<p4bridge 那台机器的 IP>:1935/live` |
| 串流密钥 | `screen` |

例如这台机器是 `192.168.3.128`，服务器就填 `rtmp://192.168.3.128:1935/live`。

设置 → 输出（直播，编码器 x264）：

| 项 | 建议 |
|---|---|
| 码率 | 3000–6000 Kbps |
| 关键帧间隔 | 1–2 秒 |
| 分辨率 | 尽量接近 800×1280，减少转码 |

设置 → 视频：输出（缩放）分辨率直接设成 `800x1280` 或 `720x1280` 最省事。

**第 4 步：点「开始直播」**

p4bridge 应出现：

```text
in 30.0 fps | sent 30.0 fps 5.6 MB/s avg 183 KB | queue 0 dropped 0 | board: fps=30.0 buffered=63 underruns=0
```

OBS 停止推流后，p4bridge 会在 2 秒后重新监听；板子画面停在最后一帧。

**方向**：OBS 输出横屏时加 `-rotate 90`；OBS 输出已经是竖屏就不要加。

### 5.2 路径 B：OBS 虚拟摄像头 → p4bridge（同机，最简单）

OBS 点「启动虚拟摄像头」，然后：

```powershell
cd E:\Documents\Projects\ESP32S31-10inch

.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -f dshow `
  -i "video=OBS Virtual Camera" `
  -fit fill `
  -q 5
```

优点：不占 1935 端口，没有推流协议问题。缺点：只能同机。

### 5.3 路径 C：OBS → 另一台机器

和路径 A 相同，只是 p4bridge 跑在目标机器上，OBS 里填那台机器的 IP。

### 5.4 OBS 常见问题

| 现象 | 处理 |
|---|---|
| OBS 报「无法连接服务器」 | 防火墙拦 1935；放行 `ffmpeg.exe` 和 `p4bridge.exe` |
| 板子一直黑 | p4bridge 没有 `in xx fps`，说明 OBS 没推上来；看 OBS 日志 |
| 画面方向错 | 加减 `-rotate 90`，或把 OBS 输出改成竖屏 |
| `queue` 涨到 60、`dropped` 增加 | 源码率/分辨率太高，降码率或降分辨率 |
| `open COM58: Serial port busy` | 还有旧 p4bridge 在跑 |

---

## 6. 方式四：testufo 网页抓帧

`tools/mac-testufo-streamer/` 用无头 Chrome 打开网页，CDP 抓 JPEG，再按 30fps 推给接收端。

### 6.1 最简单的本机链路

```powershell
# 窗口 1：抓 testufo，开 HTTP MJPEG
cd E:\Documents\Projects\ESP32S31-10inch\tools\mac-testufo-streamer

$env:TRANSPORT='http-mjpeg'
$env:HTTP_BIND_HOST='127.0.0.1'
$env:HTTP_BIND_PORT='8080'
$env:CHROME_EXECUTABLE_PATH='C:\Program Files\Google\Chrome\Application\chrome.exe'
node .\stream.js
```

```powershell
# 窗口 2：p4bridge 取流送板子
cd E:\Documents\Projects\ESP32S31-10inch

.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -f mpjpeg -i http://127.0.0.1:8080/stream `
  -rotate 90 -fit fill -q 5
```

### 6.2 换页面

`.env` 里改 `PAGE_URL`，常用值：

| 地址 | 内容 |
|---|---|
| `https://testufo.com/` | 多帧率对比（默认） |
| `https://testufo.com/ghosting` | 拖影 / 响应时间 |
| `https://testufo.com/persistence` | 显示余晖 |
| `https://testufo.com/bfi` | 黑帧插入 |

### 6.3 传输方式

`TRANSPORT=` 可选：

| 值 | 说明 |
|---|---|
| `tcp` | 默认，`uint32 大端长度 + JPEG`，可靠 |
| `udp-raw` | 一包一帧，**单包上限 65507 字节** |
| `udp-fragment` | 应用层分片，魔数 `P4F1` 可改 |
| `http-mjpeg` | 浏览器/VLC/ffmpeg 直接取，最省事 |
| `rtsp` | JPEG → ffmpeg → H.264 → RTSP 服务器 |

> **实测**：testufo 在 1280×800、q80 下单帧约 **205 KB**，已经超过 UDP 单包上限。
> `udp-raw` 会直接丢帧；要么降 `JPEG_QUALITY` 到 50–60，要么用 `tcp` / `udp-fragment`。
> 接 P4 时 USB CDC 上限约 6.9 MB/s，q60 更稳。

### 6.4 有界面的浏览器（可手动操作）

```dotenv
HEADLESS=false
WINDOWED=true
WINDOW_X=0
WINDOW_Y=0
REMOTE_DEBUG_PORT=9222
```

启动后是真实窗口，可以点、可以滚，抓帧尺寸仍是 1280×800。用 `puppeteer.connect()`
接管：

```js
const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222', defaultViewport: null });
const [page] = await browser.pages();
await page.goto('https://testufo.com/ghosting');
await browser.disconnect();
```

`KEEP_BROWSER_OPEN=true` 时，`Ctrl+C` 只断开推流，浏览器窗口保留。

### 6.5 常用参数

| 变量 | 默认 | 说明 |
|---|---|---|
| `TRANSPORT` | tcp | 传输方式 |
| `TARGET_HOST` / `TARGET_PORT` | — | 接收端（http-mjpeg 不需要） |
| `PAGE_URL` | testufo.com | 抓取页面 |
| `VIEWPORT_WIDTH/HEIGHT` | 1280/800 | 视口 |
| `TARGET_FPS` | 30 | 发送帧率 |
| `JPEG_QUALITY` | 80 | 质量 |
| `FRAGMENT_SIZE` | 1400 | UDP 分片大小 |
| `STATS_INTERVAL_MS` | 5000 | 统计间隔 |

完整列表见 `tools/mac-testufo-streamer/README.md`。

---

## 7. 熄屏 / 唤醒

### 7.1 为什么不能只用黑图

这块屏的背光是**模组自带的 32 颗 LED + JD9365 内部驱动**，15P FFC 上没有背光使能脚，
P4 板上 `PIN_LCD_BK = -1`。只画黑色画面，LED 还亮着，在暗房间里依然明显。

真正熄屏用的是 **DCS `53h` WRCTRLD 的 `BL` 位（D2）**，手册原文是
*“Completely turn off backlight circuit”*。

固件做的事：

| 动作 | 命令序列 |
|---|---|
| 待机 | 清两帧缓冲 → `53h=0x20`（BL=0）→ `28h` DISPOFF |
| 唤醒 | `29h` DISPON → `51h=0xFF` → `53h=0x24`（BL=1） |

### 7.2 开机默认待机

固件烧完默认黑屏，第一次推流或发 `WAKE` 才亮。

### 7.3 命令行熄屏

```powershell
python tools/p4_cmd.py standby -p COM58    # 熄屏
python tools/p4_cmd.py wake    -p COM58    # 亮屏
python tools/p4_cmd.py clear   -p COM58    # 黑屏但背光不关
python tools/p4_cmd.py stop    -p COM58    # 停止播放，保留最后一帧
```

### 7.4 p4bridge 运行中熄屏

p4bridge 独占 COM58，这时用它的控制台。在 p4bridge 窗口直接输入：

```text
standby     ← 立刻全黑（流不中断，唤醒是瞬时的）
wake
stop
quit        ← 优雅退出；默认顺便待机
```

不想开控制台就加 `-console=false`。

### 7.5 自动熄屏

- p4bridge 退出时默认发 STANDBY（`-standby-on-exit`，默认 true）
- 推流 / `PLAY` / `FRM` 会自动唤醒，不需要手动 `wake`

---

## 8. 串口命令速查

协议格式（小端）：

```
"P4SC" | u8 type | u16 seq | u32 len | payload[len]
```

| type | 名称 | payload | 回复 |
|---|---|---|---|
| 1 | FRM | u16 delay_ms + JPEG | `OK` |
| 2 | PLAY | u16 loops（0=无限） | `OK` |
| 3 | STOP | — | `OK` |
| 4 | CLEAR | — | `OK`（黑屏） |
| 5 | RESET | — | `OK`（清空帧池） |
| 6 | STREAM_START | u32 interval_us + u16 prebuffer | `OK 6 ... slots=..` |
| 7 | SFRM | JPEG | 无（看 `CR`） |
| 8 | STREAM_END | — | `OK`，播完 `EVT stream_done` |
| 9 | **STANDBY** | — | `EVT standby` + `OK` |
| 10 | **WAKE** | — | `EVT wake` + `OK` |

回复一律是 `\n` 结尾的 ASCII 行：

```text
OK 10 0 frames=0 free=25165824
EVT standby
CR 1234 64
EVT sstats fps=30.0 buffered=63 underruns=0 rx=.. shown=.. bad=0 lost=0 dec_avg_us=11253
```

完整规范见 `docs/stream_protocol.md`。

### 8.1 用 Python 发一条自定义命令

```python
import serial, struct, time

ser = serial.Serial('COM58', 115200, timeout=0.2)
ser.dtr = True
ser.rts = False
time.sleep(0.1)

def send(msg_type, payload=b'', seq=0):
    ser.write(b'P4SC' + bytes([msg_type]) + struct.pack('<H', seq) + struct.pack('<I', len(payload)) + payload)
    ser.flush()

send(9)      # STANDBY
time.sleep(0.5)
print(ser.read(200))
ser.close()
```

---

## 9. 无人值守与自动恢复

### 9.1 之前为什么会“死机”

旧固件解析器读帧时**没有超时**。主机在帧中间被杀掉、USB 抖动或 p4bridge 崩溃后，
`proto_task` 会一直等剩余字节，并把下一次连接的 `STREAM_START` 当成帧数据吞掉。
屏幕停在最后一帧，只有复位能恢复。

### 9.2 已做的三层保护

**固件层**

- 任何消息 **3 秒**没有新字节就放弃，重新搜索 `P4SC`
- 不再按不可信的 `len` 盲目 drain
- `proto` / `stream` / `play` 任务订阅 Task WDT，`CONFIG_ESP_TASK_WDT_PANIC=y`，
  卡住超过 5 秒自动重启板子

**主机层（p4bridge）**

| 参数 | 默认 | 作用 |
|---|---|---|
| `-input-stall` | 15s | live 输入没新帧就杀掉并重启 ffmpeg |
| `-board-stall` | 20s | 板子不释放帧就判定卡死 |
| `-reset-cmd` | — | 卡死后执行的复位命令 |
| `-reset-wait` | 3s | 复位后等待多久再重连 |

```powershell
.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -f mpjpeg -i http://127.0.0.1:8080/stream `
  -rotate 90 -fit fill -q 5 `
  -board-stall 20s `
  -input-stall 15s `
  -reset-cmd "powershell -NoProfile -ExecutionPolicy Bypass -File E:\Documents\Projects\ESP32S31-10inch\tools\bridge\scripts\reset-p4.ps1"
```

复位脚本会自动按 `VID 303A:1001` 找 COM 口，端口号变了也能用，只复位不烧录。

**服务层**

- Windows：用 NSSM 注册成服务（见 `tools/bridge/README.md`）
- Linux：`deploy/p4bridge.service` + systemd，`Restart=always`

### 9.3 软件管不了的情况

转发机整机死机、系统断电、P4 的 USB/JTAG 外设彻底锁死，软件都救不回来。
长期无人值守建议：

- P4 和转发机各接一个 Wi-Fi 智能插座
- BIOS 设置「来电自动开机」
- 转发机用 Linux + systemd，并关闭休眠

---

## 10. 参数速查

### 10.1 p4bridge

| 参数 | 默认 | 说明 |
|---|---|---|
| `-i` | — | 输入（文件/URL/设备） |
| `-f` | — | 设备输入格式 |
| `-iargs` | — | 额外 ffmpeg 输入参数 |
| `-rotate` | 0 | 0/90/180/270 |
| `-fit` | pad | pad/fill/stretch |
| `-crop` | — | `w:h:x:y` |
| `-q` | 5 | JPEG 质量 2–31 |
| `-fps` | 30 | 输出帧率 |
| `-mode` | auto | live/file |
| `-prebuffer` | 30 | 预缓冲帧数 |
| `-queue` | 60 | 主机队列 |
| `-port` | 自动 | 串口 |
| `-stats` | 5s | 统计间隔 |
| `-loop` / `-re` | — | 循环 / 原速 |
| `-input-stall` | 15s | 输入卡死超时 |
| `-board-stall` | 20s | 板子卡死超时 |
| `-reset-cmd` | — | 复位命令 |
| `-reset-wait` | 3s | 复位后等待 |
| `-standby-on-exit` | true | 退出时熄屏 |
| `-console` | true | stdin 控制台 |
| `-dry-run` | — | 只打印 ffmpeg 命令 |
| `-list-ports` | — | 列出串口 |

### 10.2 send_gif.py

| 参数 | 说明 |
|---|---|
| `-p` | 串口 |
| `-q` | JPEG 质量 |
| `-r` | 旋转 0/90/180/270/auto |
| `--still` | 单帧 |
| `--loops N` | 循环次数 |
| `--append` | 追加 |
| `--watch N` | 收 N 秒日志 |
| `--no-ack` | 不等确认 |

### 10.3 p4_cmd.py

```text
python tools/p4_cmd.py {standby|wake|clear|stop} [-p COM58] [--reply 1.0]
```

### 10.4 testufo stream.js

见 [6.5](#65-常用参数) 和 `tools/mac-testufo-streamer/README.md`。

---

## 11. 排障表

| 现象 | 原因 / 处理 |
|---|---|
| `Serial port busy` | 有别的程序占着 COM58；停掉旧 p4bridge / 串口助手 |
| `no reply to STREAM_START` | 固件太旧或板子卡住；重新烧录或复位 |
| 板子全黑但背光亮 | 进了待机；发 `wake` 或开始推流 |
| 板子全黑且背光不亮 | 待机正常状态；发 `wake` 或推流 |
| 画面停在某帧 | 输入断了；看 p4bridge 的 `input lost` |
| `underruns` 持续增加 | 主机供帧不够；降质量或升码率 |
| `queue` 涨满、`dropped` 增加 | 源码率太高；降分辨率/码率 |
| `toobig` 增加 | 单帧超过 384KB 槽；加 `-q` 数值（降质量） |
| 画面花屏/滚动 | 不要在 24bpp 下跑；确认 RGB565 + 80MHz |
| 方向不对 | 调 `-rotate` 或改 OBS 输出分辨率 |
| 烧录报 `chip revision` | 需要 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` |
| 烧完卡 `boot:0x0 (USB_BOOT)` | 按 RST，或用 `dtr=False, rts=False` 打开串口 |
| 复位不了 | `esptool -p COM36 --after hard_reset chip_id` |
| p4bridge 反复重启 | 看 `-board-stall` 日志；可能是 USB 掉了 |
| OBS 连不上 | 防火墙放行 1935 |

---

## 12. 常见工作流

### 12.1 展示一段视频

```powershell
.\tools\bridge\dist\p4bridge-windows-amd64.exe -i demo.mp4 -loop -fit fill -q 5
```

### 12.2 展示循环 GIF

```powershell
python tools/send_gif.py logo.gif -p COM58
```

### 12.3 testufo 直接上屏

```powershell
# 窗口 1
cd tools\mac-testufo-streamer
$env:TRANSPORT='http-mjpeg'; $env:HTTP_BIND_PORT='8080'
$env:CHROME_EXECUTABLE_PATH='C:\Program Files\Google\Chrome\Application\chrome.exe'
node .\stream.js

# 窗口 2
cd ..\..
.\tools\bridge\dist\p4bridge-windows-amd64.exe -f mpjpeg -i http://127.0.0.1:8080/stream -rotate 90 -fit fill -q 5
```

### 12.4 OBS 场景上屏

```powershell
.\tools\bridge\dist\p4bridge-windows-amd64.exe -i 'rtmp://0.0.0.0:1935/live/screen' -iargs '-listen 1' -fit fill
```

OBS 服务器 `rtmp://<本机IP>:1935/live`，密钥 `screen`。

### 12.5 熄屏睡觉

```powershell
python tools/p4_cmd.py standby -p COM58
```

### 12.6 远程恢复

```powershell
# 1. 复位
powershell -NoProfile -ExecutionPolicy Bypass -File tools\bridge\scripts\reset-p4.ps1

# 2. 重新推流
.\tools\bridge\dist\p4bridge-windows-amd64.exe -f mpjpeg -i http://127.0.0.1:8080/stream -rotate 90 -fit fill -q 5
```
