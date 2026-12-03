# L1 基础与领域：公共类型、领域契约、凭据

L1 是整个仓库的地基：三个模块都没有业务依赖，任何层都可以包含它们，它们不包含任何层。

- 所属层：L1
- 模块：`modules/common` `modules/domain` `modules/credentials`
- 图形版：[foundation.html](foundation.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `common` | `Result`/`Error`、JSON 值、时间、日志、UUID、强类型 ID、UTF-8 | 任何业务语义 |
| `domain` | Principal、ToolCall、ToolDefinition、Agent、会话、记忆、风险等级、事件 | IO、线程、持久化 |
| `credentials` | 凭据存取接口与三种实现（macOS Keychain、文件、不可用） | 凭据的使用策略 |

`domain` 里的是**纯数据契约**：结构体与枚举，没有虚函数驱动的业务流程，也不接触
文件与网络。这样守护进程、桌面端、控制台可以共享同一套类型而不互相绑死。

## 2. 目录与文件

```text
modules/common/include/klina/common/
  Result.h  Error.h  Json.h  Time.h  Log.h  Uuid.h  StrongId.h  Utf8.h
modules/domain/include/klina/domain/
  Principal.h  ToolCall.h  ToolDefinition.h  ToolInvoker.h  ToolResult.h
  Agent.h  AgentStore.h  AgentTask.h  Conversation.h  Memory.h  Risk.h
  events.h  ids.h
modules/credentials/include/klina/credentials/
  MacKeychainCredentialStore.h  FileCredentialStore.h  UnavailableCredentialStore.h
```

## 3. 关键类型

### 3.1 `Result` 与 `Error`

全仓库统一的返回方式：成功带值，失败带 `Error`（分类 + 消息）。不使用异常穿过
模块边界，也不用 `bool` + 输出参数。调用方必须显式处理失败分支，这让「拒绝」成为
一等公民，而不是被静默吞掉的日志。

### 3.2 强类型 ID

`StrongId` 把 `UserId`、`AgentId`、`ConversationId` 这类标识包装成互不兼容的类型，
避免「把会话 ID 传给了工具参数」这种编译期本可拦住的错误。

### 3.3 `Principal`

表示「谁在请求」：本机用户、桌面端会话、外部 Agent。所有审计、策略与门禁都以它
为键，因此授权判断不会退化成「反正都是本机」。

### 3.4 `ToolCall` / `ToolDefinition` / `ToolResult`

- `ToolDefinition`：工具名、参数 schema、风险等级、所需能力。
- `ToolCall`：一次具体调用，含参数与发起者。
- `ToolResult`：结构化结果 + 错误 + 副作用描述。

三者合起来是 L3 执行器与 L4 大脑之间的唯一语言；桌面端不构造也不执行 `ToolCall`。

### 3.5 `Risk`

风险等级是**声明式**的：工具定义自己声明风险，策略层据此决定是否放行、是否需要
确认。风险判断不写死在调用点，否则每加一个工具都要改一遍门禁。

## 4. 凭据

`credentials` 只回答「怎么存取」，不回答「能不能用」：

| 实现 | 场景 |
| --- | --- |
| `MacKeychainCredentialStore` | macOS 正常路径，凭据落在系统钥匙串 |
| `FileCredentialStore` | 无钥匙串环境（CI、沙箱），文件权限收紧 |
| `UnavailableCredentialStore` | 明确禁用的构建，任何读取都返回失败 |

选择在启动时确定，上层只看到统一接口。凭据值不写日志，也不进入模型上下文。

## 5. 不变量

1. 三个模块都不依赖其它 `modules/*`，层依赖图因此没有环。
2. `domain` 头文件里不出现任何 IO 类型（文件、socket、HTTP）。
3. 任何跨模块交换的标识都是强类型，不用裸 `std::string`。
4. 失败一律走 `Result`，允许向调用方返回诊断文本，禁止吞错。

## 6. 变更约束

`Result`/`Json`/`StrongId` 被全仓库交换，修改时必须同时检查所有模块的公开契约。
