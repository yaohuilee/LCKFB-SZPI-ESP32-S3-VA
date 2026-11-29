# 第三方来源与许可

| 内容 | 来源与当前记录 |
| --- | --- |
| 小智协议、音频工作流、板级语音参考 | 上游 `xiaozhi-esp32` v2.6.0（`4de00ae`）。项目内保留协议 MIT 文本，派生文件需继续标明来源。 [上游许可](https://github.com/78/xiaozhi-esp32/blob/v2.6.0/LICENSE) · [项目内许可](../main/voice/protocol/LICENSE) |
| BOILON JC-02 小智接入 | 同一项目所有者维护的开源参考工程。语音接入提交为 `43f5e53`，保留 JC-02 与上游小智各自的许可。 [JC-02 语音接入提交](https://github.com/yaohuilee/boilon-jc02-speaker/commit/43f5e530d5d6230a652bdc48a320cba3809c83d0) · [项目内 JC-02 许可](../main/voice/LICENSE.jc02) |
| BOILON JC-02 收音机 | 掌机收音机参考同一项目所有者的 JC-02 本机原型，相关公开实现为 `9773dd3` 的 `main/radio.c`。JC-02 对其自有实现采用 MIT，适用的版权和许可文本随源码保留。 [公开实现](https://github.com/yaohuilee/boilon-jc02-speaker/blob/9773dd3edb4088587b54766bff1994509874ac37/main/radio.c) · [JC-02 许可范围](https://github.com/yaohuilee/boilon-jc02-speaker/blob/9773dd3edb4088587b54766bff1994509874ac37/THIRD_PARTY_NOTICES.md) · [项目内 JC-02 许可](../main/voice/LICENSE.jc02) |
| Noto Sans SC 字形 | 两个 LVGL 字库均来自 Noto Sans SC Regular 2.002，版权为 Adobe 2014–2020，采用 SIL OFL 1.1。已用公开归档的 OTF 和 `lv_font_conv` 1.5.3 逐字复现两个字库的 C 正文。 [来源、校验值与生成步骤](fonts.md) · [SIL OFL 文本](../NotoSansSC-OFL.txt) |
| ESP-IDF、LVGL 与管理组件 | 版本见构建约束及锁文件。各依赖按照自身条款分发，源代码首发用组件管理器获取。 [依赖声明](../main/idf_component.yml) · [锁文件](../dependencies.lock) |
| ESP-DL 人脸检测与识别 | 复用原离线 Demo 的 MSR/MNP 检测和 MFN S8 V1 特征模型，通过组件管理器引用 `esp-dl` 3.3.11、`human_face_detect` 0.4.2 和 `human_face_recognition` 0.3.2。组件随包附带 Espressif MIT 许可。 [ESP-DL](https://github.com/espressif/esp-dl) · [检测组件](https://components.espressif.com/components/espressif/human_face_detect/versions/0.4.2) · [识别组件](https://components.espressif.com/components/espressif/human_face_recognition/versions/0.3.2) |
| ESP-SR 与 WakeNet 模型 | 由 `espressif/esp-sr` 2.4.7 组件生成模型镜像。该组件本地 `LICENSE` 为 Espressif MIT 变体，文本限定于 Espressif 产品使用。分发编译固件或模型镜像前，核对库和模型随包条款及需要随附的文本。 [Espressif ESP-SR](https://github.com/espressif/esp-sr) |
| 定时语音提醒与 ESP-TTS | 提醒方式参考本机 BOILON JC-02 的 `prototype/reminders.js`。中文播报由 `espressif/esp-sr` 2.4.7 自带的 ESP-TTS 和小乐语音包生成，语音数据由构建时的依赖提供。 [ESP-TTS 官方文档](https://docs.espressif.com/projects/esp-sr/zh_CN/latest/esp32s3/speech_synthesis/readme.html) · [ESP-SR 许可](https://github.com/espressif/esp-sr/blob/master/LICENSE) |
| 立创板卡资料与央广电台 | 公开硬件资料作为兼容性参考。收音机访问电台外部网络地址，项目发布范围为播放器源码与操作说明。 [立创资料](https://wiki.lckfb.com/zh-hans/szpi-esp32s3/) · [央广网](https://www.cnr.cn/) |
| Nofrendo FC 模拟器 | 本地可选构建从 `esp-cpp/nofrendo` 的 `985c399` 编译核心。核心源码头标注 GNU Library General Public License 第 2 版（LGPL-2.0）。仓库仅发布接入代码和构建说明。卡带 ROM 及含 ROM 的镜像留在本机。 [固定上游版本](https://github.com/esp-cpp/nofrendo/tree/985c399229712b6a0bb7ffa64d7a658c95de7fd6/nofrendo) · [本地构建说明](modules/fc.md) |

项目自有源码和文档采用 [根目录 MIT 许可证](../LICENSE)。第三方内容沿用上表列出的许可与版权声明。
