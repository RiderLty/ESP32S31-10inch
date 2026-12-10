# p4bridge — 任意视频源 → ESP32-P4 串口屏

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

## Linux 部署

1. **串口权限**：板子是 `/dev/ttyACM*`，用户需在 `dialout` 组（Arch 为 `uucp`）：
   `sudo usermod -aG dialout $USER`，重新登录。
2. **ModemManager**：它会探测新出现的 `ttyACM` 设备并发送 AT 命令，干扰协议。加 udev 规则让它忽略本板：

   ```
   # /etc/udev/rules.d/99-p4screen.rules
   SUBSYSTEM=="tty", ATTRS{idVendor}=="303a", ATTRS{idProduct}=="4001", ENV{ID_MM_DEVICE_IGNORE}="1", MODE="0660", GROUP="dialout", SYMLINK+="p4screen"
   ```

   `sudo udevadm control --reload && sudo udevadm trigger`，之后也可以用固定路径 `-port /dev/p4screen`。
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
