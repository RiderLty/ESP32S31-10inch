# p4bridge — 任意视频源 → ESP32-P4 串口屏

> 想快速上手（文件、OBS、testufo、熄屏、串口命令）先看 [`docs/USAGE.md`](../../docs/USAGE.md)；本文是参数与部署细节。

```
任意输入 (文件 / OBS / RTMP / SRT / 摄像头 / 屏幕)
   → ffmpeg：解码 → 裁切 → 固定 30 fps → 旋转 → 缩放到 800×1280 → MJPEG
   → p4bridge：切帧 → 有界队列 → 按额度发送
   → USB CDC → P4 流式播放（双缓冲、硬件 JPEG 解码）
```

协议见 [`docs/stream_protocol.md`](../../docs/stream_protocol.md)。需要板子固件支持流式模式（type 6–8）。

## 构建

纯 Go，无 cgo，任意平台都能交叉编译出全部目标：

```sh
./build.sh          # → dist/p4bridge-linux-{amd64,arm64,armv7}, dist/p4bridge-windows-amd64.exe
```

运行时依赖只有 `ffmpeg`（Debian/Ubuntu/Raspberry Pi OS：`sudo apt install ffmpeg`）。

## 用法

```sh
p4bridge -i movie.mp4                          # 播放文件，播完退出
p4bridge -i movie.mp4 -loop -re                # 循环播放，按原速读取
p4bridge -i wide.mp4 -rotate 90 -fit fill      # 横屏素材转 90° 铺满竖屏
p4bridge -i in.mp4 -crop 1080:1920:420:0       # 先裁切源画面（w:h:x:y）
p4bridge -list-ports                           # 列出串口，标出板子
p4bridge -i in.mp4 -dry-run                    # 只打印 ffmpeg 命令
```

| 参数 | 默认 | 说明 |
|---|---|---|
| `-i` | — | 输入：文件、URL、设备 |
| `-f` | — | 设备输入格式：`v4l2`、`x11grab`、`dshow`、`gdigrab` … |
| `-iargs` | — | 额外的 ffmpeg 输入参数，如 `"-listen 1"`、`"-framerate 30"` |
| `-rotate` | 0 | 顺时针 0/90/180/270 |
| `-fit` | pad | `pad` 加黑边 / `fill` 铺满裁掉多余 / `stretch` 拉伸 |
| `-crop` | — | 先裁切源画面，ffmpeg 语法 `w:h:x:y` |
| `-q` | 5 | JPEG 质量（ffmpeg `-q:v`，2 最好 … 31） |
| `-fps` | 30 | 输出帧率 |
| `-mode` | auto | `live`：队列满丢最旧帧，永不阻塞输入；`file`：不丢帧。auto：设备和网络流为 live，文件为 file |
| `-prebuffer` | 30 | 板子开播 / 欠载后攒够多少帧再播 |
| `-port` | 自动 | 串口；默认按 USB `303A:4001` 自动查找 |
| `-stats` | 5s | 统计输出间隔 |
| `-input-stall` | 15s | live 输入超过这么久没有新帧就杀掉并重启 ffmpeg；`0` 关闭 |
| `-board-stall` | 20s | 板子超过这么久没有释放帧（无 `CR`）就判定卡死；`0` 关闭 |
| `-reset-cmd` | — | 板子卡死后执行的 shell 命令，通常调用 esptool 复位 COM36 |
| `-standby-on-exit` | true | 退出时给板子发 STANDBY，屏幕黑掉而不是停在最后一帧 |
| `-console` | true | 从 stdin 读取 `standby` / `wake` / `stop` / `quit` |

### 熄屏 / 待机

这块屏的背光是**模组自带 LED + JD9365 内部驱动**，P4 板上没有背光 GPIO，
所以“黑色画面”会发灰、很显眼。真正的熄屏走 DCS `53h` WRCTRLD 的 `BL=0`：

- 推流中在 p4bridge 窗口直接输入 `standby` → 屏幕立刻全黑（流仍在跑，不中断）
- 输入 `wake` → 立刻恢复
- `stop` → 停止播放、保留最后一帧；`quit` → 优雅退出（默认顺便待机）
- 板子不接 p4bridge 时，用 `python tools/p4_cmd.py standby -p COM58`（`wake` / `clear` 同理）

固件启动默认就进入待机（`LCD_SERIAL_STANDBY=1`），开机不会再闪亮白底 UI；
第一次推流或发 `wake` 时自动亮屏。

每隔 `-stats` 输出一行，例如：

```
in 30.0 fps | sent 30.0 fps 2.24 MB/s avg 73 KB | queue 0 dropped 0 toobig 0 | board: fps=30.0 buffered=29 underruns=0 ...
```

`board:` 后面是板子上报的实际出帧率、缓冲深度、欠载次数、解码耗时。

## 接 OBS

**RTMP（推荐，可跨机器）**：p4bridge 当 RTMP 服务器，OBS 往它推流。

```sh
p4bridge -iargs "-listen 1" -i rtmp://0.0.0.0:1935/live/screen
```

OBS → 设置 → 直播：服务 选「自定义」，服务器 `rtmp://<p4bridge 主机 IP>:1935/live`，串流密钥 `screen`。
OBS 的输出分辨率可以直接设成 800×1280（或 720×1280）以减少转码；关键帧间隔 1–2 s。
OBS 停止推流后 p4bridge 会在 2 s 后重新监听，板子画面停在最后一帧。

**SRT**：`p4bridge -i "srt://0.0.0.0:9000?mode=listener"`，OBS 推 `srt://<IP>:9000`。

**虚拟摄像头**：
- Linux（v4l2loopback）：`p4bridge -f v4l2 -i /dev/video10`
- Windows：`p4bridge -f dshow -i "video=OBS Virtual Camera"`

## 卡死自动恢复（无人值守）

### 之前为什么会“死机”

固件旧版解析器在读取一个 SFRM 时没有超时：如果主机在帧中间被杀掉、USB 抖动或
p4bridge 崩溃，`proto_task` 会一直等剩余字节，并把新一次连接的 `STREAM_START`
当成旧帧 payload 吞掉。屏幕停在最后一帧，看起来像整块板子死了；只有复位才能
恢复。这个问题已在固件里修掉：

- 任何消息 3 秒收不到新字节就放弃并重新搜索 `P4SC`；
- 不再按不可信的 `len` 盲目 drain 超大 payload；
- `proto` / `stream` / `play` 任务订阅 Task WDT，`CONFIG_ESP_TASK_WDT_PANIC=y`；
  JPEG 解码、显示或解析任务卡住超过 5 秒会 panic 并自动重启板子。

主机侧 p4bridge 也加了三层恢复：

1. **输入卡死**：live 输入 15 秒没有新帧 → 杀掉 ffmpeg，2 秒后重启；
2. **板子卡死**：20 秒没有收到新的 `CR` → 执行 `-reset-cmd` 复位板子；
3. **连续失败**：找不到/打不开串口，或 `STREAM_START` 连续 3 次无回复 → 也执行
   `-reset-cmd`。30 秒冷却，避免无限重启循环。

### Windows 示例

```powershell
cd E:\Documents\Projects\ESP32S31-10inch

.\tools\bridge\dist\p4bridge-windows-amd64.exe `
  -f mpjpeg `
  -i http://127.0.0.1:8080/stream `
  -rotate 90 -fit fill -q 5 `
  -board-stall 20s `
  -input-stall 15s `
  -reset-cmd "powershell -NoProfile -ExecutionPolicy Bypass -File E:\Documents\Projects\ESP32S31-10inch\tools\bridge\scripts\reset-p4.ps1"
```

`reset-p4.ps1` 默认用 `COM36` 和 `C:\Espressif\tools\python\master\venv\Scripts\esptool.exe`；
路径不同时改脚本参数，或直接把完整 esptool 命令写进 `-reset-cmd`。

Windows 常驻建议用 [NSSM](https://nssm.cc/) 把它注册成服务（进程退出自动拉起）。
以下命令要用**管理员 PowerShell**执行：

```powershell
nssm install P4Bridge "E:\Documents\Projects\ESP32S31-10inch\tools\bridge\dist\p4bridge-windows-amd64.exe"

$p4args = '-f mpjpeg -i http://127.0.0.1:8080/stream -rotate 90 -fit fill -q 5 ' +
          '-board-stall 20s -input-stall 15s ' +
          '-reset-cmd "powershell -NoProfile -ExecutionPolicy Bypass -File E:\Documents\Projects\ESP32S31-10inch\tools\bridge\scripts\reset-p4.ps1"'
nssm set P4Bridge AppParameters $p4args
nssm set P4Bridge AppDirectory "E:\Documents\Projects\ESP32S31-10inch"
nssm set P4Bridge AppExit Default Restart
nssm set P4Bridge AppRestartDelay 3000
nssm start P4Bridge
```

`reset-p4.ps1` 会自动按 VID/PID `303A:1001` 找复位串口，所以 COM36 变成 COM37
也能用。它只复位，不烧录。

testufo 推流端也要常驻（否则关闭终端后整条链路就断了）。用 NSSM 跑 Node：

```powershell
cd E:\Documents\Projects\ESP32S31-10inch\tools\mac-testufo-streamer
# 先在 .env 里配好 TRANSPORT=http-mjpeg / HTTP_BIND_HOST / CHROME_EXECUTABLE_PATH

nssm install TestUfoStreamer "C:\Program Files\nodejs\node.exe" "stream.js"
nssm set TestUfoStreamer AppDirectory "E:\Documents\Projects\ESP32S31-10inch\tools\mac-testufo-streamer"
nssm set TestUfoStreamer AppExit Default Restart
nssm set TestUfoStreamer AppRestartDelay 3000
nssm start TestUfoStreamer
```

stream.js 内部已有浏览器崩溃/页面卡死看门狗，NSSM 负责进程级重启。

### Linux 示例（最终部署推荐）

给两个 ttyACM 做固定名字（高速 CDC 和 USB-Serial/JTAG 复位口）：

```
# /etc/udev/rules.d/99-p4screen.rules
SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="4001", ENV{ID_MM_DEVICE_IGNORE}="1", MODE="0660", GROUP="dialout", SYMLINK+="p4screen"
SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="1001", ENV{ID_MM_DEVICE_IGNORE}="1", MODE="0660", GROUP="dialout", SYMLINK+="p4-jtag"
```

```sh
sudo udevadm control --reload
sudo udevadm trigger
sudo apt install esptool
```

复制 `scripts/reset-p4.sh` 为 `/usr/local/bin/reset-p4.sh`，并确保可执行：

```sh
sudo install -m 0755 tools/bridge/scripts/reset-p4.sh /usr/local/bin/reset-p4.sh
```

systemd 示例见 [`deploy/p4bridge.service`](deploy/p4bridge.service)：

```sh
sudo cp tools/bridge/deploy/p4bridge.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable --now p4bridge
journalctl -u p4bridge -f
```

### 最外层：独立电源

上面的软件层能覆盖：ffmpeg 卡死、p4bridge 崩溃/卡死、USB 掉线、固件任务死锁。
**但如果转发机整机死机、系统断电，或 P4 的 USB/JTAG 外设本身彻底锁死，软件无法自救。**
长期无人值守要再加一层独立硬件：

- P4 和转发机各用一个 Wi-Fi 智能插座；BIOS 设置“来电自动开机”；
- 或给 P4 加 USB 继电器/独立看门狗，由转发机（或另一台常在线设备）控制；
- 转发机最好用 Linux + systemd，`Restart=always`，并关闭休眠。

这是唯一能覆盖“整机完全失控”的可靠办法；纯软件无法保证。

## Linux 部署

1. **串口权限**：板子是 `/dev/ttyACM*`，用户需在 `dialout` 组（Arch 为 `uucp`）：
   `sudo usermod -aG dialout $USER`，重新登录。
2. **ModemManager**：它会探测新出现的 `ttyACM` 设备并发送 AT 命令，干扰协议。加 udev 规则让它忽略本板：

   ```
   # /etc/udev/rules.d/99-p4screen.rules
   SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="4001", ENV{ID_MM_DEVICE_IGNORE}="1", MODE="0660", GROUP="dialout", SYMLINK+="p4screen"
   SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="1001", ENV{ID_MM_DEVICE_IGNORE}="1", MODE="0660", GROUP="dialout", SYMLINK+="p4-jtag"
   ```

   `sudo udevadm control --reload && sudo udevadm trigger`，之后可以用固定路径
   `-port /dev/p4screen`，复位脚本用 `/dev/p4-jtag`。
3. **开机自启（systemd）**：

   ```ini
   # /etc/systemd/system/p4bridge.service
   [Unit]
   Description=P4 serial screen bridge
   After=network-online.target

   [Service]
   ExecStart=/usr/local/bin/p4bridge -iargs "-listen 1" -i rtmp://0.0.0.0:1935/live/screen
   Restart=always
   RestartSec=2
   User=pi

   [Install]
   WantedBy=multi-user.target
   ```

p4bridge 本身会处理板子拔插 / 复位（自动重连、重新 STREAM_START）和输入中断（live 模式自动重启 ffmpeg）。
在 Linux 上 ffmpeg 子进程设置了 `Pdeathsig`，p4bridge 被杀时 ffmpeg 会一起退出。

## 性能参考（实测，Windows 主机 + P4）

| 场景 | 每帧 | 带宽 | 板子 |
|---|---|---|---|
| 1080p60 测试视频 → 30 fps | 28 KB | 0.9 MB/s | 30.0 fps，解码 10 ms，欠载 0 |
| 桌面采集 live，旋转 90° fill | 74 KB | 2.3 MB/s | 30.0 fps，缓冲稳定 29 帧，欠载 0 |
| 674 帧 GIF（超出帧池模式容量） | 33 KB | 1.0 MB/s | 30.0 fps，欠载 0 |

USB 上限约 6.9 MB/s，30 fps 下单帧可到约 200 KB；板子单槽上限 384 KB，超过的帧会被丢弃并提示调大 `-q`。
ARM 小板上的瓶颈通常是 ffmpeg 解码输入（如 1080p H.264），尽量让源分辨率接近 800×1280。
