# L9 语音合成与外部大脑：Kokoro 工作进程、桥接、MCP

L9 是两项旁挂能力：一个本地语音合成工作进程，和一座通往外部大脑的桥。两者都不在
主进程里，由 L7 与 L6 分别拉起。

- 所属层：L9
- 目录：`tts/` `tools/claude_agent_bridge/`
- 图形版：[voice-bridge.html](voice-bridge.html)
- 返回：[总架构](../overview.md)

## 1. 职责边界

| 部分 | 负责 | 不负责 |
| --- | --- | --- |
| `tts/` | 常驻合成工作进程、分句、音色、调试脚本 | 对话逻辑、播放 |
| `tools/claude_agent_bridge/` | HTTP 桥接、MCP 工具、场景 schema、离线预览 | 渲染、设备执行 |

## 2. 目录与文件

```text
tts/
  server.py       常驻 Kokoro 工作进程（stdin/stdout JSON lines）
  chunking.py     按句切块
  say.py          单句合成脚本
  gen_multi.py    批量生成
  voice/          音色
tools/claude_agent_bridge/
  bridge.py       HTTP /v1/agent
  klina_mcp.py    MCP 工具（设备、display_*、craft_*、visual_*）
  schema/khse.scene-1.0.schema.json
```

## 3. TTS 工作进程

`tts/server.py` 是一个**常驻**进程，而不是每次合成起一次：

```text
klina_assistant ──JSON line──▶ server.py（模型常驻内存）
                  ◀─WAV 路径 / 错误──
```

- 模型只加载一次，首句延迟因此可控。
- 输入是 JSON lines，输出是对应的音频路径或结构化错误。
- 合成在子进程里跑，崩溃不带走桌面端。
- 模型镜像地址通过环境变量指定，首次下载后可离线运行。

`chunking.py` 负责按句切块：首句先合成先播，长回答不必等整段完成。
音色目前是中文女声集合（`zf_001` / `zf_004` / `zf_017` / `zf_027`）。

`say.py` 与 `gen_multi.py` 是开发与批量生成用的脚本，不属于运行时路径。
桌面端在合成不可用时退到系统 `say`（见 L7 的 `SaySynthesizer`）。

## 4. 桥接

`bridge.py` 在本机回环上提供 `POST /v1/agent`（默认端口 8788）。守护进程的
`BridgeSupervisor` 负责它的生命周期。

桥接做的事：

1. 接收一次回合请求（用户话 + 上下文 + 执行器与视觉策略系统提示）。
2. 调用外部大脑。
3. 返回「台词 + 场景文档 + 工具意图 + 诊断」。

桥接**不执行**任何工具，也不直接渲染。它产出的 `ToolCall` 回到守护进程，走和本地
大脑完全一样的策略与门禁。

## 5. MCP 工具

`klina_mcp.py` 把 Klina 的能力以 MCP 工具形式暴露给外部大脑，覆盖设备控制、作品
发布、创作参考与视觉检查：

| 工具 | 作用 |
| --- | --- |
| `list_devices` / `list_entities` | 列出可控设备与实体 |
| `set_power` / `set_brightness` / `set_temperature` | 设备写入，仍回守护进程过策略门禁 |
| `display_publish` | 发布 Agent 自建的 Web 作品（HTML/Three.js），返回 `artifact_id` 供本回合展示 |
| `display_artifacts` | 只读列出本机已发布的作品及其 id、版本、标题 |
| `display_show` | 重新激活已有作品：不写文件、不占发布次数，id 与版本不变 |
| `display_stage_*` / `display_commit` / `display_abort` | 大作品分块上传：总量超过 12 KiB 或跨多个文件时先建暂存会话，逐块写入后提交 |
| `visual_project_search` / `visual_project_recent` | 检索已发布作品：只返回有界摘要、匹配原因与可用状态，不返回源码 |
| `visual_project_get` | 读取单个作品的 manifest 摘要与文件清单 |
| `visual_project_read_file` | 经守护进程 `ReadVisualProjectFile` 读取 manifest 列出的单个文件 |
| `visual_project_derive` | 基于已有作品发布新作品：新 `artifact_id`，记录 `parent_artifact_id/version`，不覆盖父项目 |
| `craft_index` / `craft_read` | 只读列出与读取创作知识卡 |
| `visual_inspect` / `visual_crop` / `visual_info` | 工作区图片的有界预览、局部裁切与元信息；仅在 `KLINA_VISUAL_HANDLES=1` 时注册 |

场景与素材库工具（`scene_capabilities`、`validate_scene`、`scene_patch`、`scene_edit`、
`scene_convert`、`asset_search`、`asset_discover`、`asset_import`、`asset_job`、
`asset_sources`）不在 Agent 工具面中。守护进程仍会校验、渲染模型回传的场景文档，
但这些是引擎内部能力，不作为 Agent 可调用工具；创作自由与素材选型交给大脑。
`visual_project_*` 是已发布作品的检索与复用接口，不是旧素材库的替代名。

### 5.1 Visual Project Library

- **唯一事实源**：`KLINA_DISPLAY_ROOT/<artifact_id>/display.manifest.json` 与作品
  文件；库不复制源码，也不建立第二份完整文件仓库。
- **派生索引**：`visual_project_index.sqlite3`（可用 `KLINA_VISUAL_INDEX` 覆盖）
  由 `visual_library.py` 单一写入；删除后可从 manifest 全量重建，索引失败不回滚
  已成功的原子发布。
- **业务契约**：`klina.visual-project.v1`。`visual_library.handle_request()` 提供
  `search / get / recent / reindex` 的稳定 JSON 请求/响应；MCP handler 只做参数
  适配。`read_file` 必须由守护进程经 `agent-device.sock` 的
  `ReadVisualProjectFile` 执行，`derive` 走 `display_publish` 的同一提交路径。
  检索结果中的 `available` 只表示 manifest 当前可读，不代表文件字节仍可信；
  响应里的 `availability_note` 会说明这一点，真正的路径、符号链接、大小与
  SHA-256 校验发生在 `read_file`。
- **安全边界**：读取只接受 manifest 列出的相对路径；拒绝穿越、绝对路径、符号
  链接、未列出文件、大小超限和 SHA-256 不匹配。单文件上限 4 MiB，单次响应上限
  8 MiB。
- **元数据**：`display_publish` / `display_commit` 接受可选 `summary`、`description`、
  `domain_tags`、`keywords`、`technology`、`task_id`、`original_request_ref`、
  `parent_artifact_id/version`、`license_summary` 等字段；长度、数量和结构有界。
  模型自述的许可证不会被写成 verified，缺失字段保持为空或 `unknown`，旧 manifest
  仍可读。
- **提示词身份**：每轮 `turn_metrics` 与新作品 manifest 记录
  `visual_prompt_version` 与 `visual_prompt_hash`（SHA-256，不记录提示词全文）。
  提示词全文与各段哈希见 [提示词总览](../prompts.md)。

## 6. schema 与校验

`schema/khse.scene-1.0.schema.json` 是 KHSE 场景协议的机器可读定义，放在**代码目录**
而不是文档目录。它是 C++ 校验器（`KhseValidate.cpp`）的配套参考，供外部工具与人工
核对字段；运行时以 C++ 校验器为准，不加载这份文件。Agent 提示词不携带它，
也不要求 Agent 按该 schema 创作。

## 7. 本地运行

```bash
python3 tools/claude_agent_bridge/bridge.py          # 起桥接
```

## 8. 不变量

1. 合成的退路只到 `say`，不影响场景协议。
2. 桥接不执行工具、不渲染。
3. 外部大脑的 `ToolCall` 与本地大脑同权同审。
4. KHSE schema 由校验器使用，但不绑定 Agent 提示词。
5. 桥接只监听本机回环。
6. 桥接进程由 `BridgeSupervisor` 在运行时监督，异常退出会被反映到回合错误里。
7. 作品 manifest 与文件只由正式发布路径写入；项目库索引是派生数据，删除后可从
   `KLINA_DISPLAY_ROOT` 重建。
8. `visual_project_read_file` 只经 daemon 的共享校验模块读取，不在 MCP 或
   Console 里另开文件路径。
