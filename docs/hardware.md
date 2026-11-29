# 硬件与兼容性

基准为本次开发使用的一台立创实战派 ESP32-S3 实机。在其他批次上复现应先核对摄像头、USB 枚举和板卡版本。官方资料见 [立创硬件介绍](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/beginner/introduction.html) 和 [实战派 S3 文档入口](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/)。

| 硬件 | 官方资料 | 实测及项目范围 |
| --- | --- | --- |
| 主控与内存 | ESP32-S3-WROOM-1-N16R8，16 MB Flash、8 MB PSRAM | 目标机为 ESP32-S3 rev 0.2，日志识别到 16 MB Flash 和 8 MB Octal PSRAM。 |
| 摄像头 | 公开教程列 GC0308 | **基准机为 GC2145，PID `0x2145`**。采集验证为 320 × 240 RGB565。板级代码校验 GC2145 的 PID，GC0308 批次兼容待做。 |
| LCD / 触控 | 2 英寸 IPS、电容触控 | ST7789 320 × 240 横屏生效。FT6336 驱动已验证点击、屏内滑动及从屏内边缘开始的手势。屏外移动本身没有触摸坐标。 |
| 麦克风与回声参考 | ES7210、双路麦克风输入 | 实战派适配使用 MIC1 拾音和 MIC3 播放参考。实测两路在播报中有信号，AFE 可运行，独立双麦拾音未完成验证。 |
| 音频输出 | ES8311、1 W 扬声器 | 已验证收音机、小智、计时提示、离线语音提醒及本地 FC 游戏的音频输出。 |
| 六轴 IMU | QMI8658 | 已验证加速度和姿态输入、平放/竖起切换及独立置零。水平仪以倾角为主，未校准角速度量程或测量精度。 |
| Wi-Fi / BLE | ESP32-S3 板载无线 | Wi-Fi 实际联网、配置保存与取回、K809 的 BLE HID 键盘/触控板已分阶段实测。最新固件断线恢复和其他 BLE 外设型号待复测。 |
| USB | Type-C、板载 Hub、CH340K 与原生 USB | 本机验证了原生 USB 烧录和 CH340K 监听同时工作。端口编号随电脑和连接位置变化。 |
| TF / microSD | 1-bit SD | 早期诊断固件挂载超时，读写未验证。目前掌机应用未集成 SD 功能。 |
| 扩展接口 | 两个接口，分别提供 I²C 和多功能 GPIO | 供电及信号的逐针实测待补。 |

早期独立人脸识别 Demo 也读取到 GC2145。当前掌机固件提供 [相机预览](modules/camera.md) 和 [离线人脸识别](modules/face.md)，录入、识别与重启读回已有实机记录。 [功能验收](validation.md)

## 当前板级配置

| 子系统 | 固件配置 |
| --- | --- |
| 板载 I²C | SDA GPIO1、SCL GPIO2。PCA9557 位于 `0x19`，负责 LCD 片选、功放使能和摄像头掉电。QMI8658 位于 `0x6A`，实测 ID 为 `0x05`。 |
| LCD | SPI MOSI GPIO40、SCLK GPIO41、DC GPIO39，背光 PWM GPIO42。 |
| 摄像头 | D0–D7 依次为 GPIO16、18、8、17、15、6、4、9。XCLK GPIO5，PCLK GPIO7，VSYNC GPIO3，HREF GPIO46。 |
| 音频 | I²S MCLK GPIO38、BCLK GPIO14、WS GPIO13、DIN GPIO12、DOUT GPIO45。 |

映射来自 [板级代码](../main/board.c) 和 [音频驱动](../main/audio.c)。
