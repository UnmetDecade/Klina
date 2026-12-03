# Klina

Klina 是一个 macOS 优先、本地运行的模块化单体智能助手。桌面端负责呈现与交互，
守护进程负责唯一的工具执行路径，全部能力默认离线运行。

桌面呈现层使用 KHSE 三维场景引擎；场景文档经过校验与编译后，由全息渲染器
输出 3D 场景帧，线框、实体面与透明外壳可以逐物体混用。所有能力默认在本机运行，
设备写入与外部 Agent 调用都需要显式配置。

## 架构概览

```text
assistant/            桌面呈现（GLFW/OpenGL 全息 HUD、交互会话、语音前端）
modules/common        基础类型、Result、JSON、时间、日志
modules/domain        纯领域契约（Principal、ToolCall、Agent、计划、结果）
modules/security      审计、命令日志、Emergency Stop、权限撤销、写入门禁
modules/tools         PolicyEngine、ToolRegistry、ToolExecutor、MCP client
modules/home          设备模拟器与（可选、默认关闭的）HA 传输
modules/home_tools    home.* 工具处理器
modules/agents        Agent 注册表、调度器、运行时、自动化与安防 Agent
modules/intelligence  大脑/执行器框架、LLM 网关、上下文与规划（本地模型 / 远程模型 / 外部 Agent）
modules/memory        显式同意的本地记忆
modules/storage       SQLite（schema v1–v5）与会话/消息/记忆持久化
modules/protocol      客户端事件与任务快照编解码
modules/ipc           版本化信封、UDS 传输与鉴权
modules/artifacts     manifest/路径/符号链接/大小/SHA-256 的统一校验（桌面与守护进程共用）
modules/client        桌面客户端契约
modules/client_ipc    守护进程客户端（非阻塞、断线重连、快照重同步与周期对账）
modules/daemon        守护进程服务、IPC 处理、daemon host
modules/console       本地网页控制台（只读数据视图 + 受控设备操作 + 视觉项目生命周期）
modules/credentials   凭据存储与平台实现
class-opengl          渲染引擎源码（上游 Class-OpenGL，MIT；随仓库以普通文件分发）
```

## 作品呈现

桌面舞台接受两种作品：

```text
Agent 自建 HTML/Three.js ──► display_publish ──► 制品清单 ──► DisplayHost
大脑回传 KHSE 场景文档 ──► Validate ──► Compile ──► PrepareKhseScene
        ──► SubmitKhseScene ──► 3D 帧（线框/实体/透明混合，无纹理、无 2D 插画）
```

- 外部大脑的默认路径是自行编写 Web 作品并用 MCP `display_publish` 发布；Klina
  只做安全接收、托管与呈现，不提供预置素材库、模型库或场景模板；创作知识只
  通过只读卡片供大脑自行取用。
- 已发布作品由 Visual Project Library 提供跨模型检索与复用：索引从
  `display.manifest.json` 重建，不是第二份作品仓库。Agent 用
  `visual_project_search/get/read_file/recent/derive` 按需查看与派生，复用与否
  由大脑决定；读取文件由守护进程按 manifest 允许列表重新校验路径、符号链接、
  大小和 SHA-256。
- DisplayHost 用 Prepare → Activate → Retire → Dispose 管理实例：候选页先隐藏
  加载，首帧到达才替换旧画面；崩溃最多重载 1 次后显式失败。生命周期事件与累计
  资源计数由桌面写入 `display-lifecycle.jsonl`；`display_cycle` 在目标环境执行
  10 次预热加 100 次加载/显示/销毁循环并输出 JSON 报告。
- 第三方素材必须随作品清单逐项记录名称、来源、许可证、版本和 SHA-256，状态始终
  是 `unverified`；Klina 只做记录，不把“已收录”冒充为“已核实可分发”。
- KHSE 是引擎内部能力：唯一运行时在 `assistant/frontend/khse`，唯一的场景渲染在
  `assistant/frontend/hologram`。场景文档仍会被校验与渲染，但 `scene_capabilities`、
  `validate_scene`、`scene_patch`、`scene_edit`、`scene_convert` 不作为 Agent 工具暴露。
- 场景预算：文档 256 KB（传输 64 KB）、256 个对象、128 段动画、64 个关键帧、
  32 个标注、16 个镜头、128 个事件。拒绝即诊断，不退化成 2D。

固定的写入路径：

```text
schema → Principal/TaskContext → 规范化/指纹 → 日志查询
→ Stop/撤销/门禁预检 → Policy → PREPARED 审计
→ DispatchPermit → TryBeginSend → handler → RESULT 审计
```

Agent、MCP、外部 Agent 与全权限执行器都不能绕过 `ToolExecutor` + `PolicyEngine`；
执行器只决定“要做什么”，设备写入始终回到同一条审计链路。

## 构建

模块构建（不含渲染与桌面）：

```bash
cmake -S . -B build-modules -DCMAKE_BUILD_TYPE=Debug \
      -DKLINA_BUILD_RENDERING=OFF -DKLINA_BUILD_ASSISTANT=OFF
cmake --build build-modules -j
```

完整构建（桌面 + 渲染）：

```bash
cmake -S . -B build-super -DCMAKE_BUILD_TYPE=Debug
cmake --build build-super -j
```

`class-opengl` 依赖的 GLFW/GLM 由 CMake FetchContent 获取。离线环境可预先准备源码并设置
`FETCHCONTENT_SOURCE_DIR_GLFW` / `FETCHCONTENT_SOURCE_DIR_GLM`。

离线 HA 传输构建（**默认关闭，且不授权真实写入**）：

```bash
cmake -S . -B build-ha -DCMAKE_BUILD_TYPE=Debug \
      -DKLINA_BUILD_RENDERING=OFF -DKLINA_BUILD_ASSISTANT=OFF \
      -DKLINA_BUILD_HA=ON
cmake --build build-ha -j
```

## 运行

桌面端默认与本地守护进程共用同一个助手。只要运行时目录里存在 `daemon.sock` 与
`daemon.token`（通常由控制台启动守护进程），桌面端的每一轮对话、设备写入与
审计都交给守护进程；网页控制台和桌面端因此是同一个助手的两块界面：

```bash
KLINA_RUNTIME_DIR=/tmp/klina-run ./build-modules/modules/daemon/klina_daemon_host
KLINA_RUNTIME_DIR=/tmp/klina-run ./build-super/assistant/klina_assistant
KLINA_RUNTIME_DIR=/tmp/klina-run ./build-super/modules/console/klina_console_host
```

没有守护进程时自动退回进程内演示后端（模拟器，不写真实设备）；`KLINA_BACKEND=inprocess`
或 `demo` 强制进程内，`KLINA_BACKEND=daemon` 强制守护进程。桌面端与守护进程必须
使用同一个 `KLINA_RUNTIME_DIR`。鼠标指针默认可见，`KLINA_HIDE_CURSOR=1` 可恢复
隐藏指针（录屏用）。

守护进程的 `SubmitTurn` 现在在任务持久化受理并进入有界队列后立即返回（带
`TurnAccepted` 与 `TurnHandle`），不再等待模型或工具执行完成；执行由 worker 池
完成，等待队列上限 64，队列满时返回 `Unavailable`。客户端通过 `PollEvents` 与
`GetTaskSnapshot` 观察终态。默认 1 个 worker，保证当前进程内的提交顺序；配置更多
worker 后只保证不同会话可并行，同一会话的顺序不保证。启动顺序固定为：先恢复未完成
任务（标记 `RecoveryRequired`，不重放工具调用），再启动 worker，最后开放 IPC。
设置 `KLINA_DAEMON_SYNC_TURNS=1` 可回退到同步执行（`worker_count=0`），用于故障
排查和回滚。

离线语音模拟（无麦克风；键盘始终可用）：

```bash
KLINA_VOICE_SIM=1 KLINA_EXIT_AFTER=8 ./build-super/assistant/klina_assistant
```

桌面端真实语音：`assistant/speech_helper` 是一个签名 .app（Speech 框架，on-device
zh-CN），通过 Unix socket 把识别文本送入桌面。按 `SPACE` 唤醒后直接说命令，或说
「嘿，克琳娜」；语音合成默认使用 Kokoro zf_001（中文女声，`tts/.venv`），
桌面端启动时预热的常驻进程 `tts/server.py` 只加载一次模型，第一句回答也立即开播；未安装时
自动退回 macOS `say` 的 Tingting。`KLINA_MIC=0` 关闭麦克风，
`KLINA_TTS_ENGINE=say` 强制使用系统语音。

语音识别依赖 macOS 的 Siri 与听写：需在「系统设置 → 键盘 → 听写」打开听写，
并在「Siri 与 Spotlight」启用 Siri。未开启时桌面端日志会给出一次中文提示
（`ASR_RECOGNITION_ERROR: Siri and Dictation are disabled`），此时麦克风通路
不可用，键盘与网页控制台不受影响。

### 对话助手（大脑 / 执行器）

助手拆成两层，接口在 `modules/intelligence/include/klina/intelligence/AssistantEngine.h`：

- **大脑（API）**：决定做什么。可选本地模型或远程模型；
- **执行器（Agent）**：动手完成。可选内置执行器（只返回调用，由
  `ToolExecutor → Policy → WriteGate` 执行）或 Claude Code（本机全权限 Agent，
  自己完成循环，设备操作仍通过 MCP 回到同一条审计链路）。

新的大脑或执行器只需实现 `IAssistantBrain` / `IAgentExecutor` 并在设置中选择，
调用方不变；这是为以后更强的 Agent / AGI 预留的扩展点。没有确定性规则规划器。

大脑的两种选择：

- **本地模型**：OpenAI 兼容 `/chat/completions`（Ollama、llama.cpp、Qwen 等），可完全
  离线。默认 `http://127.0.0.1:11434/v1` + `qwen2.5:7b`。
- **远程模型**：Anthropic 兼容 Messages（DeepSeek、Claude）。默认
  `https://api.deepseek.com/anthropic` + `deepseek-chat`，需要 API Key。

外部 Agent 的 HTTP 契约 `{request, context, tools} → {reply, rationale, calls}`
（返回调用仍经本地目录与 `ExternalAgentAdapter` 校验）保留在配置层，供旧配置和
后续扩展使用，但不在界面选项中。

「设置」页是一组配置卡片，每张卡片是一套完整的大脑 + 执行器组合，可以新建、
编辑、选用、删除；点「选用」后下一轮对话立即使用该卡片，无需重启守护进程。
新建卡片默认 `permission=full`，界面不提供权限选择。没有网页设置时，
守护进程只保留远程模型的无界面回退：

```bash
KLINA_LLM_BASE_URL=https://api.deepseek.com/anthropic \
KLINA_LLM_MODEL=deepseek-chat \
KLINA_LLM_API_KEY_FILE=/path/to/llm.key \
KLINA_RUNTIME_DIR=/tmp/klina-run \
./build-ha/modules/daemon/klina_daemon_host
```

- `llm.key` 必须是 `0600`；也可用 `KLINA_LLM_API_KEY`、`ANTHROPIC_API_KEY` 或
  `KLINA_LLM_AUTH_TOKEN`（Bearer）。密钥不写日志、不进数据库、不进模型上下文。
- 默认端点为 `https://api.anthropic.com`，默认模型 `claude-opus-5-5`；DeepSeek 等
  兼容端点会自动使用 `deepseek-chat`，也可显式指定。
- 未配置任何后端时，回复是明确的「缺少助手服务」，不会伪造回答。
- 无界面调用：

```bash
KLINA_RUNTIME_DIR=/tmp/klina-run ./build-ha/modules/client_ipc/klina_say "打开电风扇"
```

#### 让本机 Claude Code 接管

仓库自带 `tools/claude_agent_bridge/bridge.py`，把本机的 `claude` CLI 接成
执行器。**桥接由守护进程代管**：不需要手动启动，守护进程会按 `assistant.json`
里是否存在 `executor=claude_code` 的助手档案自动拉起、崩溃后带退避重启、
退出时回收。控制台里新建并「选用」Claude Code 卡片后，下一轮对话即可用，
无需重启守护进程。它支持两种模式：

- **全权限执行器**（推荐）：Claude Code 作为 Agent 自己规划并执行，模型来自
  设置里的远程模型；设备工具由 `klina_mcp.py` 暴露，写入经
  `agent-device.sock → DeviceService → ToolExecutor → Policy → WriteGate`；
- **规划兼容模式**：Claude 只输出 `{reply, rationale, calls}`，由 Klina 校验并执行。

```bash
# 1. 启动守护进程（桥接随它自动启动/监督/回收）
./build-super/modules/daemon/klina_daemon_host
# 另开终端检查桥接健康状态（仅监听 127.0.0.1:8788）
curl http://127.0.0.1:8788/health

# 2. 控制台「设置」→ 新建卡片 → 大脑: 远程模型（地址/模型/API Key）
#    → 执行器: Claude Code →「保存并测试」显示「已连通」→「选用」
```

`KLINA_CLAUDE_BRIDGE=on|off` 可强制开启或关闭代管（默认 `auto` 看配置）。
守护进程日志以 `daemon: claude bridge ...` 记录启动、退出、重启与端口占用；
`claude` CLI 不在 PATH 时会给出明确警告（可用 `KLINA_CLAUDE_BIN` 指定）。
调试时仍可手动运行 `python3 tools/claude_agent_bridge/bridge.py`，说明见
[tools/claude_agent_bridge/README.md](tools/claude_agent_bridge/README.md)。

界面固定使用完全权限，映射到 CLI 的 `--dangerously-skip-permissions`，并开放
Shell、文件、网络、进程与应用控制等全部本机能力；提醒与定时任务由执行器用系统
调度（launchd / cron / at）落地。权限阶梯 `规划后执行 / 允许编辑 / 自动 / 完全权限`
仍保留在配置与 API 层，供兼容调用使用。全权限模式下大脑 Key 只通过
环境变量传给那一个 CLI 子进程，MCP 配置 0600 且用后即删。可选
`KLINA_CLAUDE_BRIDGE_TOKEN` 作为桥接的 Bearer 令牌（填入卡片“执行器密钥”），
`KLINA_RUNTIME_DIR` 由守护进程原样传给桥接。

本地网页控制台（独立进程；数据视图只读，设备操作经守护进程执行；视觉归档/回收站
只改索引元数据，作品文件保留且不提供永久删除）：

```bash
# 与守护进程共用运行时目录（数据库、套接字与令牌状态都从这里取）
KLINA_RUNTIME_DIR=/tmp/klina-run ./build-super/modules/console/klina_console_host
# 浏览器打开 http://127.0.0.1:8787/

# 自定义数据库 / 端口 / 不自动打开浏览器
./build-super/modules/console/klina_console_host \
    --db /path/to/klina.db --port 8787 --no-open
```

- 数据视图以 `SQLITE_OPEN_READONLY` + `PRAGMA query_only` 读取同一个 `klina.db`，
  只有 `SELECT`/`PRAGMA`，不存在数据库写路由；
- 「设备」页的开关与亮度不写数据库：面板用运行时目录里的 IPC 令牌连接守护进程 UDS，
  请求进入 `ToolExecutor → Policy → WriteGate → HA`，令牌不进入浏览器；
- 只绑定回环地址（非 `127.0.0.1` 直接拒绝）；控制请求要求同源 JSON；
- 「设备」页按 HA 的区域分组：区域名来自 HA 区域注册表（只读 `/api/template` 查询，
  60 秒缓存，失败时回落到实体属性），每张卡片显示域图标、开关态、亮度/风速与
  风扇档位；点开卡片是 HA 风格的详情面板（大号百分比 + 竖向调光滑杆 + 电源开关）；
- 设备状态每次列表都会在 1 秒窗口外重新读取 HA `/api/states`，因此在 HA 里直接
  改动的设备会在一两次自动刷新内出现在控制台，不需要手动「从 HA 刷新」；
- 「Home Assistant」实体表保留全部实体（区域 / 域 / 状态 / 设备类别，包含只能查看的
  传感器），可按任意字段过滤；
- 展示任务、两阶段审计、命令与尝试证据、会话消息、显式记忆、发现设备与状态，每 2.5 秒刷新；
- 数据库默认取运行时目录下的 `klina.db`，可用 `KLINA_DB_PATH` 或 `--db` 覆盖；
  `--db` 只改数据库路径，守护进程在线状态仍来自 `KLINA_RUNTIME_DIR`；
- 守护进程未启动时数据页仍可打开；设备页会给出配置提示。

### 在网页里配置助手与 API

对话默认只走语音：桌面端全息界面唤醒后说话即可。网页控制台顶部的输入框保留为
文本输入入口——提交的轮次走同一条守护进程链路，由全息界面接管并朗读，但页面不
显示常驻的对话/回复面板；任务、审计和完整会话记录仍在控制台查看。

- 助手按「设置」选择的大脑与执行器工作：复合指令可生成有序的
  `home.turn_on → home.set_brightness`，每次设备调用都经过
  `ToolExecutor → Policy → WriteGate`；
- 「外观与声音」卡片可切换中文女声
  （`zf_001` 默认，另有 `zf_004` / `zf_017` / `zf_027`）；卡片没有保存按钮，改动即写入，
  桌面端约 1 秒内生效，
  无需重启；设置写入运行时目录 `assistant.json` 的 `appearance` 字段；卡片里的
  「全息细节」可分别开关核心光晕、高光核心、横向亮线、竖向光柱与能量射线；
- 控制台与桌面端连接同一个守护进程：桌面端的每一轮对话都会出现在控制台的会话与
  任务里，两边共享同一套审计；
- 普通问答直接由模型回答，不会因为“看起来像家居指令”而被本地规则截断；
- 后端未配置或不可用时，页面直接显示「缺少助手服务」的具体原因
  （守护进程未运行 / 未选择大脑 / 地址或模型为空 / 密钥不可用）。

「设置」页把每套大脑 + 执行器组合显示为一张卡片，可以新建、编辑、选用和删除；
选用后下一轮对话立即生效，无需重启守护进程：

- 卡片：名称 + 大脑（`本地模型` / `远程模型`）+ 执行器（`内置执行器` / `Claude Code`）；
- `Claude Code` 需要远程模型大脑，执行器地址默认回环桥接；权限固定为完全权限，
  界面不提供权限选择（API 仍兼容旧值）；
- 每种大脑给出默认接口地址与模型；本地模型不需要密钥，只显示与该组合相关的字段，
  不适用的字段直接隐藏；
- 新建入口即一张「+ 新建配置」卡片；点击卡片打开编辑弹窗，卡片上的「选用」「编辑」
  「删除」直接操作，删除前有一次确认；
- API Key 只经 `FileCredentialStore` 写入运行时目录内的 `0600` 凭据文件；
  `assistant.json`（`0600`）保存 `version:2` 的卡片列表与当前选中项，并同步写入选中
  卡片的扁平字段以兼容旧守护进程；两把密钥都不进入浏览器回显、日志、数据库或模型上下文；
- 在远程模型下单独清除密钥会被拒绝，避免留下“需要密钥却不可用”的配置；
  切换大脑或执行器时会提示并可一并清除不再适用的密钥；执行器密钥可单独清除；
- 删除卡片或替换密钥时，只有不再被任何卡片引用的凭据文件才会被删除；
- 「保存并测试」先保存当前表单并选用该卡片，再发送一条普通问答，因此实际验证的就是
  卡片上的组合；成功显示「已连通」，失败显示「服务不可用」及具体原因；
- 没配置任何卡片时提示「待配置」，状态区显示「未保存」到「已配置」的变化；
- 仍可用 `KLINA_LLM_BASE_URL` / `KLINA_LLM_MODEL` / `KLINA_LLM_API_KEY` 作为
  未保存网页设置时的远程模型回退。

### 接入真实 Home Assistant（网页内完成）

默认后端仍是模拟器。真实写入需要显式配置，并满足写入门禁的全部条件。

1. 构建 HA 版本（控制台 + 守护进程）：

```bash
cmake -S . -B build-ha -DCMAKE_BUILD_TYPE=Debug \
      -DKLINA_BUILD_RENDERING=OFF -DKLINA_BUILD_ASSISTANT=OFF \
      -DKLINA_BUILD_HA=ON
cmake --build build-ha -j
```

2. 启动控制台（会自动定位同构建目录下的 `klina_daemon_host`）：

```bash
mkdir -p ~/klina-run && chmod 700 ~/klina-run
KLINA_RUNTIME_DIR=~/klina-run ./build-ha/modules/console/klina_console_host
```

3. 打开 `http://127.0.0.1:8787/` →「Home Assistant」→「连接设置」：
   - HA 地址，例如 `http://192.168.1.50:8123`
   - 长期访问令牌（HA：个人资料 → 安全 → 长期访问令牌）
   - 点「连接并重启守护进程」

控制台会：

- 把令牌写入运行时目录内的两个 `0600` 凭据文件；`ha-connection.json` 只保存
  URL 与凭据路径，不含令牌；
- 用 HA 模式启动守护进程并等待 UDS 就绪；
- 通过 `/api/states` 验证发现；**成功后才提交配置**，失败会回滚到上一次连接；
- 重启控制台时会根据已保存的配置自动拉起守护进程；`--no-spawn` 可关闭，
  `--daemon <path>` 可覆盖守护进程路径；
- 令牌不会回到浏览器，也不写日志、数据库或模型上下文。

手动/无界面方式仍可用环境变量：

```bash
KLINA_RUNTIME_DIR=/tmp/klina-run \
KLINA_HA_URL=http://homeassistant.local:8123 \
KLINA_HA_READ_CREDENTIAL_FILE="$REF_READ" \
KLINA_HA_WRITE_CREDENTIAL_FILE="$REF_WRITE" \
./build-ha/modules/daemon/klina_daemon_host
```

凭据文件可用 `klina_keychain store-file <dir>` 生成，或在 macOS 钥匙串模式使用
`KLINA_HA_READ_CREDENTIAL` / `KLINA_HA_WRITE_CREDENTIAL`（首次读取可能弹一次授权框）。

- 发现 `light` / `switch` / `fan` / `lock` 实体；实体表展示全部实体（含只读传感器）；
- 风扇按 HA 的 `percentage` 控制风速，`percentage_step` 决定面板档位；开关/亮度写入
  经短轮询写后校验，成功才报告 `confirmed`；
- `PolicyEngine::Home` 允许 L1/L2（开关、亮度），L3 仍拒绝。

## 安全边界

- 默认后端始终是模拟器；真实 HA 写入只有在显式配置 `KLINA_HA_*` 且
  `WriteGate` 全部条件为真时才启用。
- Token / API Key 不硬编码、不写日志、不进入模型上下文、不以明文入库。
- 守护进程访问 Token 只保存在本地运行时目录（`0600`），仅通过本地 UDS 的 Hello 信封使用。
- 控制台读取同一访问 Token 仅用于面板→守护进程的本地 UDS；浏览器永远拿不到 Token。
- 连接向导只接受回环请求和同源 JSON；本地用户/进程仍可重新配置守护进程，
  这是本地信任边界的一部分。
- 外部 Agent、MCP、自动化、安防能力默认关闭，可独立开关；没有配置后端/传输时失败关闭。
- 真实设备写入需项目所有者显式授权后通过环境变量或连接向导启用。

## 文档

- [总架构](docs/overview.md)（[图形版](docs/overview.html)）：三进程、九层、一次语音回合。
- 分层架构：L1 [基础与领域](docs/layers/foundation.md) ·
  L2 [安全、记忆与存储](docs/layers/safety-storage.md) ·
  L3 [工具与设备](docs/layers/tools-devices.md) ·
  L4 [智能与代理](docs/layers/intelligence-agents.md) ·
  L5 [协议与传输](docs/layers/transport.md) ·
  L6 [守护进程与控制台](docs/layers/daemon-console.md) ·
  L7 [桌面呈现](docs/layers/desktop.md) ·
  L8 [场景与渲染](docs/layers/scene-render.md) ·
  L9 [语音合成与外部大脑](docs/layers/voice-bridge.md)。
  每篇都有对应的 `.html` 图示。
- [桌面端说明](assistant/README.md)
- [变更记录](CHANGELOG.md)

## 第三方与可选组件

- `class-opengl`：来自
  [UnmetDecade/Class-OpenGL](https://github.com/UnmetDecade/Class-OpenGL)，MIT License。
  本仓库以普通源码文件形式包含其代码（含为 Klina 做的本地修改），**不包含它的 `.git`
  历史，也不作为子模块/gitlink 嵌入**。
- TTS：默认使用 macOS `say`（Tingting，zh_CN）。`tts/` 下仍保留可选的 Kokoro 中文
  语音脚本；模型与 Python 虚拟环境不纳入仓库，运行时依赖本地另行安装。

## 许可证

Klina 本体以 [MIT License](LICENSE) 发布。`class-opengl`、随仓库分发的字体、
纹理、模型与 Web 依赖保留各自的许可证，来源与条款记录在
`assistant/assets/ASSETS_LICENSES.md` 及各素材目录的 `SOURCES.md` 中。
