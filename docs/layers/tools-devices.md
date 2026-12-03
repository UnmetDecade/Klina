# L3 工具与设备：策略、注册、执行、设备适配

L3 把「大脑想做一件事」翻译成「某台设备确实被操作了」，并保证中间每一步都可查、
可拦、可撤销。

- 所属层：L3
- 模块：`modules/tools` `modules/home` `modules/home_tools`
- 图形版：[tools-devices.html](tools-devices.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `tools` | 工具注册、策略判定、执行调度、MCP 客户端 | 具体设备语义 |
| `home` | 家居设备抽象、模拟器、Home Assistant 适配与事件归一化 | 决定什么时候该开灯 |
| `home_tools` | `home.*` 系列工具处理器 | 传输与渲染 |

## 2. 目录与文件

```text
modules/tools/include/klina/tools/
  ToolRegistry.h  PolicyEngine.h  ToolExecutor.h
  ProcessDispatchCoordinator.h  McpClient.h
modules/home/include/klina/home/
  Home.h  SimulatorAdapter.h
  HomeAssistantAdapter.h  HomeAssistantClient.h  HomeAssistantMapping.h
  HomeEventNormalizer.h  Http.h  CurlHttpClient.h  WebSocket.h
modules/home_tools/include/klina/home_tools/
  HomeTools.h
```

## 3. 一次工具调用如何落地

```text
ToolCall（L4 产出）
  → ToolRegistry 按名字查出 ToolDefinition
  → PolicyEngine 依据风险与能力判定 ask / allow / deny
  → ToolExecutor 调度到处理器（本条链路在守护进程内）
  → 处理器执行（home.* 会走 Home 抽象）
  → WriteGate / Audit / CommandJournal（L2）
  → ToolResult 回到 L4
```

`ToolExecutor` 是**唯一**把 `ToolCall` 变成真实副作用的地方。桌面端有自己的
`InProcessAssistantClient` 走同一条执行器，而不是另写一套写设备逻辑。

## 4. 策略引擎

`PolicyEngine` 只看两样输入：工具的**声明**（`ToolDefinition` 里的风险等级与所需能力）
和调用者的 **`Principal`**。它不解析参数语义，也不认识具体设备。

这样做的收益是策略是数据驱动的：新增工具只需要声明正确的风险等级，不需要改门禁代码。
代价是声明必须诚实——所以工具定义的评审和 schema 漂移校验同样重要。

三种判定：

| 判定 | 含义 |
| --- | --- |
| `allow` | 直接执行，仍写审计 |
| `ask` | 挂起等审批（`Approval`），批准后继续 |
| `deny` | 拒绝，返回诊断，不执行 |

## 5. 家居适配

`Home` 是设备侧的统一抽象，下面有两个实现：

- `SimulatorAdapter`：无真实设备时的确定性模拟，用于演示。
- `HomeAssistantAdapter`：通过 `HomeAssistantClient`（`CurlHttpClient` / `WebSocket`）
  对接 Home Assistant。

`HomeAssistantMapping` 负责 Klina 的实体模型 ↔ HA 的实体模型转换，
`HomeEventNormalizer` 把 HA 多种事件形态归一成单一 `HomeEvent`。上层因此不需要
知道 HA 的版本差异或字段拼写。

`home_tools` 里的处理器是「能力清单」：`home.light.set`、`home.scene.activate`
之类，每个都是薄封装——参数校验 + 调用 `Home` + 返回 `ToolResult`，业务判断留在
策略层。

## 6. 外部 MCP 工具

`McpClient` 让守护进程可以使用外部 MCP 服务器提供的工具。外部工具进入 `ToolRegistry`
时同样带风险等级，因此它们和本地工具走**完全相同的**策略与门禁，不存在「外部工具
免检」的通道。

## 7. 不变量

1. 只有 `ToolExecutor` 产生副作用。
2. 策略判定基于声明，不基于调用点；绕过注册表的调用不存在。
3. 被拒绝的调用返回诊断，不返回「假成功」。
4. 外部 MCP 工具与本地工具同权同审。
5. 模拟器与真实适配器实现同一 `Home` 接口，演示与生产不跑两套逻辑。

## 8. 构建选项

`KLINA_BUILD_HA=ON` 额外构建真实 HA 适配相关目标。
