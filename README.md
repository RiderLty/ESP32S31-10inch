# ESP32-P4 · 10.1" 800×1280 (JD9365DA-H3) 显示驱动 + 串口屏

在 **启明云端 WT9932P4-TINY** 上点亮 10.1 寸 MIPI-DSI 屏，并把它做成一块
**由上位机控制的串口屏**：上位机把 GIF/图片编码成 JPEG 传过来，板子存进
32MB PSRAM 的帧池，然后按帧间隔**本地播放**；也可以用 p4bridge 推实时视频（OBS、
testufo 网页、摄像头、任何 ffmpeg 能读的源）。

> **只想直接用？看 [`docs/USAGE.md`](docs/USAGE.md)** —— 烧录、传图、推流、OBS、
> testufo、熄屏/唤醒、串口命令、无人值守恢复，全部现成命令都在那里。

---

## 一、硬件与已验证参数

| 项 | 值 |
| --- | --- |
| 板子 | 启明云端 WT9932P4-TINY |
| 芯片 | ESP32-P4 rev **v1.3**（早期硅片，需 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3`） |
| 内存 | 32MB PSRAM（HEX，200MHz）+ 16MB Flash |
| 面板 | JD9365DA-H3，800×1280，MIPI-DSI 2-lane |
| 背光 | 由底板控制（`PIN_LCD_BK = -1`，固件不做 PWM） |

显示参数（**实测可用，改动前先看第六节**）：

```
DSI      : 2 lanes @ 1000 Mbps，LDO3 2500 mV 供电
DPI 时钟 : 80 MHz
H porch  : HSYNC 40 / HBP 133 / HFP 40
V porch  : VSYNC 4  / VBP 16  / VFP 16
刷新率   : 60.0 Hz
色彩格式 : RGB565（in 和 out 都必须是 RGB565）
```

> 24bpp 帧缓冲会触发 `can't fetch data from external memory fast enough, underrun`；
> 68MHz/960Mbps 与 72Hz/90Hz 的组合都会导致花屏或滚动，别用。

---

## 二、编译与烧录

```powershell
. 'C:\Espressif\tools\Microsoft.master.PowerShell_profile.ps1'
cd E:\Documents\Projects\ESP32S31-10inch
idf.py build
idf.py -p COM36 flash
```

- IDF：master **v6.2.0**（`E:\.espressif\master\esp-idf`）
- 烧录后如果卡在 `boot:0x0 (USB_BOOT)`，按一下板子的 **RST**；或者用
  `dtr=False, rts=False` 打开串口也能让它启动。
- 目标芯片是 esp32s31 时需要 `idf.py --preview set-target esp32s31`
  （S31 无 MIPI-DSI，只能编译验证）。

---

## 三、代码结构

| 文件 | 作用 |
| --- | --- |
| `main/board_config.h` | 时序、引脚、功能开关（`LCD_SERIAL_IMAGE`、`LCD_USB_BULK` 等） |
| `main/display_mipi.c` | P4 的 MIPI-DSI + DPI 驱动，JD9365 初始化 |
| `main/display_rgb.c` | S31 的 RGB 并口路径（编译验证用） |
| `main/display_port.h` | 显示抽象：canvas / flush / vsync |
| `main/ui_helloworld.c` | 开机静态界面（RGB565 位图字体，浅色主题） |
| `main/font8x16.c` `font16x32.c` | 由 `main/tools/genfont.py` 从 DejaVuSansMono 生成 |
| `main/usb_cdc.c` | 高速 USB CDC-ACM（esp_tinyusb） |
| `main/image_rx.c` | 字节传输层（只保留 HS CDC） |
| `main/screen_proto.c` | PSRAM 帧池 + 协议解析 + 本地播放 |
| `components/esp_lcd_jd9365/` | JD9365 驱动（移植到 IDF 6.2） |
| `tools/send_gif.py` | 上位机：GIF → JPEG → 上传 → PLAY |
| `tools/send_image.py` | 上位机：整帧 RGB565（旧通路） |

---

## 四、串口屏：PSRAM 帧池 + 本地播放

### 内存分配

| 用途 | 大小 |
| --- | --- |
| 显示帧缓冲（RGB565，800×1280） | 2 MB |
| **JPEG 帧池** | **24 MB**（约 100 帧 @ 240KB） |
| 系统 / 堆 | 其余 |

### 协议（`main/screen_proto.h`，小端）

```
"P4SC" | u8 type | u16 seq | u32 len | payload

type 1 FRM   : u16 delay_ms | JPEG 数据（上位机已缩放到 800×1280）
type 2 PLAY  : u16 loops（0 = 循环）
type 3 STOP
type 4 CLEAR
```

### 播放模型

- 解码用 P4 **硬件 JPEG**（`esp_jpeg`），RGB565 直接写进帧缓冲
- 播放用**绝对时刻**排程：`next = t0 + Σdelay`，不做逐帧 sleep，
  所以 GIF 的 40/80ms 帧间隔能原样还原，不受 USB 抖动影响
- 上位机上传和播放完全解耦，可以边播边传下一段

### 上位机

```powershell
python tools/send_gif.py E:\Pictures\123123123.gif -p COM58
python tools/send_gif.py poster.png -p COM58 --still
```

实测：**20 帧 4.3MB，上传 0.5 秒（6.9 MB/s）**，随后按 GIF 节奏播放。

---

## 五、高速 USB（关键）

| 项 | 结果 |
| --- | --- |
| 设备 | `VID_303A&PID_4001` → COM58，免驱 |
| 实测吞吐 | **6.9 MB/s**（USB-Serial-JTAG 只有约 1 MB/s） |

**必须用 DMA 模式：`CONFIG_TINYUSB_MODE_DMA=y`。**

SLAVE 模式下会出现「主机写入飞快、设备侧一个字节都收不到」：DCD 走新的
`CFG_TUD_EDPT_DEDICATED_HWFIFO` 路径把硬件 FIFO 读走，数据却没有进 CDC
环形缓冲。切到 DMA 模式后接收立即正常。

其他要点：

- P4 的 **HS PHY 在 TinyUSB 的 rhport1**（port 0 是 FS PHY），
  必须用 `espressif/esp_tinyusb`（2.4.0，本地缓存），原始 `tinyusb` 库初始化会失败
- `TINYUSB_CDC_RX_BUFSIZE` 上限是 10000；实测 `EP_BUFSIZE=512`、`TX_BUFSIZE=4096` 稳定
- RX 回调里用**带超时**的 `xStreamBufferSend`（20ms）做背压，否则大帧会被丢弃
- 烧录走 JTAG（COM36），通讯走高速 CDC（COM58）；两者共用同一个物理口

### 已知限制

- **设备 → 主机的 ACK 目前收不到**（TX 路径待查），所以 `tools/send_gif.py`
  默认不等待 ACK、发完直接 PLAY。对「异步上传 + 本地播放」的用法没有影响。

---

## 六、典型问题

| 现象 | 原因 / 解决 |
| --- | --- |
| bootloader 报 `chip revision in range [v3.1 - v3.99]` | 加 `CONFIG_ESP32P4_SELECTS_REV_LESS_V3` + `CONFIG_ESP32P4_REV_MIN_100` |
| 烧录后停在 `boot:0x0 (USB_BOOT)` | 按 RST；或打开串口时 `dtr=False, rts=False` |
| `underrun happens` 刷屏 | 帧缓冲用了 24bpp，改成 RGB565 |
| 画面花屏 / 滚动 | DPI 时钟与 porch 组合超出面板能力，回到 80MHz + 40/133/40 |
| 亮色画面有轻微闪烁 | 60Hz 下的帧反转，面板固有；用浅色主题最不明显 |
| 画面全黑但背光亮 | 检查 `LCD_DSI_LANE_NUM`、LDO 电压、以及 JD9365 初始化序列 |
| 传图很慢（分钟级） | 还在走 JTAG 通路；确认 `LCD_USB_BULK=1` 且 CDC 用了 DMA 模式 |
| CDC 写不进去 / 读不到 | 确认 `CONFIG_TINYUSB_MODE_DMA=y`，且 RX 回调的 stream buffer 做了背压 |

---

## 七、构建验证

| target | 结果 | 产物 |
| --- | --- | --- |
| esp32p4 | ✅ 实机点亮，800×1280 正常 | `build/esp32s31_10inch_display.bin` |
| esp32s31 | ✅ 编译通过（无 RGB 屏可实测） | `idf.py --preview set-target esp32s31` |

---

## 八、下一步

- 修好设备 → 主机的 ACK/TX，让上位机可以查询状态、帧池余量
- 支持 `SHOW`（单张静态图秒显）和 `STOP` 的即时响应
- 需要更花哨的 UI 时再考虑 LVGL 9：`lv_display_set_flush_cb()` + 直接写帧缓冲，
  务必保持 **RGB565 + 60Hz**

---

## 九、无人值守恢复

固件已经加了两道保护：

- 协议解析器对每条消息有 **3 秒无数据超时**：主机在帧中间被杀死、USB 抖动时，
  不再永远等半帧，而是重新搜索 `P4SC`；重新启动主机程序即可恢复，不必复位板子。
- `proto` / `stream` / `play` 任务订阅 Task WDT，并启用
  `CONFIG_ESP_TASK_WDT_PANIC=y`：JPEG 解码、显示或解析任务卡住超过 5 秒会自动重启。

固件启动默认进入 **待机**：黑屏 + DCS `53h` WRCTRLD `BL=0`（真关背光，不是只有黑色画面），
串口发 `WAKE`(type 10) 或直接开始推流就会亮屏；`STANDBY`(type 9) 随时熄屏。
命令行工具：`python tools/p4_cmd.py standby|wake|clear -p COM58`；
p4bridge 运行中也可以直接在终端输入 `standby` / `wake`。

主机侧 `p4bridge` 增加了 `-input-stall`、`-board-stall`、`-reset-cmd`，可以在板子
20 秒不释放帧时自动通过 COM36 执行 esptool 复位；完整的 Windows/Linux 部署、
systemd/NSSM 和独立电源建议见
[`tools/bridge/README.md`](tools/bridge/README.md#卡死自动恢复无人值守)。

注意：纯软件无法覆盖转发机整机死机或 P4 的 USB/JTAG 外设完全锁死；长期无人值守
仍建议给 P4 和转发机配 Wi-Fi 智能插座，并在 BIOS 设置来电自启。
