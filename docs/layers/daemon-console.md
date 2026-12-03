# L6 守护进程与控制台：执行宿主与本地网页视图

L6 把下面所有层装配成两个常驻进程：`klina_daemon_host` 负责执行，`klina_console_host`
负责只读查询、受控操作与视觉项目生命周期（元数据）写入。

- 所属层：L6
- 模块：`modules/daemon` `modules/console`
- 图形版：[daemon-console.html](daemon-console.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 模块 | 负责 | 不负责 |
| --- | --- | --- |
| `daemon` | 服务生命周期、IPC 处理、设备服务、大脑后端装配、桥接监管 | 具体工具语义、UI |
| `console` | 本地 HTTP 服务、查询视图、受控操作、视觉生命周期 IPC、守护进程拉起 | 直接执行设备写入、直接写视觉索引 |

## 2. 目录与文件

```text
modules/daemon/include/klina/daemon/
  DaemonService.h  DaemonIpcHandler.h  DeviceService.h
  AssistantBackends.h  BridgeSupervisor.h
modules/console/include/klina/console/
  ConsoleServer.h  ConsoleQueries.h  ConsoleAssets.h  ListQuery.h
  DeviceClient.h  HomeConnection.h  DaemonLauncher.h
```

## 3. `DaemonService` 的装配顺序

启动顺序是有意义的，先就绪的必须真就绪：

```text
1. RuntimePaths           确定套接字与令牌位置
2. storage                打开 SQLite、跑迁移（版本超前则退出）
3. security               加载急停状态、审计、命令日志
4. tools / home           注册工具与设备适配器
5. intelligence / agents  装配大脑与代理
6. BridgeSupervisor       拉起外部大脑桥接（如配置）
7. DaemonIpcHandler       开始监听 daemon.sock 与 agent-device.sock
8. DeviceService          就绪后对外提供短链设备操作
```

第 2 步失败就退出，不带着半初始化的数据库跑起来；这是「宁可不起，不可错起」。

## 4. 守护进程里的两个入口

| 入口 | 路径 | 特点 |
| --- | --- | --- |
| 完整回合 | `daemon.sock` | 走 `AssistantEngine`，可能包含工具调用与场景生成 |
| 设备短链 | `agent-device.sock` | 单次设备操作与视觉生命周期 IPC，不排队等长回合 |

`DeviceService` 提供设备短链；它依然经 `ToolExecutor`，只是绕开长回合的调度队列。
视觉生命周期也在设备 socket 的允许列表里，但它不是设备工具，不进入 `ToolExecutor`。

## 5. 大脑后端与桥接

`AssistantBackends` 汇总可用的脑：本地模型、远程模型、外部 Agent。选择规则来自
`AssistantConfig`，失败时不静默切换到另一个，而是报告哪一个不可用。

`BridgeSupervisor` 负责外部大脑桥接进程的生命周期（见 L9）：启动、健康检查、
异常退出后按策略重启或放弃，并把状态反映到回合错误里。

## 6. 控制台

控制台是本地网页：查询默认只读，写入只有受控通道（设备操作、配置簿、视觉生命周期）。

- `ConsoleQueries` 提供查询：会话、工具调用、审计、记忆、设备状态；数据库连接只读。
- `ConsoleAssets` 提供文件与派生索引投影：视觉项目索引、静态资源包、知识卡、
  显示状态与测试报告。视觉索引正常时用 `SQLITE_OPEN_READONLY` 打开；系统 SQLite
  在最后写者关闭并删除 `-shm` 后无法从只读句柄挂载 WAL，此时用
  `SQLITE_OPEN_READWRITE` + `PRAGMA query_only = 1` 重开一次以重建 `-shm`，只读
  项目行、不做迁移或修复。
- Test Center 数据接口 `GET /api/tests` 只读列出
  `$KLINA_RUNTIME_DIR/test-reports/*.json` 中 `klina.test-report.v1` 格式的报告：
  环境、命令、PASS/FAIL/SKIPPED/NOT_AVAILABLE 计数和失败摘要。目录缺失、文件损坏
  或 schema 不符都显示为不可用，不会当成通过。
- “测试中心”页只读展示这些报告，点击行可查看环境、套件、命令与失败详情；页面
  不提供运行测试的按钮。Console 不执行测试，报告由
  `tests/run_tests.py --publish` 显式发布。
- `ConsoleServer` 只监听本机回环地址。
- `HomeConnection` / `DeviceClient` 在用户明确操作时发受控请求——这些请求同样走
  守护进程的 `ToolExecutor`，控制台不是第二条执行路径。
- `DaemonLauncher` 让控制台能在守护进程未运行时按需拉起它。

### 6.1 视觉项目生命周期

归档、回收站与恢复只改索引里的生命周期元数据，不动作品文件：

| 环节 | 行为 |
| --- | --- |
| 存储 | `visual_project_index.sqlite3` 中的 `lifecycle` 与 `lifecycle_operations` 表；`projects.lifecycle_state` 是同一次同步写出的读缓存 |
| 重建 | `reindex()` 重写 `projects` 后会从生命周期表刷新读缓存，因此重建索引不会清除归档/回收站状态 |
| 状态机 | `active → archived → trashed`；`restore_from_trash` 回到移入前状态；非法转换 `invalid_state`，期望状态不符 `state_conflict`，重复幂等键 `idempotency_conflict` |
| 写入路径 | Console `POST /api/visual-projects/{id}/lifecycle` → `DeviceClient` → `IpcKind::VisualProjectLifecycle`（只允许设备 socket）→ `AssistantBackends` → Bridge `POST /v1/visual/lifecycle` → `VisualProjectLibrary` |
| 唯一写者 | Python `visual_library` 是生命周期表的唯一写者；Console、daemon 与 bridge 都不直接写该 SQLite |
| 删除 | 没有 `purge`；永久删除保持 blocked，等待 `ArtifactStore` 提供隔离区 |

生命周期不是设备操作，因此不经过 `ToolExecutor`；它仍走类型化 IPC，且每次操作都有
审计行与幂等键，不能从 Console 直接触碰作品文件。

### 6.2 回答后行为（experience）

“回答结束后：标准待机 / 自由探索”是桌面端策略，但设置页在 Console。它复用既有的
配置簿与文件通道，没有新增执行路径：

| 环节 | 行为 |
| --- | --- |
| 读取 | `GET /api/assistant/settings` 的 `experience` 块：模式、revision、超时、灵敏度、速度、冲刺、反转 Y、碰撞开关 |
| 写入 | `POST {"action":"experience", ...}` 校验类型与范围；非法值返回 `invalid_experience`，不写配置 |
| 持久化 | 与外观共用 `assistant.json`；配置簿 revision 单调递增，重启后保持 |
| 回执 | 桌面端应用后写 `experience_applied.json`（revision、mode、心跳）；Console 读它显示三种状态 |
| 状态 | 新鲜且 revision/mode 匹配 = 已生效；超过 15 s 无心跳 = 未连接（“设置已保存，桌面端下次连接时生效”）；revision 不匹配 = 已连接但未应用 |

设置只改变**下一次回答结束**的行为；正在说话的回合一概不打断。开启探索而当前空闲时
不会凭空造场景；没有场景的回答仍回到标准待机。

## 7. 不变量

1. 数据库未就绪不监听套接字。
2. 控制台不直接写设备；所有写入经守护进程。
3. 大脑不可用就报错，不偷偷换一个。
4. 桥接进程的状态必须能被回合结果反映，不能「看起来在工作」。
5. 套接字与令牌的路径只有 `RuntimePaths` 一处定义。
6. 视觉生命周期只经 `VisualProjectLifecycle` 写入，Console 不直接写
   `visual_project_index.sqlite3`。

## 8. 变更约束

守护进程启动顺序、IPC 分发、设备短链与控制台查询必须保持现有语义，控制台不能
绕过执行器。`klina_daemon_host` 与 `klina_console_host` 是这两个模块的可执行目标。
