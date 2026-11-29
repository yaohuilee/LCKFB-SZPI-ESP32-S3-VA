# 构建、烧录与串口

已在 Windows 上用 ESP-IDF **5.5.2** 构建，目标是 `esp32s3`。构建依赖由组件管理器获取。版本见 [组件清单](../main/idf_component.yml) 和 [锁文件](../dependencies.lock)。其他主机环境和 IDF 版本的验证范围见 [发布状态](release-plan.md)。

在已激活的 ESP-IDF 环境获取源码并构建。

```sh
git clone https://github.com/yaohuilee/LCKFB-SZPI-ESP32-S3-VA.git
cd LCKFB-SZPI-ESP32-S3-VA
idf.py set-target esp32s3
idf.py build
```

默认构建关闭 FC 游戏。已准备本地卡带文件时，按[本地 FC 构建说明](modules/fc.md)单独启用。

## 选择烧录方式

| 场景 | 使用方式 |
| --- | --- |
| 首次安装、旧版本没有小乐音库、分区布局或模型版本有变 | 完整烧录，用 `idf.py -p <原生USB端口> flash`。 |
| 现有分区布局、WakeNet 模型和小乐音库都与当前构建一致 | 仅更新应用，用 `idf.py -p <原生USB端口> app-flash`。 |

完整烧录写入引导程序、分区表、应用、WakeNet 模型及小乐音库。小乐音库来自 ESP-SR 组件目录，由 CMake 加入烧录计划。使用本地构建生成的 `build/flasher_args.json` 核对地址和输入文件。 [CMake 规则](../main/CMakeLists.txt)

## 16 MiB Flash 布局

| 区域 | 地址 | 分区容量 |
| --- | --- | --- |
| NVS | `0x9000` | 24 KiB |
| PHY 初始化数据 | `0xf000` | 4 KiB |
| 应用 `factory` | `0x10000` | 8 MiB |
| `storage` | `0x810000` | 3 MiB |
| WakeNet `model` | `0xb10000` | 1 MiB |
| 小乐音库 `tts_voice` | `0xc10000` | 2,880 KiB |

系统状态页显示应用镜像占用与应用分区余量。编译末尾也会检查应用二进制是否超出分区。Flash 分区容量和 PSRAM、内部堆、DMA 空闲量属于不同资源。 [分区定义](../partitions.csv) · [系统状态说明](modules/settings.md)

## 串口验收

用板载原生 USB 端口烧录，板载 CH340K UART 以 **115200 波特率**监听。端口名依主机和插口而异。验收文档里的 COM18 是实测主机上的 UART。

可选脚本通过 pySerial 按 USB Hub 配对两路端口。多个同型设备同时连接时，加 `--usb-serial <原生USB序列号>` 指定目标。

```sh
python -m pip install pyserial
python tools/board_test.py --seconds 60
```

脚本把匹配的固件日志行写入本地 `*-serial.log`，终端只显示其中部分标签。可在本地文件中查找 `SYS_STATUS`、`REMINDER`、`CLOCK` 或 `VOICEPRINT`。脚本的 `--flash-model` 处理 WakeNet 与分区表。首次安装小乐音库请使用完整烧录命令。 [辅助脚本](../tools/board_test.py)

原始串口、烧录和构建日志留在本机。验收文档只保留可公开的结果摘要。 [验收记录](validation.md)
