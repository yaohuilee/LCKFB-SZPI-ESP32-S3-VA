# 工程结构

| 区域 | 职责 |
| --- | --- |
| `main/main.c`、`main/ui_layout.c` | 页面导航、网格、通用工作区、触屏手势、计时器和相机画面。 |
| `main/board.c`、`main/audio.c` | 显示、触控、GC2145、QMI8658、音频输出与 ES7210 采集。 |
| `main/wifi_*.c`、`main/bt_*.c`、`main/touch_keyboard.c` | 网络和 BLE HID 设置、保存、复用的触屏键盘及指针。 |
| `main/radio*.c`、`main/level_ui.c` | HLS/AAC 收音机、QMI8658 水平仪。 |
| `main/voice_ui.c`、`main/voice/` | 字幕界面、小智绑定、传输协议、AFE/WakeNet、Opus 编解码及设备工具。 |

## 页面与资源生命周期

LVGL 页面负责控件生命周期。离开计时器停止倒计时，相机归还帧缓冲，收音机停止拉流和输出，水平仪让传感器回待机，小智结束音频会话。Wi-Fi、蓝牙连接管理以及亮度和音量设置属于系统服务。

双工对话使用 ES7210 的 MIC1 拾音和 MIC3 播放参考。板侧按 24 kHz 采集，重采样到 16 kHz 后用 Opus 上行。播报期间使用 AFE 回声消除和 WakeNet。本项目使用 PSRAM 分配音频任务栈和较大的普通缓冲，给 I²S DMA 和任务控制块留出内部 RAM。

## 小智服务

联网后从官方端点获取设备配置。身份使用设备自身 Wi-Fi Station MAC 和持久化 UUID，绑定资料和服务颁发的连接参数在设备运行时获得。MQTT + UDP 为主要对话路径，WSS 为连接备用路径，当前实机对话证据来自 MQTT + UDP。

普通回复播完后经过约 1 秒的尾部唤醒检测，再续听，并发送这段时间缓存的输入。触屏打断后直接续听。若播报中命中「你好小智」，设备结束当前播放并发送官方唤醒请求，接收云端回复音频后续听。服务发出 `goodbye` 时关闭音频通道并回到待命。 [官方板级适配](https://github.com/78/xiaozhi-esp32/tree/v2.6.0/main/boards/lckfb/szpi-esp32s3) · [官方设备协议](https://github.com/78/xiaozhi-esp32/blob/v2.6.0/docs/websocket.md)

网络配置、设备身份和使用者设置保存在 NVS。关键词模型通过 ESP-SR 组件构建到独立 `model` 分区。 [工程分区表](../partitions.csv)
