# 小智 AI

连接 Wi-Fi 后打开「小智 AI」。按提示完成设备激活，然后开始对话。字幕可上下滚动查看此前内容。正常回复播完后，设备恢复聆听。退出页面会结束本次会话。

| 操作 | 设备行为 |
| --- | --- |
| 播报时触屏打断 | 停止当前播报，直接恢复聆听。 |
| 播报时说「你好小智」 | 板上检测到唤醒词后停止播报，向小智服务发送唤醒请求。播完服务回复后恢复聆听。 |
| 服务主动发送 `goodbye` | 关闭音频通道，返回待命。 |

## 绑定与协议

绑定使用设备自身的 Wi-Fi Station MAC 和持久化 UUID，从服务端取得注册及连接配置。MQTT + UDP 是主要路径，WSS 是备用路径。实机对话证据目前来自 MQTT + UDP。UDP 上行发送失败时最多重试两次，中间等待 20 毫秒。页面区分初始连接失败、会话中断和回复等待超时等状态。 [绑定实现](../../main/voice/binding.cc) · [会话控制](../../main/voice/voice.cc) · [MQTT 与 UDP](../../main/voice/protocol/mqtt_protocol.cc) · [WSS](../../main/voice/protocol/websocket_protocol.cc)

## 音频与唤醒

ES7210 的 MIC1 用于拾音，MIC3 提供播放参考。板侧以 24 kHz 采样，语音重采样至 16 kHz 并通过 Opus 上行。播报期间 AFE 使用回声参考，WakeNet 检测唤醒词。普通回复尾部约保留 1 秒唤醒检测窗口，然后恢复聆听并发送这一时段缓存的输入。 [板级音频](../../main/audio.c) · [音频链路](../../main/voice/audio_service.cc) · [WakeNet 分区](../build.md)

实机覆盖连续对话、触屏与播报中唤醒打断、续听、服务主动关闭和多工具切换。短回复末尾命中、WSS 备用路径和最新版本首次绑定仍待复测。 [会话中断诊断](../validation.md#小智-ai-会话中断诊断) · [历史验收](../validation.md#历史验证) · [上游与许可](../third-party.md)
