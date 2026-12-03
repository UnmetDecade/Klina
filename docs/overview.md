# Klina 总架构

Klina 是 macOS 优先、本地运行的模块化单体智能助手。桌面端负责呈现与交互，守护进程
负责唯一的工具执行路径，语音与大脑接入都在本机完成。仓库按「层」组织：每层只暴露
一个头文件目录（`include/klina/<模块>/`），层与层之间只通过公开类型与协议通信。

- 图形版：[overview.html](overview.html)
- 各层细节：[layers/](layers/)

## 1. 运行形态

一次运行由三个进程组成：

| 进程 | 入口 | 作用 |
| --- | --- | --- |
| 桌面端 | `build-super/assistant/klina_assistant` | 全息呈现、语音输入、回合管理、TTS 播放 |
| 守护进程 | `build-super/modules/daemon/klina_daemon_host` | 工具执行、策略、审计、持久化、大脑调度 |
| 控制台 | `build-super/modules/console/klina_console_host` | 本地网页控制台，只读查询、受控操作与视觉项目生命周期（元数据） |

三者通过运行时目录里的 Unix 域套接字通信：默认 `$KLINA_RUNTIME_DIR`，否则
`~/Library/Application Support/Klina/run`。目录里有 `daemon.sock`（完整回合）、
`agent-device.sock`（只做短链设备操作，避免长回合占住主套接字）和 `daemon.token`。
令牌只在本机文件与内存中出现，不进日志、不进模型上下文。

## 2. 分层总览

| 层 | 名称 | 目录 | 一句话职责 |
| --- | --- | --- | --- |
| L1 | 基础与领域 | `modules/common` `modules/domain` `modules/credentials` | 无依赖的公共类型与纯领域契约 |
| L2 | 安全、记忆与存储 | `modules/security` `modules/memory` `modules/storage` | 写入门禁、审计、紧急停止、记忆与 SQLite |
| L3 | 工具与设备 | `modules/tools` `modules/home` `modules/home_tools` | 策略引擎、工具注册与执行、设备适配 |
| L4 | 智能与代理 | `modules/intelligence` `modules/agents` | 大脑选择、规划、上下文、外部 Agent 运行时 |
| L5 | 协议与传输 | `modules/protocol` `modules/ipc` `modules/client` `modules/client_ipc` | 信封、版本化 IPC、客户端契约与重连 |
| L6 | 守护进程与控制台 | `modules/daemon` `modules/console` | 唯一执行路径的宿主与本地网页视图 |
| L7 | 桌面呈现 | `assistant/apps/assistant` `assistant/speech_helper` | 窗口、回合状态机、语音输入、技能与播放 |
| L8 | 场景与渲染 | `assistant/frontend/khse` `assistant/frontend/hologram` `class-opengl` | 场景文档运行时、场景级光照、实体/线框混合渲染、GL 底座 |
| L9 | 语音合成与外部大脑 | `tts/` `tools/claude_agent_bridge/` | 本地 TTS 工作进程、桥接与 MCP 工具 |

依赖方向自上而下：桌面端（L7）通过客户端契约（L5）调用守护进程（L6），守护进程
使用智能层（L4）做决策、工具层（L3）做执行、安全与存储层（L2）做门禁与落盘，所有
模块最终落在基础层（L1）。L8 只被桌面端使用，L9 是旁挂能力：TTS 由桌面端拉起，
桥接由守护进程拉起。

## 3. 一次语音回合

1. `assistant/speech_helper`（Swift，AVFoundation + 本地 `SFSpeechRecognizer` zh-CN）
   负责唤醒词、VAD 与转写，事件经标准输入输出交给桌面端。
2. `MicrophoneVoice` 把转写与电平变成 `VoiceEvent`，`InteractionSession` 驱动
   **待机 → 听 → 思考 → 说 → 待机** 的状态机（回答后 2 秒内可追问）。回答结束后
   若 Console 选了自由探索且场景已安装，则停在 **探索** 而不是待机；鼠标/键盘
   在场景里移动，语音随时可打断。
3. `TurnService` 通过 `DaemonAssistantClient` 走 IPC 把回合交给守护进程。
4. `AssistantEngine` 选一个大脑（本地模型 / 远程模型 / 外部 Agent），补上对话上下文
   与运行环境，得到「要说的话」；是否展示、用什么技术展示由大脑自行决定。
5. 需要动手时生成 `ToolCall`，经 `PolicyEngine → WriteGate → ToolExecutor` 落到
   具体工具处理器；每次调用都写审计与命令日志，可撤销、可急停。
6. 场景是一份 `khse.scene` 1.0 文档：`Validate → Compile → PrepareKhseScene`
   后交给 `KhseAdapter`，由 `HologramRenderer` 按 `appearance.mode` 画成实体面、
   透明外壳与线框的混合帧；文档不合格就返回诊断，不退化成 2D。
7. 回答文本按句切块送 `KokoroSynthesizer`（`tts/server.py` 常驻工作进程），
   生成的 WAV 由 `AudioPlayer` 依次播放。

## 4. 架构铁律

- **唯一执行路径**：任何设备写入都必须经过守护进程的 `ToolExecutor`，桌面端与
  控制台都不直接执行。
- **唯一场景协议**：走 Klina 的场景通道时，桌面端只认 `khse.scene` 1.0；文档校验
  不过就返回诊断，不套模板、不降级成 2D（见 L8）。提示词不强制使用该通道。
- **作品由 Agent 自建**：外部大脑用 `display_publish` 发布自写 Web 作品，或自行
  回传场景文档；Klina 不提供预置素材库、模型库或场景模板，也不要求 Agent 引用
  Klina 的素材。
- **项目库是派生索引**：Visual Project Library 只索引经正式发布成功的完整作品，
  索引可从 `display.manifest.json` 重建；`visual_project_*` 工具提供有界搜索、
  元数据、按需读取和派生，文件读取由守护进程复用共享校验模块完成。
- **生命周期不等于产物**：归档 / 回收站 / 恢复只改索引里的生命周期元数据与审计行，
  存在独立的 `lifecycle` / `lifecycle_operations` 表，重建索引不会清除；作品文件
  始终留在产物目录，Console 不提供永久删除。写入经类型化 IPC
  `VisualProjectLifecycle` 交给 `VisualProjectLibrary`；它不是设备操作，因此不走
  `ToolExecutor`，只写索引元数据与操作审计。

## 5. 仓库位置

```text
assistant/          桌面端（应用、场景、渲染、语音助手）
modules/            守护进程侧 18 个模块（见各层文档）
class-opengl/       渲染底座（上游 Class-OpenGL，MIT，随仓库以普通源码分发）
tts/                Kokoro 本地语音工作进程与脚本
tools/claude_agent_bridge/  外部大脑桥接与 MCP 工具
knowledge/visual/   视觉创作知识卡（可选参考，经 craft_index / craft_read 读取）
docs/               本目录：总架构与分层架构
```

## 6. 构建

```bash
cmake -S . -B build-modules && cmake --build build-modules -j
cmake -S . -B build-super   && cmake --build build-super -j
KLINA_BUILD_HA=ON cmake -S . -B build-ha && cmake --build build-ha -j
```

## 7. 分层文档

| 层 | 文档 | 图 |
| --- | --- | --- |
| L1 基础与领域 | [layers/foundation.md](layers/foundation.md) | [html](layers/foundation.html) |
| L2 安全、记忆与存储 | [layers/safety-storage.md](layers/safety-storage.md) | [html](layers/safety-storage.html) |
| L3 工具与设备 | [layers/tools-devices.md](layers/tools-devices.md) | [html](layers/tools-devices.html) |
| L4 智能与代理 | [layers/intelligence-agents.md](layers/intelligence-agents.md) | [html](layers/intelligence-agents.html) |
| L5 协议与传输 | [layers/transport.md](layers/transport.md) | [html](layers/transport.html) |
| L6 守护进程与控制台 | [layers/daemon-console.md](layers/daemon-console.md) | [html](layers/daemon-console.html) |
| L7 桌面呈现 | [layers/desktop.md](layers/desktop.md) | [html](layers/desktop.html) |
| L8 场景与渲染 | [layers/scene-render.md](layers/scene-render.md) | [html](layers/scene-render.html) |
| L9 语音合成与外部大脑 | [layers/voice-bridge.md](layers/voice-bridge.md) | [html](layers/voice-bridge.html) |
