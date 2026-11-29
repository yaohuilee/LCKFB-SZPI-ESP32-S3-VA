# 文档索引

## 从哪里开始

- 了解能做什么以及怎样操作。 [项目首页](../README.md)
- 核对 GC2145 板卡、准备构建环境并烧录。 [硬件与兼容性](hardware.md) · [构建与烧录](build.md)
- 查实机结果、版本差异和待验证项目。 [验收记录](validation.md) · [FC 退出后的多工具回测](validation.md#本地-fc-游戏与退出回归)

## 功能模块

| 模块 | 说明 |
| --- | --- |
| [计时器](modules/timer.md) | 正计时、打点、倒计时、提示音和退出行为 |
| [相机](modules/camera.md) | GC2145 预览、帧率、缓存、DMA 和故障定位 |
| [收音机](modules/radio.md) | 预设、屏内换台、HLS 拉流和音频释放 |
| [水平仪](modules/level.md) | QMI8658、屏幕坐标、姿态切换和置零 |
| [小智 AI](modules/xiaozhi.md) | 联网绑定、音频链路、连续对话和打断 |
| [离线人脸识别](modules/face.md) | 采集、命名、匹配稳定策略和本地存储 |
| [离线声纹识别](modules/voiceprint.md) | 固定短语录入、声学特征、拒识和本地存储 |
| [时钟与网络对时](modules/clock.md) | 顶栏时间、全屏时钟、SNTP 和 UTC+8 |
| [离线语音提醒](modules/reminders.md) | 单次、每日、时段循环、小乐音库和扬声器占用 |
| [系统设置与状态](modules/settings.md) | Wi-Fi、BLE HID、共用键盘、亮度、音量和系统状态 |
| [本地 FC 游戏](modules/fc.md) | 两个游戏入口、K809 操作和本地构建 |

## 开发与发布

- [工程结构、导航与资源共享](architecture.md)
- [板级硬件与引脚](hardware.md)
- [构建环境、Flash 布局与串口](build.md)
- [实机验收与复测](validation.md)
- [字库来源与生成](fonts.md)
- [第三方来源与许可](third-party.md)
- [源码发布状态与维护清单](release-plan.md)
