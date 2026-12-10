# L4 智能与代理：大脑选择、规划、代理运行时

L4 是守护进程里的「思考」部分：选一个大模型、组织上下文、产出一句话和一个动作，
并在需要时把任务交给外部 Agent。

- 所属层：L4
- 模块：`modules/intelligence` `modules/agents`
- 图形版：[intelligence-agents.html](intelligence-agents.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `intelligence` | 引擎装配、模型抽象、本地/远程实现、提示词、规划 | 执行工具、写设备 |
| `agents` | 代理运行时、外部 Agent 接入、自动化任务 | 策略与门禁 |

## 2. 目录与文件

```text
modules/intelligence/include/klina/intelligence/
  AssistantEngine.h  AssistantConfig.h
  LLM.h  LocalLLM.h  RemoteLLM.h  HttpTransport.h
  Planning.h  Conversation.h
modules/agents/include/klina/agents/
  Agents.h  AgentRuntime.h  ExternalAgent.h  Automation.h
```

## 3. 引擎结构

```text
AssistantEngine
  ├─ LLM（抽象）
  │    ├─ LocalLLM      本机模型
  │    └─ RemoteLLM     HTTP 远端模型（HttpTransport）
  ├─ Planning          把意图拆成步骤
  └─ Conversation      本轮上下文（不是 domain 的持久会话）
```

`AssistantConfig` 决定用哪个模型、走哪条传输、并发与超时。切换大脑是**配置**而不是
改代码：引擎只面对 `LLM` 接口。

## 4. 一次「思考」的产物

大脑返回的不是纯文本，而是四样东西：

1. **台词**：要说给用户听的话。
2. **作品**：一份大脑自行编写、经 `display_publish` 发布的 Web 作品（或对家居
   设备的原生舞台说明）；是否展示、用什么技术展示都由大脑决定。没有作品时回复
   照常成立，桌面端不会补一份模板。
3. **动作**：零个或多个 `ToolCall`。
4. **诊断**：如果场景或动作不合法，说明哪里不合法。

台词与场景是两条独立的消费链路：桌面端可以边说话边渲染，互不阻塞。

## 5. 规划

`Planning` 在有多个步骤时工作：把目标拆成有序步骤，每一步要么是工具调用，要么是
一次子推理。规划结果在执行前会被 L3 的策略逐条校验——规划本身没有执行权。

多步执行使用 L2 的 saga 账本做补偿：中途某步失败，已完成的步骤按账本回滚，
而不是让系统停在半完成状态。

## 6. 外部代理

`agents` 让 Klina 能委托任务给外部运行时：

| 类型 | 场景 |
| --- | --- |
| `ExternalAgent` | 把一次任务交给外部进程/服务，拿回结果 |
| `AgentRuntime` | 管理代理的生命周期与任务队列 |
| `Automation` | 周期性或事件触发的自动化，无需用户在场 |

外部代理不是「另一个执行通道」：它想动设备，一样要产出 `ToolCall` 并经过守护进程
的 `ToolExecutor`。`Agents` 汇总代理注册表，`Principal` 里因此有「外部代理」这一类。

## 7. 不变量

1. 引擎不执行工具，只产出 `ToolCall`。
2. 切换模型只改配置，不改调用点。
3. 场景不合格时返回诊断，不返回降级插画（见 L8）。
4. 规划结果没有执行特权，逐条经过 L3 策略。
5. 外部代理不绕过唯一执行路径。

## 8. 契约约束

发布通道的契约是制品清单：文件大小、路径与 SHA-256 由 `ArtifactStore` 校验，
Agent 提示词不携带任何 schema。大脑若选择展示，自己写完整的作品文件；发布失败
时由诊断指出具体原因，驱动下一次修正（见 L9 与 L8）。
