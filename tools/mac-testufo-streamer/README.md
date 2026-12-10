# mac-testufo-streamer

> 完整用法（含与 p4bridge 串联、熄屏、OBS）见 [`docs/USAGE.md`](../../docs/USAGE.md)。

在 **macOS 无头 Chrome** 中打开 `https://testufo.com/`，用
**Puppeteer + CDP `Page.startScreencast`** 抓 1280×800 JPEG，稳定压到约
30 fps，再通过可插拔传输层送到接收端。

本项目不依赖 Xvfb，也不用 FFmpeg 录屏。FFmpeg 只作为可选的 RTSP 推流出口。

```
Puppeteer/Chromium (headless)
  └─ CDP Page.startScreencast (JPEG, 1280x800)
       └─ delayed-ACK pacer (~30 fps, drop newest on backpressure)
            └─ transports/
                 ├─ tcp           uint32 BE length + JPEG      ← 默认
                 ├─ udp-raw       one JPEG per datagram
                 ├─ udp-fragment  16-byte header + chunks
                 ├─ http-mjpeg    multipart/x-mixed-replace
                 └─ rtsp          JPEG -> ffmpeg -> H.264 -> RTSP/UDP
```

---

## 最快本机验证：Windows + 已接 P4 屏（推荐先跑这个）

不要用 `receiver-examples/receive.js` 做正式接收端——它只是验证 TCP/UDP 帧完整性的
调试工具，不会驱动 P4 屏幕。接 P4 时直接用现成的 `p4bridge`。

**窗口 A：启动 MJPEG 服务**

```powershell
cd 'E:\Documents\Projects\ESP32S31-10inch\tools\mac-testufo-streamer'

$env:TRANSPORT='http-mjpeg'
$env:HTTP_BIND_HOST='127.0.0.1'
$env:HTTP_BIND_PORT='8080'
$env:TARGET_FPS='30'
$env:JPEG_QUALITY='80'
$env:STATS_INTERVAL_MS='3000'
$env:CHROME_EXECUTABLE_PATH='C:\Program Files\Google\Chrome\Application\chrome.exe'

node .\stream.js
```

等到日志出现 `first frame: ..., 1280x800` 和 `MJPEG listening`。在 p4bridge 连上之前，
出现的 `http-no-clients` 丢帧日志是正常的。

**窗口 B：p4bridge 取流并送 P4**

```powershell
cd 'E:\Documents\Projects\ESP32S31-10inch'

.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -f mpjpeg `
  -i http://127.0.0.1:8080/stream `
  -rotate 90 `
  -fit fill `
  -q 5 `
  -stats 3s
```

如果自动找串口失败，加 `-port COM58`（换成你的高速 CDC 端口）。

实测日志：

```text
board ready: 64 slots x 384 KB, prebuffer 30 frames
in 30.0 fps | sent 30.0 fps 5.63 MB/s avg 183 KB | queue 0 dropped 0 | 
board: fps=30.0 buffered=49 underruns=0 rx=333 shown=270 bad=0 lost=0 dec_avg_us=11326
```

板子上应看到横屏 testufo 旋转 90° 后铺满 800×1280 竖屏；`board: fps=30.0` 且
`underruns=0` 就说明链路正常。

> `receive.js` 的 TCP/UDP 测试只在“没有 P4、只想验证网络帧格式”时使用，见第五节。

---

## 一、传输方式候选与推荐

| 方式 | 协议 | 优点 | 缺点 | 适用 |
|---|---|---|---|---|
| **TCP（默认）** | 长连接，`uint32 BE 长度 + JPEG` | 完整可靠、无 64 KB 限制、接收端解析最简单；1280×800@q80 实测约 5.8 MB/s | 丢包重传会造成队头阻塞；断线需重连 | **先让画面出来的首选**；局域网接收端 |
| UDP raw | 每个 UDP 包 = 一整帧 JPEG | 延迟最低、零分帧逻辑 | 单包上限 65507 字节；超过必须降质量；IP 分片丢一片整帧丢；需接收端按包收 | 接收端明确支持“裸 JPEG over UDP”，且帧 < 64 KB |
| UDP fragment | 应用层分片（本项目的 `P4F1` 头） | 支持大帧；丢包只影响一帧，不队头阻塞；延迟低 | 接收端必须实现重组、乱序/丢片超时 | 接收端可自定义协议，要求低延迟，能容忍偶发丢帧 |
| HTTP MJPEG | HTTP multipart 长响应 | 接收端无需写协议；浏览器/VLC/ffplay/ffmpeg 直接看 | 是服务器模式，不是 push；缓冲和带宽开销较大；无鉴权 | 5 分钟内验证画面、给 OBS/ffmpeg 取流、串到现有 bridge |
| RTSP（FFmpeg 备选） | JPEG -> ffmpeg -> H.264 -> RTSP/UDP | 标准播放器可直接播；适合已有 RTSP 服务器/NVR | 需要 ffmpeg 和一个 RTSP 服务器；CPU 更高、延迟更大；不是本项目的默认抓帧路径 | 接收端强制要求 RTSP over UDP |

**推荐/默认：`tcp`。** 原因：

1. 1280×800、q80 的 testufo 帧可能超过 65507 字节，裸 UDP 会直接失效；
2. TCP 的长度前缀协议只有 4 个字节，接收端几十行代码即可实现；
3. 局域网带宽足够（实测 q80 约 46 Mbps，千兆 LAN 无压力），可靠交付比省一次握手更重要。

如果你的接收端已经明确是某一种协议，只需改 `.env` 里的 `TRANSPORT`。若接收端只接受
RTSP，设置 `TRANSPORT=rtsp`，程序会把 CDP 抓到的 JPEG 通过 `image2pipe` 喂给 ffmpeg，
再以 `-f rtsp -rtsp_transport udp` 推到 `RTSP_URL`。

> **实测参考**（Windows 11 + 系统 Chrome 143、testufo 默认页面、1280×800、q80）：
> 单帧约 **205 KB**，30 fps 约 **5.8 MB/s ≈ 46 Mbps**。这个尺寸已经超过裸 UDP 的
> 65507 字节上限，所以默认用 TCP；若必须走 `udp-raw`，把 `JPEG_QUALITY` 降到
> 50–60 并确认接收端能收，或者改用 `udp-fragment`。走 P4 的 USB CDC（实测上限约
> 6.9 MB/s）时建议降到 q60 左右，给 bridge 的重编码留余量。

### 需要你确认的字段（不确认也能先跑 TCP）

- 接收端实际监听的是 **TCP 还是 UDP**？端口是多少？
- 若是 TCP，是否接受 **4 字节大端长度 + JPEG**？如果是别的帧头，需要改
  `transports/tcp.js` 或接收端。
- 若是 UDP，接收端是否支持 **裸 JPEG 单包**，还是要求分片？分片头是否必须和
  `P4F1` 一致？头格式见下文，可改 `lib/fragment.js`。
- 若走 RTSP，`RTSP_URL` 指向哪个 RTSP 服务器？是否要求 UDP？

---

## 二、文件说明

```
stream.js                   入口：浏览器生命周期、CDP 抓帧、pacer、看门狗、优雅退出
config.js                   .env 读取与校验
lib/logger.js               统一日志
lib/stats.js                FPS / 字节数 / 累计量统计
lib/jpeg.js                 JPEG SOI/EOI 与尺寸解析（只用于日志校验）
lib/fragment.js             UDP 分片格式与解析（含单元测试）
transports/index.js         适配器工厂
transports/tcp.js           TCP 长度前缀
transports/udp-raw.js       裸 JPEG UDP
transports/udp-fragment.js  UDP 应用层分片
transports/http-mjpeg.js    HTTP MJPEG 服务器
transports/rtsp.js          FFmpeg RTSP 推流
receiver-examples/receive.js 调试用测试接收端（TCP / UDP raw / UDP fragment，不驱动 P4）
test/                       fragment/JPEG 单元测试
.env.example                配置模板
ecosystem.config.js         pm2 配置
```

---

## 三、在 Mac 上部署（从 Windows 本机执行）

以下命令在 **Windows PowerShell** 中执行。假设项目当前在
`E:\Documents\Projects\ESP32S31-10inch`。

### 0. 检查 Mac 环境

```powershell
ssh lty@192.168.3.177 "sw_vers; uname -m; node -v; npm -v; which ffmpeg || true"
```

要求 Node.js **>= 18**。如果 Mac 本机终端能找到 node，但 SSH 非交互命令报
`node: command not found`，说明 Homebrew 的 PATH 没被加载，用：

```powershell
ssh lty@192.168.3.177 'export PATH=/opt/homebrew/bin:/usr/local/bin:$PATH; node -v; npm -v'
```

后续 `npm install` / `npm start` 命令也带上这段 `export PATH=...;` 前缀即可。
如果 Node 是 nvm 装的，改成 `source ~/.nvm/nvm.sh;` 前缀，或直接用 node/npm 的绝对路径。

没有 Node 时先装（任选）：

```powershell
ssh lty@192.168.3.177 "brew install node"
```

没有 Homebrew 时从 <https://nodejs.org/> 安装 LTS 版本。

> Puppeteer 需要下载一份 Chrome for Testing。使用系统 Chrome 可跳过下载，见 2.1。

### 1. 打包并上传项目

在 Windows 项目根目录执行：

```powershell
cd E:\Documents\Projects\ESP32S31-10inch
tar -czf .\mac-testufo-streamer.tgz --exclude=node_modules --exclude=.env --exclude=logs -C .\tools mac-testufo-streamer
scp .\mac-testufo-streamer.tgz lty@192.168.3.177:~/
ssh lty@192.168.3.177 "rm -rf ~/mac-testufo-streamer && tar -xzf ~/mac-testufo-streamer.tgz -C ~"
```

> `rm -rf` 会清掉远端旧的 `.env`；更新部署前先备份，或把这条换成
> `mkdir -p ~/mac-testufo-streamer` 直接覆盖解压。

也可以直接用 `scp -r`（注意目标目录已存在时可能嵌套一层）：

```powershell
scp -r .\tools\mac-testufo-streamer lty@192.168.3.177:~/
```

### 2. 安装依赖

```powershell
ssh lty@192.168.3.177 "cd ~/mac-testufo-streamer && npm install"
```

`npm install` 会下载 Chromium（约 150 MB），第一次稍慢。

#### 2.1 使用 Mac 已安装的 Chrome（可选）

如果不想让 Puppeteer 下载 Chromium：

```powershell
ssh lty@192.168.3.177 "cd ~/mac-testufo-streamer && PUPPETEER_SKIP_DOWNLOAD=1 npm install"
ssh lty@192.168.3.177 "cd ~/mac-testufo-streamer && cp .env.example .env"
```

然后在 `.env` 中设置：

```dotenv
CHROME_EXECUTABLE_PATH=/Applications/Google Chrome.app/Contents/MacOS/Google Chrome
```

### 3. 配置接收端

```powershell
ssh -t lty@192.168.3.177 "cd ~/mac-testufo-streamer && cp .env.example .env && nano .env"
```

必须替换三处：

```dotenv
TRANSPORT=tcp
TARGET_HOST=RECEIVER_IP
TARGET_PORT=RECEIVER_PORT
```

例如接收端是 `192.168.3.50:9000`：

```dotenv
TRANSPORT=tcp
TARGET_HOST=192.168.3.50
TARGET_PORT=9000
```

> `RECEIVER_IP` / `RECEIVER_PORT` 是占位符；保留它们时程序会在启动前报错并提示。
> `TRANSPORT=http-mjpeg` 是服务器模式，不需要这两个字段。

### 4. 前台运行

```powershell
ssh -t lty@192.168.3.177 "cd ~/mac-testufo-streamer && npm start"
```

看到这些日志说明正常：

```
launching Chromium (headless=true)
page loaded: UFO Test: Multiple Framerates
first frame: 58.3 KB, 1280x800, 3 components
CDP screencast started: 1280x800 JPEG q=80, pacer target=30 fps
capture 30.0 fps | sent 29.9 fps | frame 58.1 KB avg / 72.4 KB max | rate 1.70 MB/s | ...
```

`Ctrl+C` 会优雅退出（停止 screencast、关闭浏览器、关闭传输层）。

### 5. 可选：协议级接收测试（不接 P4 时）

**这一节不是 P4 的正式接收路径。** 接 P4 用上面的 `p4bridge`。只有在没有板子、想验证
TCP/UDP 帧格式时，才用示例接收端（需要 Node.js，复制整个项目目录）：

```bash
node receiver-examples/receive.js --transport tcp --port 9000 --out latest.jpg
```

它会每秒把最新帧写到 `latest.jpg`，并打印收帧 FPS。确认尺寸：

```bash
sips -g pixelWidth -g pixelHeight latest.jpg
# pixelWidth: 1280
# pixelHeight: 800
```

如果只想在 Mac 上自测，把 `.env` 的 `TARGET_HOST` 改成 `127.0.0.1`，在 Mac 上开两个
终端分别运行接收端和 `npm start`。

### 6. pm2 常驻

```powershell
ssh lty@192.168.3.177 "cd ~/mac-testufo-streamer && mkdir -p logs && npm install -g pm2"
ssh lty@192.168.3.177 "cd ~/mac-testufo-streamer && pm2 start ecosystem.config.js && pm2 save"
```

若 `npm install -g` 报权限错误，配置 npm prefix 或用 `sudo npm install -g pm2`；之后 `pm2`
命令要用同一个用户执行，否则会连到不同的 pm2 daemon。若 SSH 里 `pm2` 报
`command not found`，同样在命令前加 `export PATH=/opt/homebrew/bin:/usr/local/bin:$PATH;`。

查看日志 / 状态 / 重启 / 停止：

```powershell
ssh lty@192.168.3.177 "pm2 logs testufo-streamer --lines 100"
ssh lty@192.168.3.177 "pm2 status"
ssh lty@192.168.3.177 "pm2 restart testufo-streamer"
ssh lty@192.168.3.177 "pm2 stop testufo-streamer"
```

开机自启：

```powershell
ssh -t lty@192.168.3.177 "pm2 startup"
# 按提示执行它打印出来的 sudo 命令（launchd）
ssh lty@192.168.3.177 "pm2 save"
```

> macOS 休眠会暂停浏览器和网络。长期运行时在「系统设置 → 锁定屏幕」中关闭休眠，
> 或用 `caffeinate -dimsu` 包住进程。pm2 只负责进程自动重启，不能阻止系统睡眠。

---

## 四、传输协议细节

### 4.1 TCP（默认）

```
[uint32 大端长度 N][N 字节 JPEG][uint32 大端长度 N][N 字节 JPEG]...
```

接收端循环：读 4 字节 → `N` → 读满 `N` 字节 → 得到一帧 JPEG。没有额外的魔数或分隔符。
默认大端，可用 `TCP_LENGTH_ENDIAN=le` 改成小端。
`receiver-examples/receive.js` 的 `--transport tcp` 就是参考实现：

```bash
node receiver-examples/receive.js --transport tcp --port 9000 --length-endian be
```

### 4.2 UDP raw

每个 UDP 数据报就是一张完整 JPEG，没有头。

- IPv4 UDP 最大载荷 65507 字节，超出会被发送端丢弃并打日志；
- 网络层仍可能按 MTU 分片，丢一个 IP 分片整帧就损坏；
- 测试ufo 在 q80 下可能超限，先调低 `JPEG_QUALITY`（如 60）或改用 `tcp`。

### 4.3 UDP fragment

每个数据报：

| offset | size | 字段 |
|---|---|---|
| 0 | 4 | ASCII 魔数，默认 `P4F1`，可由 `UDP_FRAGMENT_MAGIC` 改成任意 4 个 ASCII 字符 |
| 4 | 4 | `frameId`，uint32 大端，回绕 |
| 8 | 2 | `chunkIndex`，uint16 大端，从 0 开始 |
| 10 | 2 | `chunkCount`，uint16 大端 |
| 12 | 4 | `totalLength`，uint32 大端（整帧 JPEG 长度） |
| 16 | N | 本片 JPEG 数据 |

`FRAGMENT_SIZE` 是整个 UDP 载荷（含 16 字节头）。默认 1400 → 每片 1384 字节数据。
接收端按 `(源地址, frameId)` 聚合，收满 `chunkCount` 后拼接并校验 `totalLength`；
超过约 2 秒未收齐就丢弃。若你的接收端要求不同的头布局，只需改
`lib/fragment.js`（发送端）和示例接收端，其他代码不受影响。参考:

```bash
node receiver-examples/receive.js --transport udp-fragment --port 9000 --magic P4F1
```

### 4.4 HTTP MJPEG

```dotenv
TRANSPORT=http-mjpeg
HTTP_BIND_HOST=0.0.0.0
HTTP_BIND_PORT=8080
HTTP_PATH=/stream
```

在任意机器打开：

```
http://192.168.3.177:8080/stream
```

VLC / ffplay：

```bash
ffplay -f mpjpeg http://192.168.3.177:8080/stream
```

`/healthz` 返回客户端数量。接收端地址、端口、路径都可配；此模式不需要
`TARGET_HOST` / `TARGET_PORT`。

> 如果要把画面接到本仓库的 P4 串口屏 bridge：
>
> ```bash
> tools/bridge/dist/p4bridge-linux-amd64 -f mpjpeg -i http://192.168.3.177:8080/stream -rotate 90 -fit fill
> ```
>
> p4bridge 会用 ffmpeg 取 MJPEG，再缩放/旋转到 800×1280 送给板子；`-f mpjpeg` 让 ffmpeg
> 明确按 multipart MJPEG 解析。q80 的 1280×800 帧约 5.8 MB/s，已经接近板子 USB CDC 的
> 实测上限，给 bridge 留余量时把 Mac 端 `JPEG_QUALITY` 降到 60 左右。

### 4.5 RTSP（FFmpeg 备选路径）

```dotenv
TRANSPORT=rtsp
TARGET_HOST=192.168.3.50
TARGET_PORT=8554
RTSP_PATH=/live/testufo
RTSP_TRANSPORT=udp
RTSP_ENCODER=libx264
RTSP_BITRATE=4M
# 也可以直接写完整 URL：
# RTSP_URL=rtsp://user:pass@192.168.3.50:8554/live/testufo
```

实际执行的 ffmpeg 命令等价于：

```bash
ffmpeg -hide_banner -loglevel warning \
  -f image2pipe -framerate 30 -vcodec mjpeg -i pipe:0 \
  -an -c:v libx264 -pix_fmt yuv420p -g 30 -keyint_min 30 -sc_threshold 0 \
  -b:v 4M -maxrate 4M -bufsize 4M -r 30 \
  -preset ultrafast -tune zerolatency \
  -f rtsp -rtsp_transport udp rtsp://192.168.3.50:8554/live/testufo
```

注意：**ffmpeg 的 RTSP 输出是“推流到 RTSP 服务器”**，它本身不监听 RTSP 客户端。
需要一个 RTSP 服务器（例如 MediaMTX）接收，再由播放器拉流。接收端如果本身是
RTSP 服务器（NVR、MediaMTX），把 `RTSP_URL` 指过去即可。Mac 上安装 ffmpeg：

```bash
ssh lty@192.168.3.177 "brew install ffmpeg"
```

---

## 五、帧率与抓帧策略

- `Page.startScreencast` 每个合成帧都会产生 JPEG；Chromium 要等上一个
  `Page.screencastFrameAck` 才会继续，因此**不能每帧立即 ACK**，否则会被浏览器
  合成器速度拖着跑（通常是 60 fps 或更高）。
- 本项目的 pacer 每 `1000 / TARGET_FPS` 毫秒取走“最新一帧”，取走时才发 ACK。
  这样浏览器最多提前一帧，实际发送节奏约等于 30 fps。
- 传输层忙时（上一帧的 Promise 还没结束），下一帧会被丢弃并 ACK，避免把延迟越积越大。
- 日志每 `STATS_INTERVAL_MS` 输出：抓帧 FPS、实际发送 FPS、平均/最大帧字节、
  MB/s、累计帧数/字节、丢帧原因、错误数、运行时长。
- 帧率不够时优先看：`sent` 是否接近 `capture`、`dropped` 的原因、网络带宽、
  JPEG 质量、接收端是否背压。

---

## 五之二、用真实窗口（可交互）跑

默认 `HEADLESS=true` 时看不到窗口。想在 Mac/Windows 上一边推流一边手动操作页面：

```dotenv
HEADLESS=false
WINDOWED=true            # 让内容区正好 1280x800
WINDOW_X=0
WINDOW_Y=0
KEEP_BROWSER_OPEN=false  # 退出时是否保留窗口
REMOTE_DEBUG_PORT=9222   # 需要从外部脚本接管时再开
```

注意事项：

- **必须有桌面会话**。macOS 通过 SSH 登录时没有图形会话，非无头 Chrome 起不来；
  可以在本机终端运行，或用 `launchctl`/登录项启动。
- Chrome 的窗口尺寸包含标签栏和地址栏，`--window-size` 只能算“窗口”，不是“内容”。
  程序会先测量浏览器边框，把窗口补到内容区正好 `VIEWPORT_WIDTH`×`VIEWPORT_HEIGHT`，
  日志会打印 `windowed viewport: browser chrome 16x151 px, content 1264x649 -> 1280x800`。
  之后仍用 `setViewport()` 锁定内容区，用户拖动/缩放窗口也不会改变抓帧尺寸。
- 手动把窗口**最小化**会导致页面被判定隐藏，帧率下降或看门狗重启。不要最小化，
  可以移动到另一个桌面或遮住它。
- 想接管这个浏览器：`REMOTE_DEBUG_PORT=9222` 后用

  ```js
  const browser = await puppeteer.connect({ browserURL: 'http://127.0.0.1:9222', defaultViewport: null });
  const [page] = await browser.pages();
  await page.goto('https://testufo.com/ghosting');
  ```

  页面跳转后抓帧会继续，尺寸保持 1280×800（实测）。
- `KEEP_BROWSER_OPEN=true`：`Ctrl+C` 停止推流时只断开 CDP，Chrome 窗口留着继续用。

## 六、配置项

| 变量 | 默认 | 说明 |
|---|---|---|
| `TRANSPORT` | `tcp` | `tcp` / `udp-raw` / `udp-fragment` / `http-mjpeg` / `rtsp` |
| `TARGET_HOST` | `RECEIVER_IP` | 接收端 IP；http-mjpeg 不使用 |
| `TARGET_PORT` | `RECEIVER_PORT` | 接收端端口；http-mjpeg 不使用 |
| `PAGE_URL` | `https://testufo.com/` | 抓取页面 |
| `VIEWPORT_WIDTH` / `VIEWPORT_HEIGHT` | `1280` / `800` | 视口，同时作为 screencast 上限 |
| `TARGET_FPS` | `30` | pacer 目标帧率 |
| `JPEG_QUALITY` | `80` | CDP 输出质量 |
| `AUTO_CLICK_START` | `true` | 是否尝试点击 Start/开始 |
| `START_SELECTORS` | `button,[role=button],...` | 逗号分隔的候选选择器 |
| `START_TEXT_PATTERN` | `^(start|...|开始)$` | 按钮文本正则 |
| `HEADLESS` | `true` | 设 `false` 打开真实浏览器窗口（需已登录的桌面会话，macOS 不能在纯 SSH 无图形环境下用） |
| `WINDOWED` | `false` | 非无头时把窗口尺寸调到让**内容区**正好等于 `VIEWPORT_WIDTH`×`VIEWPORT_HEIGHT` |
| `WINDOW_X` / `WINDOW_Y` | `0` / `0` | 窗口左上角位置 |
| `KEEP_BROWSER_OPEN` | `false` | 退出时保留浏览器窗口，方便继续手动操作 |
| `REMOTE_DEBUG_PORT` | `0` | 开 CDP 端口（如 `9222`），可从外部 `puppeteer.connect()` 或 chrome://inspect 接管 |
| `CHROME_EXECUTABLE_PATH` | 空 | 用系统 Chrome 时指定 |
| `BROWSER_EXTRA_ARGS` | `[]` | JSON 字符串数组，追加 Chromium 参数 |
| `FRAGMENT_SIZE` | `1400` | UDP 分片总载荷大小（含 16 字节头） |
| `UDP_FRAGMENT_MAGIC` | `P4F1` | 分片魔数，必须为 4 个 ASCII 字符，且与接收端一致 |
| `TCP_LENGTH_ENDIAN` | `be` | 长度前缀字节序：`be` / `le` |
| `TCP_CONNECT_TIMEOUT_MS` | `5000` | TCP 连接超时 |
| `TCP_RECONNECT_MS` / `TCP_MAX_RECONNECT_MS` | `2000` / `15000` | 重连退避 |
| `TCP_HIGH_WATER_BYTES` | `4194304` | TCP 写缓冲超过后丢新帧 |
| `HTTP_BIND_HOST` / `HTTP_BIND_PORT` / `HTTP_PATH` | `0.0.0.0` / `8080` / `/stream` | MJPEG 服务 |
| `RTSP_URL` | 空 | 为空时由 `TARGET_HOST:TARGET_PORT + RTSP_PATH` 拼接 |
| `RTSP_TRANSPORT` | `udp` | `udp` / `tcp` |
| `RTSP_ENCODER` | `libx264` | 可改 `h264_videotoolbox`（Mac 硬编） |
| `RTSP_BITRATE` | `4M` | 输出码率 |
| `FFMPEG_PATH` | `ffmpeg` | ffmpeg 可执行文件 |
| `WATCHDOG_TIMEOUT_MS` | `15000` | 超过这么久没有 screencast 帧就重启浏览器 |
| `RESTART_DELAY_MS` / `MAX_RESTART_DELAY_MS` | `2000` / `30000` | 浏览器重启退避 |
| `STATS_INTERVAL_MS` | `5000` | 统计日志间隔 |
| `LOG_LEVEL` | `info` | `debug` / `info` / `warn` / `error` |
| `LOG_FRAME_INFO` | `false` | 每帧打印序号和字节数 |

---

## 七、排查

| 现象 | 排查 |
|---|---|
| 启动即报 `TARGET_HOST is still the placeholder` | 编辑 `.env`，替换 `RECEIVER_IP` / `RECEIVER_PORT` |
| 没有 `first frame`，只有 `capture 0.0 fps` | 页面可能没加载/被重定向；把 `HEADLESS=false` 在 Mac 桌面会话里试；把 `LOG_LEVEL=debug` 看 page console；确认能访问 testufo.com |
| 页面没开始动画 | TestUFO 一般自动开始；其他页面可设 `START_SELECTORS` / `START_TEXT_PATTERN`，或先 `AUTO_CLICK_START=false` 观察 |
| 日志 FPS 低于 30 | 看 `sent`、`dropped` 原因；降低 `JPEG_QUALITY`；换 TCP/有线网络；确认接收端不是慢速写盘；`udp-raw` 的超大帧会直接丢帧 |
| `oversize` / `udp-oversize` | 帧超过 65507 字节；降质量或改用 `tcp` / `udp-fragment` |
| TCP 一直 `tcp-disconnected` | 接收端没监听、防火墙拦截、IP/端口错；Mac「系统设置 → 网络 → 防火墙」允许 node |
| 接收端收到半帧 / 错位 | 确认 TCP 是 4 字节**大端**长度；UDP 分片按 `P4F1` 头重组；串口/网络丢包会导致 UDP 缺片 |
| 浏览器频繁重启 | 看 `WATCHDOG` 日志：可能是页面隐藏、网络断开、Mac 休眠或 Chrome 崩溃；`HEADLESS=false` 可辅助观察 |
| `pm2` 下重启但前台正常 | 检查 `logs/error.log`、`.env` 是否在 `cwd` 目录、`CHROME_EXECUTABLE_PATH` 是否为绝对路径 |
| Mac 休眠后断流 | 关闭系统休眠或使用 `caffeinate`；pm2 不能阻止休眠 |
| RTSP 启动报 ffmpeg 不存在 | `brew install ffmpeg` 或设置 `FFMPEG_PATH`；确认 RTSP 服务器可达且接受 ANNOUNCE/RECORD |

---

## 八、验收清单

1. `ssh lty@192.168.3.177` 能登录，`node -v` ≥ 18；
2. `npm start` 后日志出现 `page loaded: UFO Test: Multiple Framerates`；
3. 日志出现 `first frame: ..., 1280x800`；
4. 接收端示例每秒打印约 30 帧，`latest.jpg` 尺寸 1280×800；
5. 统计行 `sent` 接近 30.0 fps，`dropped` 为 0 或很少；
6. `Ctrl+C` 后日志出现 `stopped`，无残留 Chrome；
7. `pm2 status` 为 `online`，`pm2 logs` 持续有统计行。

---

## 九、安全说明

- HTTP MJPEG 没有鉴权，只适合可信局域网；不要把 `HTTP_BIND_PORT` 暴露到公网。
- RTSP URL 中若包含账号密码，日志会做脱敏，但请自行保护好 `.env`（已在 `.gitignore`）。
- 本项目只抓取公开网页画面，不接触系统屏幕、摄像头或麦克风。
