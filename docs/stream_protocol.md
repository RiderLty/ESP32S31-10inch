# P4 串口屏协议 v2（含流式播放）

传输层：USB 高速 CDC-ACM（Windows `COM58` / Linux `/dev/ttyACM*`，VID `303A` PID `4001`）。
所有多字节整数均为**小端**。主机 → 设备是二进制消息，设备 → 主机是以 `\n` 结尾的 ASCII 文本行。

## 1. 消息帧（主机 → 设备）

```
"P4SC" | u8 type | u16 seq | u32 len | payload[len]
```

设备在字节流里搜索 `P4SC` 进行同步，因此主机重启、半帧残留都能自动恢复。
收到 `P4SC` 后，如果 payload 连续 **3 秒**没有新字节，固件会放弃这条消息并重新搜索
`P4SC`（不会再按不可信的 `len` 阻塞读取）。因此主机在帧中间被杀掉后，重新运行
主机程序即可恢复；不需要复位板子。主机应重新发一次 `STREAM_START`，不要假设旧流还在。

| type | 名称 | payload | 设备回复 |
|---|---|---|---|
| 1 | FRM | u16 delay_ms, JPEG | `OK` |
| 2 | PLAY | u16 loops（0=无限） | `OK` |
| 3 | STOP | — | `OK`（同时停止帧池播放和流式播放，画面保持） |
| 4 | CLEAR | — | `OK`（停止并黑屏） |
| 5 | RESET | — | `OK`（停止并清空帧池） |
| **6** | **STREAM_START** | u32 frame_interval_us, u16 prebuffer_frames | `OK ... slots=<n> slot_bytes=<b>` |
| **7** | **SFRM** | JPEG（整帧，800×1280，baseline） | 无逐帧回复，见 `CR` |
| **8** | **STREAM_END** | — | `OK`；缓冲播完后 `EVT stream_done` |
| **9** | **STANDBY** | — | `EVT standby` + `OK`（清屏、DCS DISPOFF、面板背光 BL=0） |
| **10** | **WAKE** | — | `EVT wake` + `OK`（DCS DISPON、背光 BL=1、亮度 51h=FF） |

type 1–5 是"帧池模式"（先上传再播放，`tools/send_gif.py` 使用），type 6–8 是"流式模式"
（`tools/bridge` 使用）。两种模式共用 24 MB PSRAM，互斥：STREAM_START 会停止帧池播放并清空帧池，
PLAY/RESET/CLEAR 会停止流式播放。

STANDBY 之后的第一次 STREAM_START / PLAY / FRM 会自动 WAKE，不需要先显式发 WAKE。
STANDBY 不会中断正在进行的流：设备仍解码并回 `CR`，只是面板不显示，所以恢复是瞬时的。

### 1.1 背光与待机

这块 10.1" 模组（WX101BH020I-40Z）的背光是 **模组自带 32 颗 LED + JD9365 内部背光驱动**，
15P FFC 上没有独立的背光使能脚，P4 板上 `PIN_LCD_BK = -1`。软件能做的两级：

| 手段 | 效果 |
|---|---|
| DCS `28h` DISPOFF | LCD 不扫描，但背光仍亮，黑屏会发灰、依旧显眼 |
| DCS `53h` WRCTRLD，`BL=0`（D2） | **切断模组背光电路**，面板真正全黑；`BCTRL`(D5)=1 保持亮度块使能 |
| DCS `51h` WRDISBV | 亮度 00h–FFh；待机前写 FF，唤醒后立即满亮度 |

STANDBY 会依次：清两帧缓冲 → `53h=0x20`（BL off）→ `28h`。WAKE 反向：`29h` → `51h=FF` → `53h=0x24`。

> 注意：厂商初始化表里的 `0x51/0x53/0x55` 位于 page `0x02` 的寄存器空间，和这里的
> DCS 命令不是同一组，互不影响。

## 2. 流式模式

### 2.1 开始

```
主机: STREAM_START(frame_interval_us=33333, prebuffer_frames=30)
设备: OK 6 <seq> slots=64 slot_bytes=393216
设备: CR 0 64
```

- `frame_interval_us`：固定帧间隔，30 fps = 33333。设备严格按此节奏出帧（以设备时钟为准）。
- `prebuffer_frames`：开播前（以及每次欠载后）要攒够的帧数；为 0 时设备用默认值 30。
  不得大于 `slots`，否则设备按 `slots` 处理。
- 任何时候都可以再发 STREAM_START：旧的流立即丢弃，计数器归零。主机程序重启后直接重新开始即可。

### 2.2 送帧与额度（credit）

设备把帧池切成 `slots` 个固定大小（`slot_bytes`）的槽，每帧占一个槽。

- 每个 SFRM 的 `len` 必须 ≤ `slot_bytes`，超出的帧会被设备丢弃（仍计入 consumed，见下）。
- 帧头 `seq` 填主机发送序号（从 0 开始递增，u16 回绕），设备据此统计丢失。
- 设备每释放一个槽（帧已解码上屏、解码失败或被丢弃）就上报一行：

```
CR <consumed> <slots>
```

`consumed` 是本次 STREAM_START 以来设备已释放的帧总数（u32，累计值）。
**主机规则**：`已发送帧数 − consumed < slots` 时才允许发送下一帧。

因为是累计值，`CR` 行丢失或被合并都不会让主机算错；主机只需取收到的最大值。
STREAM_START 之前残留的 `CR` 行一律忽略（以收到对应的 `OK 6` 为分界）。

> 为什么必须遵守额度：设备 USB 接收回调在缓冲满时最多等 20 ms，超时会丢数据，流就会错位。
> 遵守额度时设备永远有空槽，不会触发这个路径。

### 2.3 播放行为

- 攒够 `prebuffer_frames` 后开播，此后每 `frame_interval_us` 从缓冲取一帧，硬件解码到后台缓冲，
  到点在帧边界切换（双缓冲，无撕裂）。
- **欠载**（缓冲空了）：画面停在最后一帧，上报 `EVT underrun buffered=0`，
  重新攒够 `prebuffer_frames` 后继续。这同时吸收主机/设备的时钟漂移。
- 主机 3 秒内没有送来任何帧且缓冲已空：上报 `EVT stall`（只报一次），画面保持。
- 设备处理不过来时不追帧（延迟不重要），只把时钟顺延。

### 2.4 结束

- STREAM_END：不再接收新帧，缓冲播完后上报 `EVT stream_done`，画面停在最后一帧。
- STOP：立即停止，丢弃缓冲，画面停在当前帧。

### 2.5 统计

流式播放期间设备每 5 秒上报一次：

```
EVT sstats fps=29.9 buffered=31 underruns=0 rx=1500 shown=1470 bad=0 lost=0 dec_avg_us=20031 dec_max_us=20990
```

| 字段 | 含义 |
|---|---|
| fps | 最近一个统计周期的实际出帧率 |
| buffered | 当前缓冲中的帧数 |
| underruns | 累计欠载次数 |
| rx / shown | 累计收到 / 上屏的帧数 |
| bad | 解码失败或超过 `slot_bytes` 被丢弃的帧数 |
| lost | 按 `seq` 推算的丢失帧数（正常应为 0） |
| dec_avg_us / dec_max_us | 本周期 JPEG 解码耗时 |

## 3. 设备 → 主机文本行汇总

| 行 | 时机 |
|---|---|
| `OK <type> <seq> frames=<n> free=<bytes>` | type 1–5、8 每条消息之后 |
| `OK 6 <seq> slots=<n> slot_bytes=<b>` | STREAM_START 之后 |
| `CR <consumed> <slots>` | 流式模式下每释放一个槽 |
| `EVT stats ...` | 帧池模式每播完一轮 |
| `EVT sstats ...` | 流式模式每 5 秒 |
| `EVT underrun buffered=0` / `EVT stall` / `EVT stream_done` | 见 2.3 / 2.4 |
| `EVT done` / `EVT empty` | 帧池播放结束 / 没有帧可播 |

主机应忽略不认识的行（便于以后扩展）。

## 4. 帧格式要求

- 800×1280，baseline JPEG（不支持 progressive），YUV 4:2:0 或 4:4:4。
- 推荐 4:2:0、ffmpeg `-q:v 4..6`，单帧约 60–120 KB；30 fps 约 2–4 MB/s（USB 实测上限约 6.9 MB/s）。
- 设备硬件解码一帧约 20 ms，30 fps 有余量。
