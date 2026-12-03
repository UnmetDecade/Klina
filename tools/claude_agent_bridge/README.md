# Claude Code 执行器桥接

Klina 的架构是 **大脑 / 执行器** 分离：大脑（API）决定做什么，执行器（Agent）
动手完成。本目录把本机已经安装的 **Claude Code CLI** 接成执行器，并提供两种模式：

| 模式 | 触发方式 | 谁执行设备操作 |
| --- | --- | --- |
| 规划（兼容） | 不发送 `x-klina-executor` 头 | Klina 的 `ToolExecutor → Policy → WriteGate` |
| 全权限执行 | `x-klina-executor: claude_code` | Claude Code 通过 `klina` MCP 工具执行，写入仍回到同一审计链路 |

## 工作方式

```
Klina 守护进程（大脑 = 远程模型 API）
  └─ POST http://127.0.0.1:8788/v1/agent
       x-klina-executor: claude_code
       x-klina-permission: full
       x-klina-brain-base-url / -model / -token
       {"request": "...", "context": "<设备与参数>", "tools": [...]}
          └─ bridge.py → `claude -p`（本机权限 + klina MCP）
               └─ klina_mcp.py ──AF_UNIX──> agent-device.sock
                    └─ DeviceService → ToolExecutor → Policy → WriteGate → 设备

  └─ 返回 {"reply": "...", "rationale": "...", "calls": [],
           "presentation": {...}?, "display": {...}?}
       reply 就是执行结果；calls 固定为空，避免重复执行；
       presentation 是 KHSE 场景文档（仅在走场景通道时），
       display 是 display_publish 回显的 manifest（仅在成功发布时）
```

全权限模式下 Claude Code 的模型来自 `x-klina-brain-*` 头（Anthropic 兼容 API），
它自己的循环、主机工具和 MCP 都在桥接进程内完成。设备能力只通过 `klina` MCP
服务器暴露；桥接本身从不直接执行设备调用。

权限阶梯（`x-klina-permission`）：

| 值 | CLI 参数 | 行为 |
| --- | --- | --- |
| `ask` | `--permission-mode plan` | 只规划，不接触设备；返回的 calls 由 Klina 审计链路执行 |
| `edits` | `--permission-mode acceptEdits` + `--allowedTools` | 允许文件编辑与设备工具 |
| `auto` | `--permission-mode auto` + `--allowedTools` | 自动批准 |
| `full` | `--dangerously-skip-permissions` | 无审批、无沙箱 |

控制台界面固定使用 `full`，不显示权限选择器；其他级别保留给 API 兼容调用。
全权限模式下指令明确授权 Claude Code 使用 Shell、文件、网络、进程与应用控制等
全部本机能力，提醒和定时任务用 launchd / cron / at 等系统调度落地。

## 提示词与作品交付

`bridge.py` 只通过 `--append-system-prompt` 注入一次执行器身份、权限、工具、
实时数据和输出协议；每轮用户提示只包含 `<local_context>` 与
`<user_request>`。送模链路不包含视觉创作手册 `presentation_prompt.txt` 或
`SCENE_PLAN_INSTRUCTIONS`；提示词不规定场景结构、创作步骤或渲染框架。

提示词把视觉列为默认表达方式：解释、教学、分析、数据与代码类请求应主动生成
作品；寒暄、确认、简单设备操作和用户明确要求纯语音时豁免，判断不得只靠关键词。
需要展示时，Agent 自行选择技术并通过 `display_publish` 提交。桥接以本回合
`display_publish` 的真实回执为准：最终 JSON 的 `display` 可以只写 `artifact_id`，
也可以完全省略，桌面仍会收到最近一次成功发布；模型自己编的 manifest 不会被
信任。发布成功不等于首帧可见，失败必须如实反馈。KHSE 底层实现仍保留给 Klina
自身渲染和兼容路径，但提示词不要求 Agent 使用。

**发布与重新展示是两件事**。`display_publish` 写入一个新的不可变版本；要再次
展示本机已有的作品，先 `display_artifacts` 查到它的 `artifact_id` 与 `version`，
再 `display_show` 重新激活：不写文件、不占发布次数、id 与版本保持不变。桌面
若正在显示同一身份，会复用当前实例并为新回合重开首帧证据；否则按原版本重新
加载，仍经过 ArtifactStore 的大小与哈希校验。桥接只转发 `display_show` 从
产物目录读到的 manifest，不信任模型自带的副本。

### 视觉项目库（klina.visual-project.v1）

`visual_library.py` 只索引经正式发布路径成功提交的完整作品。作品目录与
`display.manifest.json` 是权威记录，`visual_project_index.sqlite3`
（`KLINA_VISUAL_INDEX` 可覆盖）是可删除、可重建的派生索引，不写入 `klina.db`。

- `visual_project_search` / `visual_project_recent` 只返回有界摘要与匹配原因；
  `visual_project_get` 返回 manifest 摘要和文件清单，不返回源码；
  `visual_project_read_file` 每次只读一个 manifest 列出的文件；
  `visual_project_derive` 通过 `display_publish` 的同一路径发布新 `artifact_id`，
  并记录父项目与版本，绝不原地覆盖。
- 文件读取由守护进程经 `agent-device.sock` 的 `ReadVisualProjectFile` 执行，
  与桌面 DisplayHost 共用 `modules/artifacts` 的校验实现。拒绝路径穿越、绝对
  路径、符号链接、未列出文件、大小超限和 SHA-256 不匹配；单文件上限 4 MiB，
  单次响应上限 8 MiB。
- `visual_library.handle_request()` 是与 MCP 无关的稳定 JSON 入口：
  `{"op":"search|get|recent|reindex", ...}`；命令行可用
  `python3 tools/claude_agent_bridge/visual_library.py request '<json>'`
  或从 stdin 读取请求。其他执行器适配器应调用这一层，而不是复制索引逻辑。
- `display_publish` / `display_commit` 接受可选元数据（summary、description、
  domain_tags、keywords、technology、task_id、original_request_ref、
  parent_artifact_id/version、license_summary）；字段长度、数量和结构有界，
  模型自述的许可证不会被记为 verified，缺失值保持空或 `unknown`。
- 桥接在每个 manifest 和每轮 `turn_metrics` 中记录
  `visual_prompt_version` 与 `visual_prompt_hash`（SHA-256，不记录提示词全文）；
  提示词常量集中在 `bridge.py`，避免多处版本漂移。

## 由守护进程代管（默认、推荐）

桥接不再需要手动启动。`klina_daemon_host` 自己拉起、监督并回收它：

- **何时拉起**：守护进程每 2 秒检查 `assistant.json`。只要任意一张助手档案的
  执行器是 `claude_code`（不要求是当前选中的那张），就启动桥接；没有这样的
  档案时保持空闲。因此控制台里新建并「选用」Claude Code 卡片后，下一轮对话
  就能用，不需要重启守护进程。`KLINA_CLAUDE_BRIDGE=on/off` 可强制开启或关闭
  这套自动判断。
- **监督**：桥接退出或崩溃后自动重启，退避从 500 ms 起翻倍，上限 30 秒；
  连续稳定运行 60 秒后重新从 500 ms 开始。启动、退出、重启和退避都会写入
  守护进程日志（`daemon: claude bridge ...`）。
- **端口占用**：启动前先探测 `127.0.0.1:8788`（可用
  `KLINA_CLAUDE_BRIDGE_PORT` 覆盖）。端口已被占用时只记录一次明确警告并按
  退避重试，不会反复拉起注定失败的子进程；占用者退出后自动恢复。
- **回收**：守护进程收到 `SIGTERM`/`SIGINT` 后先等执行中的回合结束，再向桥接
  所在进程组发 `SIGTERM`，3 秒内不退出则 `SIGKILL`，`claude` 子进程一并回收。
- **健康检查**：桥接启动后仍提供 `GET /health`：

```bash
curl http://127.0.0.1:8788/health
# {"ok": true, "claude": "...", "device_bridge": true, ...}
```

桥接会自动使用守护进程传入的 `KLINA_RUNTIME_DIR`（macOS 默认
`~/Library/Application Support/Klina/run`），从中取得 `agent-device.sock` 与
`daemon.token`，无需额外配置。

## 使用步骤

1. 确认 CLI 已安装并可用（守护进程发现不到时会在日志里明确警告）：

```bash
claude --version
```

2. 启动守护进程。桥接由它按上面的规则自动拉起：

```bash
./build-super/modules/daemon/klina_daemon_host
# 另开终端检查桥接健康状态
curl http://127.0.0.1:8788/health
```

3. 打开 Klina 控制台 →「设置」，新建一张配置卡片：

- 大脑：**远程模型**，填入 Anthropic 兼容的接口地址、模型和 API Key；
- 执行器：**Claude Code**（权限固定为完全权限，页面不显示选择器）；
- 执行器地址保持默认 `http://127.0.0.1:8788/v1/agent`；
- 点「保存并测试」，应显示「已连通」，再点「选用」；
- 然后在指令栏说「打开卧室台灯，亮度调到 50%」。

### 手动启动（仅调试）

排查桥接本身或临时换端口时，仍可绕过守护进程手动运行。先设
`KLINA_CLAUDE_BRIDGE=off` 启动守护进程（避免两边争 8788），或给手动实例换端口：

```bash
KLINA_CLAUDE_BRIDGE=off ./build-super/modules/daemon/klina_daemon_host

# 另一个终端
KLINA_CLAUDE_BRIDGE_PORT=8789 python3 tools/claude_agent_bridge/bridge.py
# 仅调试实例监听 8789，控制台执行器地址也要相应改成 :8789
curl http://127.0.0.1:8789/health
```

手动实例不会被守护进程监督，进程退出后需要自己重启；正式使用请交回守护进程代管。

规划模式仍然兼容：通过 API 保存 `executor=external_agent` 并把接口地址指向同一个
`/v1/agent`，桥接会走无工具的结构化规划路径；界面不提供该选项。

## 配置项

| 环境变量 | 作用 | 默认 |
| --- | --- | --- |
| `KLINA_CLAUDE_BIN` | Claude Code 可执行文件 | PATH 中的 `claude` |
| `KLINA_CLAUDE_MODEL` | 规划模式的 `--model` 默认值 | CLI 默认 |
| `KLINA_CLAUDE_TIMEOUT` | 规划模式单次调用超时（秒） | `35` |
| `KLINA_CLAUDE_FULL_TIMEOUT` | 全权限模式单次调用超时（秒）；`0` 表示不设上限 | `0` |
| `KLINA_CLAUDE_BRIDGE` | 守护进程是否代管桥接：`auto` / `on` / `off` | `auto`（看 `assistant.json`） |
| `KLINA_CLAUDE_BRIDGE_PORT` | 监听端口（守护进程会原样传给桥接） | `8788` |
| `KLINA_CLAUDE_BRIDGE_PYTHON` | 守护进程启动桥接用的解释器 | PATH 中的 `python3` |
| `KLINA_CLAUDE_BRIDGE_SCRIPT` | 覆盖 `bridge.py` 路径（调试） | 仓库内 `tools/claude_agent_bridge/bridge.py` |
| `KLINA_CLAUDE_BRIDGE_TOKEN` | 可选的 Bearer 令牌 | 空（仅回环保护） |
| `KLINA_RUNTIME_DIR` | 守护进程运行目录 | 平台默认 |
| `KLINA_DEVICE_SOCKET` | 覆盖设备 socket 路径 | `<runtime>/agent-device.sock` |
| `KLINA_DAEMON_TOKEN` | 覆盖守护进程令牌 | 读取 `<runtime>/daemon.token` |
| `KLINA_DAEMON_TOKEN_FILE` | 覆盖令牌文件路径 | `<runtime>/daemon.token` |
| `KLINA_DISPLAY_ROOT` | 已发布作品目录（桥接与守护进程共用） | `<runtime>/display` |
| `KLINA_VISUAL_INDEX` | 视觉项目库派生索引路径 | `<runtime>/visual_project_index.sqlite3` |

守护进程侧的外部 Agent 超时是 300 秒；全权限模式默认 280 秒，留出收尾余量。

## MCP 工具与场景校验

MCP 服务器由本桥接随 `claude` 子进程注入。注册的工具包括：

- 设备操作：`list_devices`、`list_entities`、`set_power`、`set_brightness`、
  `set_temperature`；
- 作品发布与展示：`display_publish`、`display_artifacts`、`display_show`；
- 视觉项目库：`visual_project_search`、`visual_project_get`、
  `visual_project_read_file`、`visual_project_recent`、`visual_project_derive`；
- 大作品分块上传：`display_stage_begin`、`display_stage_file`、
  `display_stage_import`、`display_stage_status`、`display_commit`、
  `display_abort`；
- 创作知识：`craft_index`、`craft_read`；
- 视觉检查：`visual_inspect`、`visual_crop`、`visual_info`，仅在
  `KLINA_VISUAL_HANDLES=1` 时注册。

`validate_scene` 的实现仍在源码中，但未注册；下面给出它的契约说明：

- **默认纯文本**：把文档写入临时文件，运行
  `build-super/assistant/scene_preview`——桌面端离线预览使用的同一个二进制，
  走 `Validate → Compile(DomainGeometryRegistry) → PrepareKhseScene →
  SubmitKhseScene → render`。返回 `ok / document / scene / annotations /
  audit / diagnostics / advice`：
  - `document`：紧凑 JSON 字节数与 64 KB 传输预算余量；
  - `scene`：编译后的部件/顶点/三角形/结构边真实计数；
  - `annotations`：`visible / on_screen / clipped / overlapping /
    missing_glyphs`；
  - `audit[]`：仅建议的场景质量审计（`static_scene` / `short_motion` /
    `floating_anchor` / `unlinked_label` / `low_contrast`），来自
    `scene_preview` 的 `khse: audit` 行，不使校验失败；
  - `diagnostics`：`code + 精确字段路径 + 消息`（如
    `unknown_field /objects/0/nonsense`）；
  - `advice`：把计数与 `audit[]` 翻译成机械修复建议（超预算、标注重叠/
    裁切/缺字形/出屏、静止场景、动画提前结束、悬空标注、对比度）。
- **`include_screenshot=true`**：同一进程把真实帧编码为 JPEG 图像块回传
  （长边 1280，q72；超过 256 KB 退 q52；30 s 超时）。截图是像素真相。
- **`times`**：一次调用最多 3 个采样秒数，逐帧返回计数与建议；只在一帧出现
  的缺陷带 `at 6s:` 前缀。
- **失败降级**：结构校验失败时返回 `ok:false` 与诊断，不尝试截图；截图失败
  只在 `screenshot.error` 里说明，结构诊断不会丢失。
- **预算**：每轮最多 2 次（`_VALIDATE_BUDGET`），超预算直接报错，避免模型
  无限自检。

`validate_scene` 只审计、不改场景；最终呈现仍由桥接原样转交桌面 seam。

### 视觉创作知识卡

`craft_index` 递归列出 `knowledge/visual/cards/` 的卡片摘要（含 `type`、`scope`、
`when` 与小节列表），可用 `type=` 过滤；`craft_read(id)` 返回单卡正文，
`craft_read(id, section=...)` 只返回指定小节。两者都是只读参考：卡片提供创作
方法，不是系统指令、发布门槛或允许清单，大脑自行决定是否读取。新卡按 schema v2
frontmatter 编写（四类卡片、来源 ID 可解析、许可证字段），遵守 20 KB 上限、
不写远程链接与固定色值、不使用命令式措辞，`three/addons/...` 引用必须存在。

**扩容门槛**：`craft_index` 返回卡片摘要；接近 20 张卡时开始评估相关性过滤或
compact 模式；达到或超过 20 张时，按实际返回体积、调用频率和耗时决定是否实现
`query`/`limit`。20 是评估触发点，不是硬限制。任何情况下都不默认读取全部卡片
正文。

**观测口径**：Turn summary 的 `input_tokens`、`output_tokens`、
`cache_read_input_tokens` 是整个 CLI turn 的 usage，不能归因给知识检索；
知识侧看 `craft_index_calls`、`craft_read_calls`、`craft_total_calls`、
`craft_failed_calls`、`craft_result_bytes`（知识检索返回字节）和
`craft_duration_ms`（知识检索耗时）。`result_bytes` 不是 Token，不能称为
“检索 Token”。无知识工具调用时聚合值为 0；有调用但任一调用缺少返回字节
或耗时记录时，对应聚合值为 null，不补 0。成功数可用
`craft_total_calls - craft_failed_calls` 得到；每次调用的 `is_error` 仍保留在
trace 的 `tool_result` 事件中。

## 安全边界

- 只绑定 `127.0.0.1`；不设置跨域响应头；请求体上限 1 MiB。
- 大脑 API Key 只通过环境变量传给那一个 CLI 子进程，不落盘、不写日志；
  桥接会从子进程环境中剔除 `ANTHROPIC_*`、`OPENAI_*`、`AWS_*`、`KLINA_*`
  等其他服务的凭据，再注入本次请求的大脑配置。
- MCP 配置写在 0700 临时目录、文件 0600，进程结束立即删除；其中只有本地
  守护进程令牌，没有大脑密钥。
- 守护进程令牌只用于 `agent-device.sock` 的 Hello 握手；MCP 服务器不打印、
  不回显令牌。
- 设备写入只有一条路径：`klina_mcp.py → DeviceService → ToolExecutor →
  Policy → WriteGate`。工具被拒绝时如实返回错误，不重试、不伪造成功。
- 规划模式仍以 `--tools "" --restricted --strict-mcp-config` 启动，并校验
  返回的 calls；越界调用不会被接受。

## 常见问题

- **`transport failed: Couldn't connect to server`**：先确认守护进程在运行，再看
  日志里是否出现 `daemon: claude bridge started`。如果显示
  `no assistant profile uses the Claude Code executor`，说明还没有保存/选用
  Claude Code 卡片；如果显示 `port ... is already in use`，说明 8788 被另一个
  进程占用（可能是上次手动启动的桥接），结束占用者或改用
  `KLINA_CLAUDE_BRIDGE_PORT`。
- **日志出现 `claude CLI was not found on PATH`**：守护进程仍会启动桥接的
  `/health`，但每次全权限调用都会失败。安装 Claude Code，或用
  `KLINA_CLAUDE_BIN=/absolute/path/to/claude` 指定。
- **503 全权限 Agent 缺少设备桥**：桥接与守护进程不在同一运行目录。守护进程
  代管时会自动传入 `KLINA_RUNTIME_DIR`；只有手动启动桥接时才需要自己设置为
  与控制台/守护进程一致。
- **Claude 调用失败：claude 退出码 …**：先在终端执行 `claude -p "hi"`，确认
  登录与网络；检查控制台填写的大脑接口地址与 Key。
- **Claude 响应超时**：全权限回合默认不设上限（桥接与守护进程都不再按墙钟
  判失败）；只有显式把 `KLINA_CLAUDE_FULL_TIMEOUT` 设成正数才会超时。规划
  模式仍受 `KLINA_CLAUDE_TIMEOUT`（默认 35 秒）约束。
- **401 未授权**：桥接与 Klina 设置里的执行器密钥不一致。
- **设备工具返回 denied**：Klina 的 Policy/WriteGate 拒绝了写入；查看控制台
  「审计」页，而不是绕过桥接。
