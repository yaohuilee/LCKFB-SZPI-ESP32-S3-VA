# 第三方来源与许可

| 内容 | 来源与当前记录 |
| --- | --- |
| 小智协议、音频工作流、板级语音参考 | 上游 `xiaozhi-esp32` v2.6.0（`4de00ae`）。项目内保留协议 MIT 文本，派生文件需继续标明来源。 [上游许可](https://github.com/78/xiaozhi-esp32/blob/v2.6.0/LICENSE) · [项目内许可](../main/voice/protocol/LICENSE) |
| JC-02 小智接入和收音机参考 | 本机参考 BOILON JC-02 工程。可追溯的语音接入提交缩写为 `43f5e53`。现有语音来源附 MIT 文本，收音机参考来自独立本机目录，首发前补齐精确来源和许可归属。 [参考工程](https://github.com/yaohuilee/boilon-jc02-speaker) · [项目内许可](../main/voice/LICENSE.jc02) |
| Noto Sans SC 字形 | 发布源码含从 Noto Sans SC 生成的 LVGL 字库。保留随附的 SIL OFL 文本，字体文件及生成工具版本另行补记。 [SIL OFL 文本](../NotoSansSC-OFL.txt) |
| ESP-IDF、LVGL 与管理组件 | 版本见构建约束及锁文件。各依赖按照自身条款分发，源代码首发用组件管理器获取。 [依赖声明](../main/idf_component.yml) · [锁文件](../dependencies.lock) |
| ESP-SR 与 WakeNet 模型 | 由 `espressif/esp-sr` 2.4.7 组件生成模型镜像。该组件本地 `LICENSE` 为 Espressif MIT 变体，文本限定于 Espressif 产品使用。分发编译固件或模型镜像前，核对库和模型随包条款及需要随附的文本。 [Espressif ESP-SR](https://github.com/espressif/esp-sr) |
| 立创板卡资料与央广电台 | 公开硬件资料作为兼容性参考。收音机访问电台外部网络地址，项目发布范围为播放器源码与操作说明。 [立创资料](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/) · [央广网](https://www.cnr.cn/) |

项目自有代码的根许可证待所有者确认。可以将 MIT 作为候选。第三方文件的原有许可和署名分别保留。
