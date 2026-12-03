# L5 协议与传输：信封、IPC、客户端契约

L5 是桌面端与守护进程之间的「邮局」：定义消息长什么样、走哪条管道、断线后怎么办。

- 所属层：L5
- 模块：`modules/protocol` `modules/ipc` `modules/client` `modules/client_ipc`
- 图形版：[transport.html](transport.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `protocol` | IPC 信封、任务协议的消息类型与编解码 | 具体业务语义 |
| `ipc` | Unix 域套接字的服务端/客户端、运行时路径 | 业务处理 |
| `client` | 客户端抽象、连接状态、事件回调、任务快照 | 传输实现 |
| `client_ipc` | 面向守护进程的客户端实现 | 协议定义 |

## 2. 目录与文件

```text
modules/protocol/include/klina/protocol/
  IpcProtocol.h  TaskProtocol.h
modules/ipc/include/klina/ipc/
  IpcServer.h  IpcClient.h  RuntimePaths.h
modules/client/include/klina/client/
  IAssistantClient.h  ClientEvents.h  ConnectionState.h  TaskSnapshot.h
modules/client_ipc/include/klina/client_ipc/
  DaemonAssistantClient.h
```

## 3. 运行时路径

`RuntimePaths` 是唯一决定「套接字放哪」的地方：

```text
$KLINA_RUNTIME_DIR                     若设置
~/Library/Application Support/Klina/run  否则
  ├─ daemon.sock        完整回合
  ├─ agent-device.sock  短链设备操作与视觉生命周期
  └─ daemon.token       访问令牌（0600）
```

两条套接字的理由：完整回合可能持续数十秒，短链设备操作必须随时可用。分开之后，
一个慢回合不会把设备请求堵在队列里。视觉生命周期（`VisualProjectLifecycle`）也在
设备 socket 的允许列表里，因为它是一次短写入，不需要排在长回合后面；它不是设备
工具，不经过 `ToolExecutor`。

令牌只存在于本机文件与内存：不写日志、不进提示词、不进审计明文。每个连接在通过
握手校验前不能提交任何任务。

## 4. 信封

`IpcProtocol` 定义统一的信封：请求 ID、类型、版本、载荷。版本号用于拒绝不兼容的
对端，而不是「尽力解析」。载荷用 JSON 编码，解码失败返回结构化 `Error`。

`TaskProtocol` 在其上定义回合相关消息：提交回合、流式台词、场景下发、工具审批
请求、回合结束与错误。桌面端只按这些消息类型行动，不读守护进程的内部状态。

## 5. 客户端契约

`IAssistantClient` 是桌面端唯一看到的接口：

| 成员 | 含义 |
| --- | --- |
| `ConnectionState` | 未连接 / 握手中 / 已连接 / 重连中 / 已断开 |
| `ClientEvents` | 台词增量、场景、诊断、回合结束等回调 |
| `TaskSnapshot` | 一个回合的可观察状态快照 |

**快照 + 事件**的组合让 UI 不必猜测时序：事件驱动增量更新，快照用于建立起点
（首次连接、重连后重建状态）。

`DaemonAssistantClient` 是它的 IPC 实现；桌面端另有 `InProcessAssistantClient`，
在同一进程内直接调用同样的引擎。两者遵循同一契约，因此换实现不改 UI。

## 6. 断线与重连

- 连接断开时状态机进入 `重连中`，按退避重试，不静默重发已提交的回合。
- 重连成功后先拉 `TaskSnapshot` 重建状态，再恢复事件流。
- 未确认的回合返回明确失败，而不是假装成功。
- 令牌失效时停止重连并报告，不无限重试。

## 7. 不变量

1. 只有 `RuntimePaths` 决定路径；其它模块不拼接字符串。
2. 令牌不出现在日志、提示词、审计与错误消息中。
3. 版本不匹配就拒绝，不做兼容性猜测。
4. 重连不重放副作用；未确认的回合明确失败。
5. 桌面端只看 `IAssistantClient`，不依赖 IPC 细节。

## 8. 变更约束

信封编解码、版本拒绝、路径解析、连接状态机与重连行为属于高风险契约，修改时必须
保持向后兼容和断线重同步语义。
