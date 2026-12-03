# L2 安全、记忆与存储：门禁、审计、记忆、落盘

L2 回答三个问题：这次动作**能不能做**、做过的**有没有留下证据**、用户的**记忆存在哪里**。

- 所属层：L2
- 模块：`modules/security` `modules/memory` `modules/storage`
- 图形版：[safety-storage.html](safety-storage.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `security` | 写入门禁、审批、审计、命令日志、急停、权限撤销、分发协调、补偿式恢复账本 | 具体设备协议、UI 呈现 |
| `memory` | 在用户显式同意下写入与检索记忆 | 主动推断、隐式收集 |
| `storage` | SQLite 打开、迁移、各类存储实现 | 业务规则 |

## 2. 目录与文件

```text
modules/security/include/klina/security/
  WriteGate.h  Approval.h  Audit.h  CommandJournal.h  CommandPreparation.h
  DispatchCoordinator.h  EmergencyStop.h  PermissionRevocation.h
  SagaRecoveryLedger.h  Credential.h
modules/memory/include/klina/memory/
  MemoryManager.h
modules/storage/include/klina/storage/
  SqliteDatabase.h  Migrations.h  SqliteStores.h
```

## 3. 写入门禁

一次设备写入必须按固定顺序穿过这些部件，缺一环就拒绝：

```text
ToolCall
  → PolicyEngine（L3：声明式策略，风险与能力判定）
  → WriteGate（L2：最终放行/拒绝）
  → Approval（需要人工确认时挂起）
  → CommandPreparation（生成可复核的命令描述）
  → 工具处理器（真正写设备）
  → Audit + CommandJournal（留证）
```

关键点：

- **`WriteGate` 是唯一的放行点。** 任何处理器都不能自己判断「这次应该没问题」。
- **`Approval` 可以挂起。** 高风险动作先得到用户确认，确认结果落到审计，而不是只存在内存里。
- **`CommandPreparation` 把动作变成可读的命令描述**，用户在批准前看到的是「将要发生什么」，不是「工具名 + 一堆参数」。
- **`Audit` 与 `CommandJournal` 分工不同**：前者是安全事件流水，后者是可重放、可撤销的命令序列。

## 4. 急停、撤销与恢复

| 部件 | 作用 |
| --- | --- |
| `EmergencyStop` | 全局刹车：置位后所有新的写入被拒绝，已排队的写入不再下发 |
| `PermissionRevocation` | 收回某个 Principal 的能力，不必重启进程 |
| `DispatchCoordinator` | 串行化同设备的并发下发，避免命令交叉 |
| `SagaRecoveryLedger` | 多步动作中途失败时，按账本补偿已完成的步骤 |

`saga` 账本记录的是「已执行的补偿动作」，而不是「希望发生的事」。崩溃恢复时读账本，
只补偿确定落地过的部分，不做乐观假设。

## 5. 记忆

`MemoryManager` 的核心约束是**显式同意**：

- 只有用户明确要求「记住这件事」时才写入。
- 每条记忆带来源与时间，可查看、可删除。
- 记忆不是无限上下文：检索按需取回，不把整库塞进提示词。
- 凭据、令牌、密码类内容永远不进入记忆。

## 6. 存储

`SqliteDatabase` 是唯一打开数据库的地方；`Migrations` 用带版本号的迁移推进 schema，
启动时检查版本，落后就迁移，超前就拒绝启动（避免旧二进制写坏新库）。
`SqliteStores` 提供会话、工具调用、代理任务、记忆等具体存储，全部返回 `Result`。

## 7. 不变量

1. 没有经过 `WriteGate` 的设备写入在架构上不存在；绕过它等于引入缺陷。
2. 每一次放行、拒绝、审批都产生审计记录，拒绝也留证。
3. 急停一旦置位，只允许读操作。
4. 数据库迁移只前进不后退；版本超前时启动失败，而不是猜测。
5. 记忆写入需要显式同意，且可删除。

## 8. 变更约束

`WriteGate` 与 `Migrations` 属于高风险变更：修改时必须保持门禁顺序、急停阻断、
撤销生效、迁移幂等与 saga 补偿路径。
