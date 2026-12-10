# 参考：WT_USB_Display 仓库分析（备忘）

- 仓库地址：https://github.com/Wireless-TAG-Maker/WT_USB_Display
- 本地副本：`E:\Documents\Projects\WT_USB_Display`
- 分析日期：2026-12-10（基于提交 `3a0c85b`，只读代码，未在本项目板子上实测）

**结论**：本项目目前的方案已经够用。下面这些内容留给以后扩展时参考（比如要稳定 60fps、要更强的抗坏帧能力）。
该仓库最有价值的是**换帧时序和流水线设计思路**，代码不适合直接复制（硬件不同、许可证需确认，见文末）。

## 1. 硬件差异：哪些不能照搬

| | WT_USB_Display | 本项目 |
|---|---|---|
| 开发板 | WT9932P4C61-TINY | WT9932P4-TINY |
| 芯片 | ESP32-P4 **v3.2** | ESP32-P4 **v1.3** |
| 屏 | WX101**CH021**I-40Z（JD9366TC） | WX101**BH020**I-40Z（JD9365DA-H3） |
| IDF | 6.0.2 | master v6.2.0 |
| 颜色 | RGB888，三缓冲 | RGB565，双缓冲 |
| USB | vendor bulk + WinUSB（MS OS 2.0） | CDC-ACM |

- **RGB888 不能用**：v1.3 跑 24bpp 会 DSI underrun（本项目已实测），v3 才能稳定 RGB888。
- **屏时序和初始化表不能用**：它的 porch 为 HFP 40 / HPW 8 / HBP 28、VFP 140 / VPW 8 / VBP 20，面板型号也不同。

## 2. 值得借鉴（按价值排序）

### 2.1 VSYNC 之后固定时机换帧（`firmware/main/wx101_panel.c`，`wx101_panel_present_frame` / `on_refresh_done`）

要做稳定 60fps 时的现成方案：
- 等到 VSYNC 之后 1 ms 以内才调用 `esp_lcd_panel_draw_bitmap()`。依据：IDF 的 DPI DMA 在有效画面快结束时选择下一块缓冲，VSYNC 刚过时提交最安全。
- 提交时若离上一次 VSYNC 已超过 10 ms，旧缓冲多保留一个刷新周期再回收（`pending_due = refresh_count + 2`）。
- 缓冲状态 FREE / ACQUIRED / PENDING / FRONT，状态切换在刷新完成中断（`on_refresh_done`，即 `on_frame_buf_complete`）里完成，同时计数实际换帧次数和刷新次数。

本项目现状：按 esp_timer 定时出帧，用"等 1 或 2 次帧完成事件"释放旧缓冲（见 `main/display_mipi.c`）。30fps 够用；60fps 时与屏幕 60Hz 节拍零余量，需要改成上述做法。

### 2.2 收数据 / 解码 / 上屏三任务 + 三缓冲（`firmware/main/usb_screen.c`）

- `receive_task`（core 1）、`decode_task`（core 0）、`present_task`（core 0），之间用有界队列连接。
- 解码任务向 panel 借一块非扫描缓冲解码，上屏任务等 VSYNC 提交，两者并行。
- 本项目现状：播放任务串行执行"解码 → 等时刻 → 上屏"。若改三缓冲，RGB565 下三块共 6 MB，帧池需从 24 MB 减到约 22 MB。

### 2.3 硬件解码前的 JPEG 预检（`firmware/main/usb_jpeg.c`，`preflight()`）

送进硬件解码器前检查：SOI/EOI、SOF0 尺寸必须为 800×1280、8 位、3 分量且 ID 为 1/2/3、采样 4:4:4 / 4:2:2 / 4:2:0、量化表和哈夫曼表齐全、单扫描基线。不合格直接拒绝。

本项目现状：硬件解码失败后退回软件解码（`main/frame_decode.c`），一帧坏数据可能卡上百毫秒。**这是成本最低、最值得先做的一项**，尤其对直播源。

### 2.4 统计与验证方法

- 每秒一行日志：rx / decoded / present / refresh 各自帧率、字节率、CRC/header/decode/present 错误、丢弃、超时、队列最高水位。可补进本项目的 `EVT sstats`。
- 明确区分"present 计数"和"实际看到的帧率"，用相机拍摄做光学验证（`firmware/main/latency_marker.c`、`scripts/windows/fps/`）。

## 3. 不建议借鉴

- **vendor bulk + WinUSB**：为 Windows/macOS 免驱设计。本项目转接程序目标是 Linux 上的纯 Go（`CGO_ENABLED=0` 交叉编译 x86/ARM），vendor class 在 Go 里基本要靠 libusb（cgo）。CDC 实测约 6.9 MB/s，带宽足够。
- **每帧 CRC32**：USB bulk 链路层已有 CRC，本项目又有 seq 丢帧检测，收益很小。
- **主机端程序**（虚拟显示器、GPU 截屏、自写 JPEG 4:4:4 编码）：面向"扩展桌面"场景，与本项目"任意视频输入 → ffmpeg → MJPEG"的路线不同。

## 4. 注意事项

- **许可证**：该仓库 README 说明屏幕相关代码为 **GPL-2.0**（`firmware/COPYING.GPL-2.0`）。`usb_screen.c`、`usb_jpeg.c` 的许可证未确认。本项目计划公开，建议参考思路后自行实现；直接复制代码前先确认许可证。
- **TinyUSB 版本**：它用 esp_tinyusb 2.3.0 + tinyusb **0.21.0~6**（DMA 模式），本项目为 esp_tinyusb 2.4.0 + tinyusb **0.21.0~2**。本项目早期 slave 模式收不到数据的问题，新版本可能已修复，升级时可留意。
