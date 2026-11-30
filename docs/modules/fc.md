# 本地 FC 游戏

启用本地 FC 构建后，主页最后一行有「魂斗罗」和「超级马力欧兄弟」。用 K809 或兼容的 BLE HID 键盘操作。

| 按键 | 操作 |
| --- | --- |
| 方向键 | 十字键 |
| Enter | START |
| Tab | SELECT |
| Z | A，跳跃 |
| X | B，魂斗罗开火，马力欧加速或发射火球 |
| Esc | 退出游戏，返回主页 |

两个入口共用 Nofrendo 核心、320 × 240 屏幕和板载音频。模拟器以约 60 FPS 运行，256 × 224 的游戏画面居中显示，LCD 刷新率单独统计。退出后停止模拟和 PCM 输出，并释放会话的卡带副本及帧缓冲。 [接入代码](../../main/fc_game.c) · [COM18 验收](../validation.md#本地-fc-游戏与退出回归)

2026 年 11 月 29 日的单缓冲测试固件上，两款游戏的模拟帧率均为 59.8–59.9 FPS，LCD 实际刷新为 23.6–26.2 FPS。两款游戏退出后，依次验证了小智 AI 连续对话、GC2145 预览和收音机播放。当前固件恢复 LCD 双缓冲以优先保障主页滚动，这组帧率和免重启切换结果对应当时的测试固件。 [内存配置](../architecture.md#本地-fc-的内存配置) · [实机测量](../validation.md#本地-fc-游戏与退出回归)

## 本地构建

默认构建保持 `SZPI_LOCAL_FC` 关闭。启用时，在工程根目录准备下列本地文件。ROM 大小指 iNES 文件，包含 16 字节文件头。

| 入口 | 本地路径 | 已验机卡带 |
| --- | --- | --- |
| 魂斗罗 | `.local/contra_mapper4.nes` | Mapper 4，128 KiB PRG、256 KiB CHR，393,232 字节。 |
| 超级马力欧兄弟 | `.local/super_mario_bros_zh_tw_mapper3.nes` | 1985 年初代的繁体汉化版，Mapper 3，32 KiB PRG、32 KiB CHR，65,552 字节。 |

在 ESP-IDF 5.5.2 环境获取固定版本的模拟器并构建。

```sh
git clone https://github.com/esp-cpp/nofrendo.git .local/nes-core-size
git -C .local/nes-core-size checkout --detach 985c399229712b6a0bb7ffa64d7a658c95de7fd6
idf.py -B .local/build-fc -D SZPI_LOCAL_FC=ON build
```

启用时，两份 ROM 会嵌入 `.local/build-fc/` 中的应用镜像。烧录同一个构建目录时，在烧录命令中使用 `-B .local/build-fc`。分区表和模型已正确安装的板卡可以仅更新应用，用 `idf.py -B .local/build-fc -p <原生USB端口> app-flash`。 [烧录方式](../build.md#选择烧录方式)

ROM、含 ROM 的固件和原始串口日志仅保存在本机。可以在默认 `build/` 目录独立构建普通固件，也可以在复用构建目录时显式传入 `-D SZPI_LOCAL_FC=OFF`。 [默认构建](../build.md) · [第三方来源与许可](../third-party.md)
