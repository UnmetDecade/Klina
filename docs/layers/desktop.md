# L7 桌面呈现：窗口、回合状态机、语音输入与技能

L7 是用户唯一直接接触的进程 `klina_assistant`：它不思考、不执行设备操作，只负责
把声音变成回合、把结果呈现出来、把要说的话说出来。

- 所属层：L7
- 目录：`assistant/apps/assistant` `assistant/speech_helper`
- 图形版：[desktop.html](desktop.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 负责 | 不负责 |
| --- | --- |
| 窗口与全息画面、回合状态机、语音采集与播放、本地技能、诚实性判定 | 决策、工具执行、设备写入、作品的生成与发布 |

桌面端对守护进程的依赖只有一个接口 `IAssistantClient`。它不知道 IPC 细节，也不知道
大脑是本地模型还是远程模型。

## 2. 目录与文件

```text
assistant/apps/assistant/
  main.cpp  AssistantApp  AssistantWindow  AssistantState
  DefaultAssistant  InProcessAssistantClient
  InteractionSession  TurnService  ReplyHonesty
  control/     DeviceSimulator  HomeController
  perception/  MicrophoneVoice  VoiceEvent  VoicePerception
  skills/      Skill  SkillRouter  LightSkill  ToolLightSkill  WeatherSkill
  voice/       SpeechSynthesizer  KokoroSynthesizer  SaySynthesizer  AudioPlayer
  protocol/    Message  Transport
assistant/speech_helper/   main.swift  Info.plist
```

## 3. 进程内的分工

```text
AssistantApp ── AssistantWindow（窗口与 GL 视图）
      │
      ├─ InteractionSession ── TurnService ── IAssistantClient ── 守护进程
      │        ↑
      │   VoicePerception / MicrophoneVoice
      │
      ├─ ReplyHonesty      判定回答是否诚实（见 §6）
      ├─ SkillRouter       本地技能分派
      └─ AudioPlayer ← SpeechSynthesizer ← KokoroSynthesizer
```

`AssistantState` 是窗口与回合共享的 UI 状态；`DefaultAssistant` 是默认依赖装配，
`InProcessAssistantClient` 让桌面端可以在**同一进程**内跑完整引擎（开发与本地演示），
而产品路径走 `DaemonAssistantClient`。两者实现同一 `IAssistantClient`。

## 4. 回合状态机

`InteractionSession` 驱动五个阶段：

```text
待机 ──唤醒/按键──▶ 听 ──说完──▶ 思考 ──首个结果──▶ 说 ──追问窗口（2 s）──▶ 待机
  ▲                    │              │               │
  │                    └── 超时/取消 ─┘               │
  └───────────────────────────────────────────────────┘
```

规则：

- **听**阶段由 VAD 决定结束，不用固定计时。
- **思考**阶段一旦拿到首句台词就进入**说**，不等整段场景或作品完成。
- 答完保留约 2 秒追问窗口，再回待机。
- 任意阶段可被打断：打断会取消当前回合并回到**听**。
- 发布的作品在答完后留在舞台上供查看，直到下一回合的作品替换它或页面自行关闭。

## 5. 语音

| 部件 | 作用 |
| --- | --- |
| `speech_helper`（Swift） | 唤醒词、VAD、本地 `SFSpeechRecognizer` zh-CN；事件经 stdio 回到宿主 |
| `VoicePerception` / `MicrophoneVoice` | 把转写与电平变成 `VoiceEvent` |
| `KokoroSynthesizer` | 调 `tts/server.py` 常驻工作进程，按句合成 WAV |
| `SaySynthesizer` | 系统 `say` 的兜底实现 |
| `AudioPlayer` | 顺序播放，支持打断 |

`SpeechSynthesizer` 是接口，两种实现可切换：正常用 Kokoro，环境不满足时退到 `say`。
**退的是合成引擎，不是呈现通道**——已发布的 Web 作品照常呈现。

切句在 `tts/chunking.py`：按句切块，首句先合成先播，缩短「思考」到「开口」的等待。

## 6. 诚实性

`ReplyHonesty` 检查回答是否与事实一致：声称做了某事，就必须真的有对应的
`ToolResult`；声称展示了某物，就必须真的有对应的已发布作品或家居设备舞台。
检查失败的答案会被改写为如实说明，而不是让用户以为事情已经办成。

这条规则和 L4 的「诊断」是同一原则的两端：不知道就说不知道，没做就说没做。

## 7. 技能

`skills/` 是桌面端的本地快捷路径：

- `SkillRouter` 按意图分派，命中就本地处理，不必往返守护进程。
- `LightSkill` / `WeatherSkill` 是只读或纯呈现的技能。
- `ToolLightSkill` 走工具：凡是有副作用的，仍然产出 `ToolCall` 交给守护进程执行。

`control/` 里的 `DeviceSimulator` 与 `HomeController` 提供无真实设备时的可控环境，
用于开发与演示；它们不构成第二条生产执行路径。

## 8. 作品运行时与资源回收

`frontend/display` 是桌面端唯一的作品运行时，核心与 WKWebView 实现分成两个目标：

- `klina_display`：`DisplayHost`、`ArtifactStore` 适配与后端注册。不依赖
  WebKit，可注入 Fake 后端做生命周期测试。
- `klina_display_web`：仅 macOS 构建，`WebDisplayBackend.mm` 内部使用 WKWebView；
  `assistant_ui` 以私有方式链接它，因此 WebKit 不会出现在其他目标的公开接口里。

一次切换的顺序是 Prepare（隐藏加载候选）→ Activate（首帧门通过后替换）→ Retire
（旧实例退场）→ Dispose。首帧失败、加载超时或渲染进程崩溃时保留旧画面并回滚；
崩溃最多在 `max_crash_reloads` 次内自动重载，之后显式失败，不无限重试。WebGL
context 丢失在页面侧被捕获，宿主把实例标记为 `crashed` 后走同一条重载路径；第二次
丢失不再重载，直接报告失败。

`DisplayHost` 发布独立于切换事件的生命周期流（Created/Loaded/Activated/Retired/
Paused/Resumed/Reloaded/Failed/Disposed）和资源计数。队列有界（512 条），溢出计数
不会被静默丢弃。`AssistantWindow` 每帧排空事件并追加到
`<display-root 的父目录>/display-lifecycle.jsonl`，便于失败复盘。

### 8.1 资源验收

目标环境资源验收由 `display_cycle` 完成，不在单元测试里启动真实 WebView：

```bash
KLINA_DISPLAY_CYCLE_REPORT=/tmp/klina-display-cycle.json \
  ./build-super/assistant/display_cycle
```

它使用隐藏窗口，执行 10 次预热加 100 次加载/显示/销毁循环，输出
`klina.display-cycle.v1` JSON：实例数、临时 staging 目录、进程 RSS 增长与可观测的
context loss。2026-12-02 在 Apple M4 / macOS 27 的实测结果：基线 RSS
93,650,944 B，结束 96,436,224 B（增长 2,785,280 B，约 2.66 MiB，阈值
`max(64 MiB, 基线 15%)`）；
结束后实例、后端、前台窗口、制品字节与 staging 条目均为 0；110 次
Created/Loaded/Activated/Disposed 全部配平。GPU 实时上下文计数在 WKWebView
没有公开接口，报告明确写 `gpu_context.available=false`；隐藏窗口也不会把页面
`getContext()` 的结果传回宿主，因此 WebGL 分配本身标记为未测量，不能把该循环
当作 GPU 显存验收。

### 8.2 第三方素材追踪

静态分发包的清单、来源、许可证、版本和哈希由 `assistant/assets/ASSETS_LICENSES.md`
与各包 `manifest.json`/`metrics.json` 记录并由测试校验。Agent 作品在
`display_publish` / `display_stage_begin` 中用 `third_party_assets`（最多 32 项）
申报外部素材，清单固定写入 `verification: "unverified"`；`project_origin` 区分
“Agent 生成的项目”和“项目内引用的第三方素材”，`distribution_review` 固定为
`not-performed`。索引只复制这些事实，不把它们升级成已核实状态。

## 9. 不变量

1. 桌面端不执行设备写入；有副作用的技能必须走 `ToolCall`。
2. 只依赖 `IAssistantClient`，不感知传输与大脑实现。
3. 首句先播，场景后到不阻塞开口。
4. 回答必须与工具结果、已呈现的作品一致（`ReplyHonesty`）。
5. 打断随时可用，打断后状态干净。
6. Display 的替换只发生在首帧门通过之后；失败必须保留旧画面或显式报错，
   资源计数与生命周期事件不得用估计值填充。

## 10. 运行目标

`klina_assistant` 是这一层的可执行目标。
