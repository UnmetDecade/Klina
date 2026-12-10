# Klina Assistant

Klina 是一个呼吸式全息智能助手：双击运行后进入**待机**，听到「嘿，克琳娜」
后进入**倾听**，收到问题后进入**思考**，用中文女声回答时进入**回答**，说完
自动回到待机。右下角的 HUD 只在唤醒后出现——倾听是一枚雷达接收器，思考
是一束放电的神经元，回答是一颗随语音起伏的声纹球。三枚图标共用同一个
锚点与视觉体量，状态之间只做交叉淡入淡出。

当前支持真实麦克风与键盘回退，语音合成与播放是真实的：

- 唤醒：`SPACE`，或对麦克风说「嘿，克琳娜」
- 说出需求：唤醒后直接说话，或按 `ENTER`（示例「查阅一下今天的天气」）/ `L`（调暗客厅灯）
- 退出：`ESC`

麦克风由 `speech_helper/` 中的签名 .app 采集（Speech 框架，on-device zh-CN），
通过 Unix socket 把识别文本送回桌面；`KLINA_MIC=0` 可完全关闭。

## 两个项目

```text
Klina/
├── class-opengl/     # 渲染底层模块（engine + GLFW/glad/glm + shaders）
└── assistant/        # 业务层：助手、协议层、控制层、语音
```

`class-opengl` 只做图像渲染，不包含任何业务逻辑。`assistant` 通过
`add_subdirectory(../class-opengl)` 消费它的 `engine` target。

## 分层

```text
apps/assistant/main.cpp ─────  组合根：启动窗口（单一外观）
apps/assistant/AssistantWindow ── assistant_ui  窗口、输入、HUD 数据
        │                │
        │                └─ frontend/hologram  ── hologram 全息渲染器（单一外观）
        │                        └─ engine（class-opengl）纹理/FBO/Bloom/窗口
        └─ apps/assistant/AssistantApp ── assistant_core
                ├─ AssistantState            状态机 + 连续混合权重
                ├─ skills/SkillRouter        WeatherSkill / LightSkill
                ├─ control/HomeController    IHomeController + 协议实现
                ├─ protocol/Transport        ITransport + LoopbackTransport
                └─ voice/                    KokoroSynthesizer + AudioPlayer
```

- **渲染层**（`frontend/hologram`）只认识一份固定调色板
  （`Palette`/`OrbPalette()`）与
  `HologramFrame{idle/listen/think/speak, audioLevel}`，不知道「天气」或「灯」。
- **场景层**（`frontend/display`）只承载大脑发布的 Web 作品：制品清单经
  `ArtifactStore` 校验后由 `DisplayHost` 交给 threejs/web/canvas/glb 后端，
  在沙箱化的 WKWebView 中呈现。家居设备舞台由 `hologram/detail/FixedScene*`
  原生绘制，不经过 Web 后端。
- **业务层**（`AssistantApp`）不依赖 OpenGL：状态切换、技能路由、TTS、
  播放都在这里，可无窗口运行。
- **协议层**（`protocol/`）用 `Message{id, topic, action, params}` /
  `Reply{ok, error, data}` 表达设备指令，`ITransport` 是唯一的传输抽象。
- **控制层**（`control/`）把家庭设备语义（`SetPower` / `SetBrightness`）
  翻译为协议消息；`DeviceSimulator` 模拟客厅灯、卧室台灯、客厅空调。

接入其他传输时：实现一个 `ITransport`（MQTT / HTTP / WebSocket），替换
`DefaultAssistant.cpp` 里的 `LoopbackTransport` 即可，技能和控制层不用改。

## 状态与动画

状态机只推进 `AssistantVisual` 的四个权重（idle / listen / think / speak），
每个权重以约 5/s 的速率平滑逼近目标值；渲染器按权重连续插值运动速度、
环系节奏、粒子增益、配色和 HUD 图层。因此没有硬切模式，任何状态跳转都是
一段几秒的交叉淡入淡出。

| 状态 | 触发 | HUD |
|---|---|---|
| 待机 | 启动 / 回答结束 | 右下角无图标 |
| 倾听 | 唤醒词 | 雷达接收器：亮核 + 三层旋转断环 + 向外扩散的涟漪；8 秒无指令自动回待机 |
| 思考 | 收到指令 | 神经元突触放电，动作电位沿树突向末梢传播 |
| 回答 | 合成完成且思考 ≥0.9 s | 11 瓣声纹球 + 内层回波，半径与亮度由播放音频的 RMS 包络驱动，播完回待机 |

## 构建

```bash
cd assistant
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

产物：

```bash
./build/klina_assistant   # 桌面端：一个球体，一种外观
```

首次配置会通过 FetchContent 拉取 GLFW 3.4 与 glm 1.0.1；着色器在运行时从
`class-opengl/assets/shaders` 读取（由 engine 的 `ASSET_DIR` 编译定义提供）。

## 语音

默认使用 **Kokoro zf_001（中文女声，24 kHz）**：桌面端启动时即由
`tts/.venv/bin/python` 拉起常驻工作进程 `tts/server.py` 并预加载模型
（日志 `Kokoro: synthesis worker started`），所以第一句回答也不用再等
数秒的模型加载；之后每句只需合成时间（实测约 0.5–1.5 秒）。

安装可选的 Kokoro 运行时（Python 3.12；首次运行需要联网下载模型）：

```bash
python3.12 -m venv tts/.venv
tts/.venv/bin/python -m pip install --upgrade pip
tts/.venv/bin/python -m pip install -r tts/requirements.txt
```

版本固定在 `tts/requirements.txt`；模型下载后缓存在 Hugging Face 缓存目录，之后可离线运行。
默认使用 Hugging Face 官方源；无法直连时可在启动前设置镜像，例如
`HF_ENDPOINT=https://hf-mirror.com`。不安装 Kokoro 时自动回退系统语音。

工作进程通过 stdin/stdout 逐行 JSON 通信：

```text
{"text": "…", "wav": "/tmp/x.wav", "voice": "zf_001"}
{"ok": true, "seconds": 2.9}
```

工作进程不可用（脚本缺失、崩溃、超时）时自动退回一次性 `say.py` 进程；
`tts/.venv` 不存在时退回 macOS 系统语音 **Tingting**，`KLINA_TTS_ENGINE=say`
可强制使用系统语音。

```text
tts/.venv/bin/python  tts/say.py  <text> <wav> zf_001
```

（相对仓库根目录运行；可用 `KLINA_TTS_PYTHON` / `KLINA_TTS_SCRIPT` 指定其它位置。）

| 变量 | 用途 |
|---|---|
| `KLINA_TTS_ENGINE` | `kokoro`（默认，未安装时退回 `say`）或 `say` |
| `KLINA_SAY_VOICE` | 系统音色，默认 `Tingting` |
| `KLINA_TTS_PYTHON` | Kokoro Python 解释器路径 |
| `KLINA_TTS_SCRIPT` | Kokoro `say.py` 路径（工作进程默认在同目录找 `server.py`） |
| `KLINA_TTS_SERVER` | 常驻合成工作进程脚本路径，默认 `tts/server.py` |
| `KLINA_TTS_VOICE` | Kokoro 音色编号，默认 `zf_001` |

合成在 `std::async` 工作线程上运行，不阻塞渲染；播放使用 macOS AudioToolbox
的 `AudioQueue`，并以 30 ms RMS 包络驱动声纹球。整句播放的安全上限取自实际
WAV 时长（而不是固定值），长回答不会被截断。TTS 或音频设备不可用时，
助手退化为按字数估算的合成节律，状态机仍完整走完。助手播报期间麦克风会被静默，
避免把自己的回答当成新命令。

## 外观与声音

音色与全息细节由网页控制台的「外观与声音」卡片统一设置，桌面端不需要重启：

1. 卡片改动即保存（没有保存按钮，滑杆在停手后写入），控制台把选择写入
   `$KLINA_RUNTIME_DIR/assistant.json` 的顶层
   `"appearance": {"voice": "..."}`（本地展示设置，所有
   profile 共享，不属于任何一个模型的配置）；
2. 桌面端每 1 秒读取一次该文件，发现变化后：音色变化时调用合成器
   `SetVoice`——Kokoro 工作进程的每个请求都带音色，切换不影响正在进行的合成。

| 音色 | 说明 |
|---|---|
| `zf_001` | 默认中文女声 |
| `zf_004` / `zf_017` / `zf_027` | 其他 Kokoro 中文女声 |

「窗口字幕」默认关闭（`appearance.subtitles: false`）：打开后桌面端在窗口底部
绘制回答文字，首帧门控等待时也显示状态行；关闭时画面只有 3D 内容与声音。

卡片下的「全息细节」是四个独立开关，写入同一份 `appearance.effects`：

| 开关 | 键 | 默认 | 说明 |
|---|---|---|---|
| 核心光晕 | `core_glow` | 开 | 核心的柔和橙色光晕 |
| 高光核心 | `highlight_core` | 关 | 核心中心的白色高光圆盘 |
| 横向亮线 | `horizontal_streak` | 关 | 穿过核心的两条水平镜头光带 |
| 竖向光柱 | `vertical_pillar` | 关 | 穿过核心的竖直光柱 |
| 能量射线 | `energy_rays` | 关 | 核心向外旋转、快速闪烁的射线 |

「高光核心」下方有两条滑杆，单独调节它的亮度（10%–200%）与大小（30%–300%），
保存为 `effects.highlight_brightness` / `effects.highlight_size`（1.0 为原始外观，
超出范围的数值在写入时被夹到边界）。缺少的键保持默认值（只有核心光晕）。

只有一个进程时也可以直接用环境变量覆盖（优先级高于 `assistant.json`）：
`KLINA_TTS_VOICE`。无法识别的音色回落到 `zf_001`，不会导致启动失败。写入时
控制台会严格校验音色：只能包含字母、数字、`_`、`-`（1–32 字节）。

## 与网页控制台联动

桌面端启动时若运行目录里已有 `daemon.sock` 与 `daemon.token`，会自动使用守护进程
后端（日志 `Backend: local daemon`），与控制台共用同一套任务、审计与会话：

- 其他本地客户端（控制台控制 API、自动化、`klina_say`）提交的轮次由守护进程
  受理；桌面端在待机时「接管」该轮对话
  （日志 `Interaction: adopted turn … submitted elsewhere (console)`），
  全息界面进入思考/回答状态并朗读回复。接管不按会话过滤：事件流本身不携带
  session，提交方用自己的会话执行，桌面端只接管呈现（思考、场景、TTS）；
- 桌面端自己提交的对话同样写入共享数据库，控制台的任务与会话页可以查看；
  控制台输入框是文本输入入口（提交后同样由全息界面接管），页面不显示常驻
  对话/回复面板，日常对话只走语音；
- 首次连接会丢弃守护进程里积压的旧事件，避免启动时重播历史回答；
- 没有守护进程时退回进程内演示后端；`KLINA_BACKEND=inprocess` 强制进程内，
  `KLINA_BACKEND=daemon` 强制守护进程。两边必须使用同一个 `KLINA_RUNTIME_DIR`；
- 鼠标指针默认可见（否则鼠标移入窗口后就“消失”了）；`KLINA_HIDE_CURSOR=1`
  恢复隐藏指针，适合录屏。

守护进程的事件流在完整对话执行期间保持可用：主 IPC 服务器的串行分发会为
`PollEvents` 放行，因此另一端提交的长任务不会阻塞这一端的界面更新。
守护进程在任务真正开始执行前就先发出 `TurnAccepted`，但事件队列由所有前端
共同消费：提交方（例如 `klina_say`）可能先取走 `TurnAccepted`，桌面端随后只
看到 `TurnProgress` / `TurnReply` / `TurnCompleted`。因此接管以「待机时看到的
该轮第一个事件」为准，不要求事件是 `TurnAccepted`；只要 turn/task id 有效且
事件足够新（≤120 秒），桌面端就进入思考/回答状态。重连时仍会丢弃积压的旧事件，
超过 120 秒的迟到事件也不会唤醒界面，避免重播历史回答。

## 开发辅助

| 变量 | 作用 |
|---|---|
| `KLINA_AUTODEMO=1` | 1.0 s 自动唤醒，1.6 s 自动提交天气查询 |
| `KLINA_FORCE_STATE=idle\|listen\|think\|speak` | 强制视觉状态，便于截图 |
| `GOLDEN_CAPTURE=/tmp/x.bmp` | 到时间点保存一帧 |
| `KLINA_CAPTURE_AT=2.5` | 截图时间（秒，默认 2.0） |
| `KLINA_QUIT_AFTER_CAPTURE=1` | 截图后退出 |
| `KLINA_EXIT_AFTER=16` | 运行 N 秒后退出 |
| `KLINA_MIC=0` | 关闭麦克风，只用键盘 |
| `KLINA_SPEECH_HELPER` | 覆盖语音 helper .app 路径 |

### 离线全息录制

`capture_show` 是宣传片录制用的固定步长采集器（随 assistant 一起构建的辅助
目标），不在正常启动路径上，只有设置 `KLINA_SHOW_SCRIPT` 时才运行：

```sh
KLINA_CAPTURE_DIR=/tmp/show KLINA_SHOW_SCRIPT=/tmp/show.txt \
  build/assistant/capture_show
```

脚本逐行描述 `fps`、`effects`、`audio <id> <wav>`、`idle <秒>`、
`think <秒>`、`answer <id>`。采集器以 `1/fps` 的固定时间步驱动渲染器，每帧
写出一张 BMP，最后写出 `manifest.json`（段落帧号与回答起始帧）。
回答段的电平取自同一 TTS 输出的 WAV（`LoadAudioEnvelope` 与设备播放共用
同一套包络计算），所以画面节奏不受 GPU 帧率或音频设备影响：不会掉帧，
也不会因为合成或切换音色停住。音轨由调用方按 manifest 的帧号在后期铺回。

## 当前限制

- 停止词/命令识别依赖 macOS on-device zh-CN，口音或环境噪声下可能识别偏差；
  键盘 `SPACE` + 文字命令始终可用。
- 麦克风 helper 首次启动需要系统“麦克风 / 语音识别”授权。
- 进程内演示后端只作用于模拟器；使用守护进程后端时，设备调用仍经过
  `ToolExecutor → Policy → WriteGate`，是否连接真实 HA 由守护进程配置决定。
- 参考实现是 `frontend/hologram/`，按职责拆在 `detail/` 下的各层里。
