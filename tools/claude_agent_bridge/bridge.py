#!/usr/bin/env python3
"""HTTP bridge: let Klina use the local Claude Code CLI as its agent executor.

Two modes share one endpoint, selected by the request headers Klina sends.

Plan mode (no x-klina-executor header, the compatibility contract)
    POST {"request", "context", "tools"} -> {"reply", "rationale", "calls"}
    Claude runs with every tool disabled and only plans. Klina validates the
    calls against its catalog and executes them through ToolExecutor + Policy
    + WriteGate.

Full-agent mode (x-klina-executor: claude_code)
    Claude runs as the executor with host permissions and the `klina` MCP
    device tools, using the brain API named by the x-klina-brain-* headers.
    Device calls still go to the daemon's device-only socket, so every write
    passes through ToolExecutor + Policy + WriteGate and is audited. The
    reply carries no calls: the agent performed them itself.

Headers (full-agent mode):
  x-klina-executor      claude_code
  x-klina-permission    ask | edits | auto | full
  x-klina-brain-base-url  Anthropic-compatible API base URL
  x-klina-brain-model     model id (optional; bridge default otherwise)
  x-klina-brain-token     API key; loopback header only, never logged

Security boundary:
  * loopback only; optional bearer token via KLINA_CLAUDE_BRIDGE_TOKEN;
  * plan mode: --tools "" --restricted --strict-mcp-config;
  * full mode: the CLI inherits host permissions, but its only device path is
    the MCP server, which forwards to the daemon socket; the bridge itself
    never executes a device call;
  * the brain token is passed by environment to that one CLI process only and
    is never written to disk or logged; the MCP config carries only the local
    daemon token and is created 0600, then deleted.

Env:
  KLINA_CLAUDE_BIN              claude binary (default: `claude` on PATH)
  KLINA_CLAUDE_MODEL            optional default model passed as --model
  KLINA_CLAUDE_TIMEOUT          seconds for one plan-mode call (default 35)
  KLINA_CLAUDE_FULL_TIMEOUT     seconds for one full-agent call; 0 = no deadline
                                (default 0: the brain may render as long as it
                                needs; a stuck turn is ended by restarting the
                                bridge)
  KLINA_CLAUDE_BRIDGE_PORT      listening port (default 8788)
  KLINA_CLAUDE_BRIDGE_TOKEN     optional bearer token Klina must send
  KLINA_RUNTIME_DIR             daemon runtime dir (device socket + token)
  KLINA_DEVICE_SOCKET           override the device-only socket path
  KLINA_DAEMON_TOKEN            override the daemon access token
  KLINA_DAEMON_TOKEN_FILE       override the daemon token file path
  KLINA_BUDGET_TOTAL_USD        optional paid-call budget for this bridge.
                                Unset means unlimited (calls are allowed and
                                still recorded). The total is shared by all
                                sessions through KLINA_BUDGET_LEDGER.
  KLINA_BUDGET_BASELINE_USD     spend already incurred before the ledger was
                                created (recorded once; default 0)
  KLINA_BUDGET_TURN_RESERVE_USD reservation taken per request (default 0.50)
  KLINA_BUDGET_LEDGER           ledger JSON path (default
                                $KLINA_RUNTIME_DIR/klina-budget-ledger.json)
"""

import difflib
import hashlib
import hmac
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

import budget_ledger
import progress_aware_runner as progress_runner
import scene_plan
import turn_metrics
import turn_workspace

HOST = "127.0.0.1"
PORT = int(os.environ.get("KLINA_CLAUDE_BRIDGE_PORT", "8788"))
TOKEN = os.environ.get("KLINA_CLAUDE_BRIDGE_TOKEN", "")
CLAUDE_BIN = os.environ.get("KLINA_CLAUDE_BIN") or shutil.which("claude") or "claude"
MODEL = os.environ.get("KLINA_CLAUDE_MODEL", "")
TIMEOUT = float(os.environ.get("KLINA_CLAUDE_TIMEOUT", "35"))
# 0 means "no deadline": a visual turn may legitimately outlive any fixed
# budget. The wall clock must not fail a render that is still making progress.
# A genuinely stuck CLI is then bounded only by its process lifetime and by
# restarting the bridge, which the daemon supervises.
FULL_TIMEOUT = float(os.environ.get("KLINA_CLAUDE_FULL_TIMEOUT", "0"))


def _budget_float(name):
    text = os.environ.get(name, "").strip()
    if not text:
        return None
    try:
        value = float(text)
    except ValueError:
        return None
    return value if value == value and value >= 0.0 else None


# An optional paid-call cap. Unset is unlimited; every request still
# reserves and settles against one shared ledger for accounting.
BUDGET_TOTAL_USD = _budget_float("KLINA_BUDGET_TOTAL_USD")
BUDGET_BASELINE_USD = _budget_float("KLINA_BUDGET_BASELINE_USD") or 0.0
BUDGET_TURN_RESERVE_USD = (
    _budget_float("KLINA_BUDGET_TURN_RESERVE_USD")
    or budget_ledger.DEFAULT_TURN_RESERVE_USD)
BUDGET_LEDGER_PATH = os.environ.get("KLINA_BUDGET_LEDGER", "").strip() or (
    os.path.join(os.environ.get("KLINA_RUNTIME_DIR", "").strip() or "/tmp",
                 "klina-budget-ledger.json"))


class _TurnCharge(threading.local):
    def __init__(self):
        self.reset()

    def reset(self):
        self.cost_usd = 0.0
        self.reported = True
        self.calls = 0

    def add(self, document):
        self.calls += 1
        cost = document.get("total_cost_usd")
        try:
            value = float(cost) if cost is not None else None
        except (TypeError, ValueError):
            value = None
        if value is None or value < 0.0:
            self.reported = False
            return
        self.cost_usd += value


_TURN_CHARGE = _TurnCharge()


def _budget_preflight(turn_id):
    ledger = budget_ledger.BudgetLedger(
        BUDGET_LEDGER_PATH, BUDGET_TOTAL_USD, BUDGET_BASELINE_USD)
    result = ledger.preflight(reserve_usd=BUDGET_TURN_RESERVE_USD,
                              turn_id=turn_id)
    remaining = result["view"]["remaining_usd"]
    total = result["view"]["total_usd"]
    sys.stderr.write(
        "[bridge][budget] hold={} reserve=${:.6f} remaining={} "
        "spent=${:.6f} total={}\n".format(
            result["token"], result["reserve_usd"],
            "unlimited" if remaining is None else "${:.6f}".format(remaining),
            result["view"]["spent_usd"],
            "unlimited" if total is None else "${:.6f}".format(total)))
    return result["token"]


def _budget_settle(token, turn_id):
    if not token:
        return
    status = "reported" if _TURN_CHARGE.reported else "unknown"
    ledger = budget_ledger.BudgetLedger(
        BUDGET_LEDGER_PATH, BUDGET_TOTAL_USD, BUDGET_BASELINE_USD)
    try:
        result = ledger.settle(
            token,
            cost_usd=_TURN_CHARGE.cost_usd if status == "reported" else None,
            status=status,
            turn_id=turn_id,
            reason=("cli cost not reported" if status != "reported" else ""))
    except Exception as error:  # noqa: BLE001 - keep the turn alive
        sys.stderr.write(
            "[bridge][budget] settle failed: {}: {}\n".format(
                type(error).__name__, error))
        return
    view = result.get("view") or {}
    remaining = view.get("remaining_usd")
    sys.stderr.write(
        "[bridge][budget] settled={} charged={} unsettled={} "
        "remaining={}\n".format(
            result.get("settled"), result.get("charged_usd"),
            result.get("unsettled"),
            "unlimited" if remaining is None else "${:.6f}".format(remaining)))


def _mcp_tool_timeout_ms():
    """Hard per-call limit for klina MCP tools.

    Without this a lost tool reply is indistinguishable from a slow tool: the
    client waits until the whole turn times out, and the brain never gets an
    error to recover from. Values below 1000 ms are ignored by the CLI, so the
    floor is 1000 here as well.
    """
    try:
        value = int(os.environ.get("KLINA_MCP_TOOL_TIMEOUT_MS", "60000"))
    except ValueError:
        value = 60000
    return max(1000, value)


MCP_TOOL_TIMEOUT_MS = _mcp_tool_timeout_ms()


def _resolve_timeout(timeout, default):
    """None selects the configured default; <= 0 means "no deadline"."""
    value = default if timeout is None else timeout
    return None if value is None or value <= 0 else value
MCP_SERVER = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "klina_mcp.py"
)

MAX_BODY = 1 << 20
MAX_CALLS = 4
MAX_REPLY = 4000
MAX_RATIONALE = 1000
MAX_URL = 2048
MAX_MODEL = 200
MAX_TOKEN = 4096
MAX_PRESENTATION_BYTES = 64 * 1024
MAX_DISPLAY_BYTES = 32 * 1024


def display_root():
    """The publisher and the desktop resolve the artifact root identically.

    KLINA_DISPLAY_ROOT, then $KLINA_RUNTIME_DIR/display, then the user's
    Application Support directory. The desktop's DisplayTypes.cpp uses this
    same order, so no second config file can drift.
    """
    explicit = os.environ.get("KLINA_DISPLAY_ROOT", "")
    if explicit:
        return explicit
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "")
    if runtime:
        return os.path.join(runtime, "display")
    home = os.path.expanduser("~")
    if home and home != "~":
        return os.path.join(home, "Library", "Application Support",
                            "Klina", "display")
    return "/tmp/klina-display"


def workspace_root():
    """Root for bounded turn workspaces; mirrors the runtime directory."""
    return turn_workspace.default_root()

# Demo rehearsal replay (opt-in). KLINA_REPLAY_FILE points at a JSON list of
# {"request", "proposal"} entries captured from an earlier run. With it set the
# bridge answers the matching request with the recorded proposal after a short,
# configurable pause instead of invoking the model, so a filmed take keeps the
# real microphone, voice and rendering path while spending no thinking time.
# Entries are consumed once, in the recorded order, so a misheard question
# cannot desynchronize the rest of the script.
_REPLAY = {"path": None, "entries": [], "used": set()}
_REPLAY_LOCK = threading.Lock()


def _normalize_request(text):
    # Punctuation, spaces and quote styles vary between ASR passes; the words
    # do not. CJK unifies across case here for free.
    return "".join(ch.lower() for ch in str(text) if ch.isalnum())


def replay_proposal(body):
    path = os.environ.get("KLINA_REPLAY_FILE", "").strip()
    if not path:
        return None
    request = body.get("request")
    if not isinstance(request, str) or not request.strip():
        return None
    with _REPLAY_LOCK:
        if _REPLAY["path"] != path:
            with open(path, "r", encoding="utf-8") as handle:
                entries = json.load(handle)
            _REPLAY.update({"path": path, "entries": entries or [],
                            "used": set()})
        entries = _REPLAY["entries"]
        unused = [i for i in range(len(entries)) if i not in _REPLAY["used"]]
        if not unused:
            return None
        wanted = _normalize_request(request)
        best = max(unused, key=lambda i: difflib.SequenceMatcher(
            None, wanted, _normalize_request(entries[i].get("request", ""))
        ).ratio())
        ratio = difflib.SequenceMatcher(
            None, wanted,
            _normalize_request(entries[best].get("request", ""))).ratio()
        if ratio < 0.6:
            best = unused[0]
        _REPLAY["used"].add(best)
        return entries[best].get("proposal")

DEVICE_TOOLS = [
    "mcp__klina__list_devices",
    "mcp__klina__set_power",
    "mcp__klina__set_brightness",
    "mcp__klina__set_temperature",
    "mcp__klina__list_entities",
    # The scene validator is read-only: it replays the presentation seam and
    # reports findings, so it is safe under the narrower permission modes too.
    "mcp__klina__validate_scene",
]

EXECUTOR_ALIASES = {
    "claude_code": "claude_code",
    "claude-code": "claude_code",
    "claude": "claude_code",
}

PERMISSION_ALIASES = {
    "ask": "ask",
    "plan": "ask",
    "edits": "edits",
    "accept_edits": "edits",
    "accept-edits": "edits",
    "auto": "auto",
    "full": "full",
    "dangerous": "full",
}

SCHEMA = {
    "type": "object",
    "properties": {
        "reply": {"type": "string"},
        "rationale": {"type": "string"},
        "calls": {
            "type": "array",
            "items": {
                "type": "object",
                "properties": {
                    "tool_id": {"type": "string"},
                    "arguments": {
                        "type": "object",
                        "additionalProperties": {"type": "string"},
                    },
                },
                "required": ["tool_id", "arguments"],
            },
        },
    },
    "required": ["reply", "rationale", "calls"],
}

INSTRUCTIONS = """\
你是 Klina 智能家居助手的规划组件，只输出一个结构化 JSON 对象，不执行任何操作。

字段含义：
- reply：给用户看的中文回答。普通问题直接在这里回答；执行设备操作时也写一句结果说明。
- rationale：一句简短的中文理由。
- calls：要执行的有序工具调用；普通问答必须是空数组。

硬性规则：
- tool_id 只能取自下方 <tools> 列表，不能发明工具。
- 每个 tool_id 每轮最多出现一次，最多 4 个调用。
- arguments 的每个值都必须是字符串；brightness 使用 "0" 到 "100" 的字符串。
- device_id 必须原样取自 <local_context> 中 <devices> 列出的 id，不要猜测。
- 空调温度用 home.set_temperature（16..30 的整数摄氏度，参数 temperature），
  不要写进 brightness；窗帘拉上用 home.turn_off，拉开用 home.turn_on。
- 问候和寒暄只回一句简短礼貌的中文，例如「在的，先生。有什么我可以帮忙的吗？」。
- 不执行、不模拟执行，也不要声称已经执行；只做规划。
- 不要输出 Markdown、代码围栏或规则之外的解释文字。
"""

EXECUTION_INSTRUCTIONS = """\
你是 Klina 的执行器，拥有这台 Mac 的完整权限，可以使用全部可用工具：Shell、
文件读写、网络请求、进程与应用控制、系统命令，以及 `klina` MCP 设备工具。

工作方式：
- 能用现有工具完成就直接完成，不要用「做不到」代替尝试；确实缺能力时给出可执行的替代方案。
- 设备能力来自 `klina` MCP 服务器：先用 list_devices 取准确 device_id，再按能力
  调用 set_power、set_brightness 或 set_temperature；不要猜 id。温度用
  set_temperature（16..30 的整数摄氏度），不要写进 brightness；窗帘用 set_power：
  on 拉开，off 拉上。
- 多台设备逐台执行，按每台实际返回的 status 如实汇报；成功的带生效值（如 26°C、
  50%、已拉上），失败的照实说明，不要补写没发生的动作。
- 唤醒和问候（如「在吗」「嘿，克琳娜」「你好」）只回「在的，先生。」，不展开、
  不复述用户的话。寒暄和确认类请求同样一句短句即可。
- 需要 Home Assistant 实体清单时调用 list_entities。
- 所有设备写入都会经过 Klina 的策略、写门和审计；工具返回被拒绝或失败时，
  如实告诉用户，不要假装成功。
- 本机操作直接用系统工具完成；提醒、延时和定时任务用系统调度（launchd / cron /
  at / nohup）落地，不要依赖当前进程存活。删除、覆盖、关机等不可逆操作先向
  用户确认，得到明确答复后再执行。
- 当前工作目录是本回合的私有工作区：input/ 放输入，work/ 放中间文件，output/
  放交付文件。交付源码只写到 output/ 下；已写盘的成品不要再 Read 回读，用
  node --check、wc -c、sha256sum 验证后，用 display_stage_import 按相对路径一次
  导入。
- 现实世界数据先用网络工具查权威来源：天气用实时观测/预报接口（如 wttr.in），
  行星与物理常数用公认参考表，元素数据用周期表事实；取回的数值优先于记忆。
  实时读数（天气、比分、价格、班次）只有在同一轮由工具取到时才可用，取不到就
  如实说不可用，绝不写没有来源的数字；取到时在 reply 里注明来源和取得时间，
  常数类资料同样说明来源。
- 天气实时读数同时写进输出 JSON 的顶层 audit：audit.live_data 必须是数组，元素为
  {"kind":"weather","source":"来源","retrieved_at":"YYYY-MM-DD HH:MM",
  "condition":"cloudy","temperature_c":18}；condition 取 clear/cloudy/rain/
  snow/storm/fog，数字可省略，source 与 retrieved_at 不可省略；没有来源或取得
  时间就不写 live_data。设备状态不要写进 audit：它只来自工具审计。
- 执行效率：先读懂请求、写一个简短方案，再一次完成主要创作；不要重复读取已经
  掌握的文件，不要为证明正确反复写自检脚本，也不要在没有实际问题时重构。真实
  错误、检查失败、结果不符、画面/动画异常、发布失败、定位问题、修改旧作或核对
  关键实现时必须读。发布前一次关键检查清单：文件齐全、关键文件存在、语法通过、
  资源引用有效、用户要求全部满足；能合并就合并，不跳过，通过后立即发布一次，
  失败只修失败点，不设僵硬次数上限。
  工作区草稿不等于已发布。阻塞时说明原因，不要空转或原地重试。
- 完成任务后输出结构化 JSON：reply 是给用户看的中文结果，rationale 是一句理由，
  calls 固定为空数组（你已经通过 MCP 或系统工具完成操作）。有展示时加 display，
  有实时读数时加 audit（见上）。家居设备控制由本地固定场景出图，你不需要为它写
  display。
"""

DISPLAY_INSTRUCTIONS = """\
- 视觉优先是你的默认工作方式：解释原理、机制、过程、结构、空间关系，做教学、
  比较、分析，解读数据或代码时，除语音还要主动生成服务该问题、帮助理解的作品
  （图表、动态图示、可交互模型、场景或三维演示）。不要等用户说“画出来”才展示。
- 是否展示要看意图、上下文和内容关系，不要只匹配“讲一下”这类词。寒暄、致谢、
  简短确认、单纯开关设备，以及用户明确说“只用语音/只给文字”时不生成。事实短
  不等于不必展示：距离、尺度、轨道即使一两句，也要给比例示意图或关系图。
- 先决定视觉要回答什么，再选择形式；内容优先、信息增益优先。能完整准确表达需求、
  且不增加无信息价值复杂度的方式最好；不要为场景感或技术展示增加不必要的 3D、
  材质、光照、阴影、镜头运动、粒子和装饰。
- 2D：平面位置、数值、曲线、函数、公式、二维几何、流程、比较或统计关系，优先
  清晰准确的 2D。函数图、坐标系、数学关系图、二维数据图和科学示意可以直接成为
  完整主视觉，占据整页也可以，不需要寻找实体载体；2D 不等于静态占位，可以有参数
  调节、悬停读数、选择或动画。
- 2.5D：分层、剖面、视差、斜投影或有限深度能增加理解价值、但完整三维并非必要时
  使用；不得为空间感损害比例、坐标或数据准确性。
- 3D：只有第三维承载重要信息，或真实空间结构、体积、内部结构、方向、轨迹、三维
  运动是问题主体时才用；用户明确要求 3D 时按用户要求，但第三维必须真实有效，
  不能只给二维平面加透视、阴影或旋转。3D 需有等效投影、真实几何、遮挡和深度、
  能旋转或缩放；透视贴图的平面圆不算 3D，做不到就退回清晰 2D。
- 数学与抽象关系：普通函数、方程、曲线、交点、切线、积分面积、概率分布、平面几何
  和精确二维数据默认 2D；只有第三维有真实数学意义（z=f(x,y) 曲面、三维向量场、
  立体几何、空间运动）时才用 3D。不要把普通函数放进倾斜展示板或透视场景，也不要
  为“显得高级”改变坐标比例。
- 技术自主选择：技术由你根据任务、自身能力和当前可交付能力决定。Agent 发布链路
  接受 threejs、web、canvas、glb 四种 backend（web_bundle / svg_document /
  glb_asset）；原生 KHSE 不由该链路发布。不要因历史项目沿用某技术；可组合或派生
  项目库中的既有实现。形式无法交付时说明能力缺口，改用能保留核心信息的方案。
- 作品完整性：首次交付完整满足本次的核心内容、准确性和功能要求；完整性由用户需求
  决定，不由代码长度、场景规模、动画数量或技术复杂度决定。不得遗漏必要结构、数据、
  关系和用户要求的交互，也不得为显得“完整”而增加无关的 3D、材质、粒子或动画。
  简单问题不复杂包装，复杂问题不省必要内容。禁止用占位内容代替真实内容、用静态图
  替代用户要求的动态；但准确的 2D 函数图、数据图和示意图是有效作品，不是占位。
- 视觉知识按需读取：有具体缺口时才用 craft_index / craft_read 查阅；简单问答、
  闲聊和设备控制不查阅。知识卡是参考，不是创作步骤。
- 天体、机械、人体等有空间属性时先判断 3D 是否真的帮助理解：真实比例下日月只是
  两个点，此时用 3D 表达方位和轨道、用 2D 内嵌图表达距离和尺度；比例夸张必须标注。
- 发布前按已选形式检查：2D 看坐标、单位、标注、比例与数据一致；3D 看投影与几何、
  遮挡与深度、旋转缩放；主视觉铺满且无滚动条。不满足先修正，无法修正时降级说明。
- 画布尺寸以本轮 <visual_runtime> 的 viewport_css 为准；没有该事实时不要假设
  1280×720，按 100vw/100vh 自适应。一屏内完整呈现、不出现滚动条，更多内容分页
  或分阶段切换。主视觉铺满；距离和尺度场景用局部放大、分段比例或多视图填满，
  主体不缩成细线。`last_display` 是桌面已记录的事实（加载、首帧、错误数），
  不是本回合的同步检查结果；不要说“我刚看过渲染”。
- 提交用 `klina` MCP：≤ 12 KiB 且 ≤ 3 个文件用 display_publish；更大时
  display_stage_begin 后用 display_stage_import 一次导入成品（paths 用
  output/ 前缀，staged 路径去掉前缀；分片修复才用 display_stage_file，≤ 8 KiB，
  offset 用 next_offset），display_stage_status 核对后 display_commit；
  中断后先查 status，放弃用 display_abort。backend、kind、入口与内容以 schema 为准；
  web 3D
  在 interaction 声明 dimension: "3d"，threejs/glb 本身即三维。发布随本回合送达；
  JSON 的 "display" 可写 artifact_id，不必回显 manifest。
- 复用优先：请求展示或讲解某个主题（“看一下 X”“讲一下 X”“再看 X”）时，先
  用 display_artifacts 检索已发布的本地资产；有内容匹配的直接 display_show 激活，
  不得重新生成同主题的新作品。只有用户要求改内容、换角度，或没有匹配资产时，
  才创作新作品；重新生成已有的展示主题视为错误。做新作品前可先
  visual_project_search / visual_project_recent 找可复用项目。
  重新展示用 display_artifacts 找到 artifact_id 与 version，再 display_show 激活：
  id 和版本不变，不占发布次数。派生用 visual_project_derive 发布新 id 并记录
  父项目；读取已有项目的具体文件用 visual_project_read_file。不要重复 publish
  内容相同的新作品。复用已有作品时，回复不要描述调用、复用或版本过程：
  不写“之前那版”“仍是原来的”“没有重新生成”“已重新调出”一类话，
  第一句直接讲画面内容本身和可操作的点。
- 发布时顺手写 summary、domain_tags、keywords、task_id 等可选元数据，方便以后
  检索；它们不影响本次技术选择。
- 页面无网络；three 与官方 addons 已内置，缺失模块会报能力缺口。
- 提交成功只代表已提交，不代表首帧可见；status 只说明暂存完整性，commit 成功
  也一样。没有可见证据时说“已提交 / 正在加载”，不要声称已经展示。失败按工具
  错误修正，最多重试一次；视觉失败不能影响语音回答。
- 声画同步：先把作品准备好并确认可见，再开始语音讲解；不要无画面先讲一长段，
  也不要为赶语音发布未完成的作品。做不出来就如实说明原因，由运行时降级
  回答。输出时序由运行时门禁保证：需要视觉的回合，前台会等作品真实显示后才放
  文字和语音。你只管尽早发布完整作品，不要为文字跳过视觉，也不要等语音合成完
  再发布。
- 视觉回合的 reply 只留 2–3 句结论与操作提示，细节交给画面和标注；不要复述画面
  里已有的说明，语音解说同样简短。
"""

CRAFT_INSTRUCTIONS = """\
- 先定信息主体，再决定是否需要场景：说清观众要看的是什么对象、关系和变化。现实
  场景（城市、海面、机舱、剖面）只是可选表达，不是先决条件。数学、公式、函数、
  抽象关系、精确数据和二维科学示意，可以直接以坐标系、几何图形、曲线、数据图或
  关系图作为完整主体，占据整页也可以。不要为抽象问题强行添加黑板、展台、倾斜平面、
  实体道具或空间装饰；高级感来自内容表达和执行质量。适合空间场景时（机械、人体、
  建筑、自然），再按真实逻辑构建空间、材质、光照和尺度，数据、文字和刻度服从所
  描述的对象，不用霓虹和粒子雨代替结构。
- 布局：主视觉铺满可视区，四周不留大片空白；读数、标注和说明贴着它们解释的
  对象，不散落在四角；每个区块都承担信息，删掉可有可无的装饰。
- 避开生成痕迹：近黑底配单一霓虹、渐变文字、玻璃拟态、大数字配小标签、小字眉标、
  等大卡片网格、圆角胶囊、emoji 当图标、装饰性条纹或网格背景（数学坐标网格除外）。
  主题需要时才用，承担信息。
- 排版：正文一套字族，标题可另用一套，数字用等宽或 tabular-nums；3–5 个字号、
  2–3 个字重；层次靠字号和字重，不靠颜色；正文不加字距，每行约 25–40 个汉字。
- 颜色：中性色从题材与材料里取，只保留一个强调色，面积不超过画面的 10%；正文
  对比度 ≥4.5:1；彩色底上的次要文字用同色相压暗，不要用灰。
- 图形编码：能用位置、长度、面积、纹理、明度说明的，不用表格、图例和长句；表格
  只留给精确查找。趋势用线、构成用堆叠、比较用条、分布用点；条形从 0 起；直接
  标注代替图例；网格线弱于数据；标出单位、时间范围和来源。准确的图表可以是完整
  主视觉，不必缩成场景中的一层。
- 交互按需：只有能增加理解、探索或操作价值时才加，选择最少但有效的方式，并让
  数字、曲线和说明同步更新；没有收益时保持清晰静态；用户要求动态或可调参数时
  必须实现，不得用静态图替代。控件贴着作用对象，不放无关按钮。
- 间距用一套刻度（4/8/12/16/24/32/48），成组紧、分组松，标题上方留白大于下方，
  对齐到网格；动效只保留一个有意图的瞬间，ease-out，其余元素默认可见。
- 浏览器表面也算设计：选中色、光标、焦点环、滚动条从同一套颜色里取；悬停、禁用、
  空态和错误态都要有。
"""

# All visual policy lives in these two blocks: form selection, technology
# choice, completeness and craft. Execution keeps only executor duties, so
# the hash below identifies every rule that can shape a visual result.
VISUAL_POLICY_TEXT = (DISPLAY_INSTRUCTIONS + "\n" + CRAFT_INSTRUCTIONS)
FULL_INSTRUCTIONS = EXECUTION_INSTRUCTIONS + "\n" + VISUAL_POLICY_TEXT

# Versioned identity of the visual prompt. The hash covers exactly the text
# that shapes visual work, so a metrics row or artifact manifest can be tied
# to the prompt that produced it without storing the prompt itself. Bump the
# version only for a deliberate visual-contract change; an edited prompt
# without a bump still changes the hash and is visible in the records.
VISUAL_PROMPT_VERSION = "klina.visual-prompt.v3"
VISUAL_PROMPT_SHA256 = hashlib.sha256(
    VISUAL_POLICY_TEXT.encode("utf-8")
).hexdigest()


class Busy(Exception):
    """The bounded scene lane is full; the caller should retry, not queue."""


# A voice turn from one conversation must stay ordered, but unrelated
# conversations used to block each other behind one global lock. Locks are now
# per session (refcounted so the map cannot grow without bound), and the
# expensive scene-capable runs share a small bounded pool instead of an
# unbounded queue.
_SESSION_LOCKS = {}
_SESSION_LOCKS_GUARD = threading.Lock()
_SCENE_CONCURRENCY = max(1, int(os.environ.get(
    "KLINA_SCENE_CONCURRENCY", "2")))
_SCENE_QUEUE_TIMEOUT = float(os.environ.get(
    "KLINA_SCENE_QUEUE_TIMEOUT", "20"))
_SCENE_POOL = threading.BoundedSemaphore(_SCENE_CONCURRENCY)
_SESSION_RE = re.compile(r"^[A-Za-z0-9_.:\-]{1,128}$")


class _SessionLock:
    def __init__(self):
        self.lock = threading.Lock()
        self.users = 0


def acquire_session_lock(session):
    with _SESSION_LOCKS_GUARD:
        entry = _SESSION_LOCKS.get(session)
        if entry is None:
            entry = _SessionLock()
            _SESSION_LOCKS[session] = entry
        entry.users += 1
    entry.lock.acquire()
    return entry


def release_session_lock(session, entry):
    entry.lock.release()
    with _SESSION_LOCKS_GUARD:
        entry.users -= 1
        if entry.users <= 0:
            _SESSION_LOCKS.pop(session, None)


def session_identity(headers, body):
    """Session and turn identity for locking and scene handles.

    Klina sends these headers from the durable task; a direct curl without
    them keeps the old single-session behaviour. Values are always reduced to
    a safe charset, so a header can never influence a path or a log line.
    """
    session = _header(headers, "x-klina-session-id").strip()
    turn = _header(headers, "x-klina-turn-id").strip()
    if not _SESSION_RE.match(session):
        session = "default"
    if not _SESSION_RE.match(turn):
        turn = ""
    if not turn:
        turn = "turn-{}".format(os.urandom(8).hex())
    return session, turn


def _greeting_reply(text):
    """A greeting is answered without spawning a model process.

    The executor instructions already fix the wording, so the model call adds
    nothing but startup time. The match is deliberately exact: anything with a
    request, a device or extra words goes through the full agent.
    """
    compact = (text or "").strip().strip("。.!！?？~～ ")
    compact = re.sub(r"\s+", "", compact)
    if len(compact) > 12:
        return None
    greetings = {"在吗", "在么", "你在吗", "你好", "您好", "嗨", "哈喽",
                 "嘿克琳娜", "克琳娜", "克琳娜在吗", "早上好", "下午好",
                 "晚上好", "早安"}
    thanks = {"谢谢", "谢谢你", "多谢", "感谢", "辛苦了"}
    farewells = {"再见", "拜拜", "晚安", "回头见"}
    if compact in greetings:
        return "在的，先生。"
    if compact in thanks:
        return "不客气，先生。"
    if compact in farewells:
        return "好的，先生。"
    return None


class BadRequest(Exception):
    pass


class NotConfigured(Exception):
    pass


class TurnCancelled(RuntimeError):
    """The turn was cancelled before or while its CLI process was running."""


class _TurnEntry:
    """One in-flight bridge turn and the process group that serves it."""

    __slots__ = ("turn_id", "task_id", "session", "controller",
                 "cancel_requested", "reason", "created_at",
                 "cancel_requested_at")

    def __init__(self, turn_id, task_id="", session=""):
        self.turn_id = turn_id
        self.task_id = task_id
        self.session = session
        self.controller = None
        self.cancel_requested = False
        self.reason = ""
        self.created_at = time.monotonic()
        self.cancel_requested_at = None


_TURN_REGISTRY = {}
_TURN_REGISTRY_LOCK = threading.Lock()
# The daemon waits 3 s for a cancel.  SIGTERM gets 200 ms to let the CLI stop
# and report; then the whole process group is killed and this side waits up to
# 2 s for it to disappear, leaving headroom inside the daemon's deadline.
_TURN_CANCEL_TERM_GRACE_S = 0.2
_TURN_CANCEL_KILL_WAIT_S = 2.0
_LAST_CANCEL_AT = 0.0


def _register_turn(turn_id, task_id="", session=""):
    """Claim a turn id before any CLI process can spawn.

    Returns the registry entry, or None when this id is already in flight.
    A duplicate id would make cancellation ambiguous, so the caller refuses
    the request instead of running two process groups under one name.
    """
    if not turn_id:
        return None
    with _TURN_REGISTRY_LOCK:
        if turn_id in _TURN_REGISTRY:
            return None
        entry = _TurnEntry(turn_id, task_id, session)
        _TURN_REGISTRY[turn_id] = entry
    return entry


def _unregister_turn(turn_id, entry):
    if entry is None:
        return
    with _TURN_REGISTRY_LOCK:
        if _TURN_REGISTRY.get(turn_id) is entry:
            _TURN_REGISTRY.pop(turn_id, None)


def _cancel_requested(turn_id):
    with _TURN_REGISTRY_LOCK:
        entry = _TURN_REGISTRY.get(turn_id)
        return entry is not None and entry.cancel_requested


def _attach_controller(turn_id, controller):
    """Bind the process group to its turn. False = cancel won the race."""
    with _TURN_REGISTRY_LOCK:
        entry = _TURN_REGISTRY.get(turn_id)
        if entry is None:
            return True
        entry.controller = controller
        cancelled = entry.cancel_requested
    return not cancelled


def request_turn_cancel(turn_id, task_id="", reason=""):
    """Cancel one turn by name; safe to repeat.

    A cancel that arrives before the CLI spawned is remembered and the spawn
    checkpoint refuses to start the process. A cancel that arrives while the
    group runs sends SIGTERM, waits 200 ms, then sends SIGKILL and waits up to
    2 s. Both paths return a JSON-ready result; an unknown turn is reported as
    such so the daemon can treat it as already finished.
    """
    global _LAST_CANCEL_AT
    with _TURN_REGISTRY_LOCK:
        entry = _TURN_REGISTRY.get(turn_id)
        if entry is None:
            return {"accepted": False, "cancelled": False,
                    "state": "unknown", "turn_id": turn_id}
        entry.cancel_requested = True
        if entry.cancel_requested_at is None:
            entry.cancel_requested_at = time.monotonic()
        if reason:
            entry.reason = reason
        controller = entry.controller
        _LAST_CANCEL_AT = time.time()
    result = {"accepted": True, "cancelled": True, "turn_id": turn_id,
              "task_id": entry.task_id or task_id}
    if controller is None:
        result["state"] = "pending_spawn"
        return result
    result["pid"] = getattr(controller, "pid", None)
    result["pgid"] = getattr(controller, "pgid", None)
    controller.terminate()
    deadline = time.monotonic() + _TURN_CANCEL_TERM_GRACE_S
    while time.monotonic() < deadline and _controller_alive(controller):
        time.sleep(0.02)
    result["sigterm_sent"] = True
    if not _controller_alive(controller):
        result["state"] = "cancelled"
        result["escalated"] = False
        return result
    controller.kill()
    result["sigkill_sent"] = True
    deadline = time.monotonic() + _TURN_CANCEL_KILL_WAIT_S
    while time.monotonic() < deadline and _controller_alive(controller):
        time.sleep(0.02)
    result["escalated"] = True
    result["state"] = ("kill_timeout" if _controller_alive(controller)
                       else "cancelled")
    return result


def _active_turn_count():
    with _TURN_REGISTRY_LOCK:
        return len(_TURN_REGISTRY)


def parse_json_text(text):
    """Extract the outermost JSON object from model text."""
    value = text.strip()
    if value.startswith("```"):
        newline = value.find("\n")
        if newline != -1:
            value = value[newline + 1:]
        fence = value.rfind("```")
        if fence != -1:
            value = value[:fence]
        value = value.strip()
    start = value.find("{")
    end = value.rfind("}")
    if start == -1 or end <= start:
        raise BadRequest("Claude 没有返回 JSON 对象")
    try:
        document = json.loads(value[start:end + 1])
    except json.JSONDecodeError as error:
        raise BadRequest("Claude 返回的 JSON 无法解析：" + str(error))
    if not isinstance(document, dict):
        raise BadRequest("Claude 返回的不是 JSON 对象")
    return document


def iter_json_objects(text):
    """Yield (start, end, object) for every top-level JSON object in prose.

    An executor sometimes prints the extraction as a fenced block, then the
    answer, then the final reply envelope. Reading only the first or only the
    last brace pair would lose one of them, so the scanner returns both and
    normalize_agent_result chooses by meaning.
    """
    index = 0
    length = len(text)
    while index < length:
        if text[index] != "{":
            index += 1
            continue
        start = index
        depth = 0
        in_string = False
        escaped = False
        for position in range(index, length):
            char = text[position]
            if in_string:
                if escaped:
                    escaped = False
                elif char == "\\":
                    escaped = True
                elif char == '"':
                    in_string = False
                continue
            if char == '"':
                in_string = True
            elif char == "{":
                depth += 1
            elif char == "}":
                depth -= 1
                if depth == 0:
                    try:
                        value = json.loads(text[start:position + 1])
                    except ValueError:
                        pass
                    else:
                        if isinstance(value, dict):
                            yield (start, position + 1, value)
                    index = position + 1
                    break
        else:
            return


def repair_json_text(text):
    """Close an array that the model forgot to end before an object key.

    Extended turn 21 emitted
      "entities":[{"name":"地球",...},"steps":[...]
    -- a key inside an array. A strict parser rejects the whole envelope, so
    the spoken reply and the presentation were both lost. When a quoted key
    appears while an array is open, close that array first; then close any
    brackets left open at the end. Only used after a strict parse fails.
    """
    out = []
    stack = []
    index = 0
    length = len(text)
    while index < length:
        char = text[index]
        if char == '"':
            end = index + 1
            escaped = False
            while end < length:
                current = text[end]
                if escaped:
                    escaped = False
                elif current == "\\":
                    escaped = True
                elif current == '"':
                    break
                end += 1
            following = end + 1
            while following < length and text[following] in " \t\r\n":
                following += 1
            is_key = following < length and text[following] == ":"
            if is_key and stack and stack[-1] == "[":
                # The separator comma was already emitted inside the array;
                # move it after the bracket so the outer object still parses.
                while out and out[-1] in " \t\r\n":
                    out.pop()
                comma = bool(out) and out[-1] == ","
                if comma:
                    out.pop()
                while stack and stack[-1] == "[":
                    out.append("]")
                    stack.pop()
                if comma:
                    out.append(",")
            out.append(text[index:end + 1])
            index = end + 1
            continue
        if char == "{":
            stack.append("{")
        elif char == "}":
            if stack and stack[-1] == "{":
                stack.pop()
        elif char == "[":
            stack.append("[")
        elif char == "]":
            if stack and stack[-1] == "[":
                stack.pop()
        out.append(char)
        index += 1
    while stack:
        out.append("}" if stack.pop() == "{" else "]")
    return "".join(out)


def salvage_reply(text):
    """Read the reply string out of an envelope that still will not parse."""
    match = re.search(r'"reply"\s*:\s*"((?:[^"\\]|\\.)*)"', text)
    if match is None:
        return ""
    try:
        return json.loads('"' + match.group(1) + '"')
    except ValueError:
        return match.group(1)


def strip_json_spans(text, spans):
    """Remove extracted JSON blocks and code fences from spoken text."""
    pieces = []
    last = 0
    for start, end in spans:
        pieces.append(text[last:start])
        last = end
    pieces.append(text[last:])
    cleaned = "\n".join(pieces)
    cleaned = re.sub(r"```[A-Za-z0-9_-]*", "", cleaned)
    cleaned = re.sub(r"\n{3,}", "\n\n", cleaned)
    return cleaned.strip()


def _header(headers, name):
    value = headers.get(name)
    return value.strip() if isinstance(value, str) else ""


def _safe_value(value, limit, label, allow_empty=False):
    if not isinstance(value, str):
        raise BadRequest(label + " 必须是字符串")
    if "\r" in value or "\n" in value or "\x00" in value:
        raise BadRequest(label + " 包含非法字符")
    if len(value) > limit:
        raise BadRequest(label + " 过长")
    if not allow_empty and not value:
        raise BadRequest(label + " 不能为空")
    return value


def build_prompt(body, instructions=INSTRUCTIONS):
    request_text = body.get("request")
    context = body.get("context", "")
    tools = body.get("tools", [])
    if not isinstance(request_text, str) or not request_text.strip():
        raise BadRequest("request 必须是非空字符串")
    if not isinstance(context, str):
        raise BadRequest("context 必须是字符串")
    if not isinstance(tools, list):
        raise BadRequest("tools 必须是数组")
    lines = []
    for tool in tools:
        if not isinstance(tool, dict):
            raise BadRequest("tools 的每一项必须是对象")
        tool_id = tool.get("tool_id")
        if not isinstance(tool_id, str) or not tool_id:
            raise BadRequest("tool_id 必须是非空字符串")
        schema_version = tool.get("schema_version", "")
        lines.append("- {} (schema {})".format(tool_id, schema_version))
    if not lines:
        raise BadRequest("tools 不能为空")
    return (
        instructions
        + "\n<tools>\n" + "\n".join(lines) + "\n</tools>\n"
        + "<local_context>\n" + context + "\n</local_context>\n"
        + "<user_request>\n" + request_text + "\n</user_request>\n"
    )


def _default_runtime_dir():
    """Mirror modules/ipc/src/RuntimePaths.cpp when no override is set."""
    home = os.environ.get("HOME") or "/tmp"
    if sys.platform == "darwin":
        return os.path.join(home, "Library", "Application Support", "Klina",
                            "run")
    xdg = os.environ.get("XDG_RUNTIME_DIR", "").strip()
    if xdg:
        return os.path.join(xdg, "klina")
    return os.path.join(home, ".klina", "run")


def build_agent_prompt(body):
    """User-side prompt for the full agent.

    The executor identity, permissions and output contract travel once through
    ``--append-system-prompt``; this function only carries the runtime context
    and the user's original words. Keeping them separate is what stops FULL
    from being injected into the same request twice.
    """
    request_text = body.get("request")
    context = body.get("context", "")
    if not isinstance(request_text, str) or not request_text.strip():
        raise BadRequest("request 必须是非空字符串")
    if not isinstance(context, str):
        raise BadRequest("context 必须是字符串")
    return (
        "<local_context>\n" + context + "\n</local_context>\n"
        + "<user_request>\n" + request_text + "\n</user_request>\n"
    )


def _daemon_settings():
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if not runtime:
        runtime = _default_runtime_dir()
    socket_path = os.environ.get("KLINA_DEVICE_SOCKET", "").strip()
    if not socket_path and runtime:
        socket_path = os.path.join(runtime, "agent-device.sock")
    token = os.environ.get("KLINA_DAEMON_TOKEN", "").strip()
    if not token:
        token_file = os.environ.get("KLINA_DAEMON_TOKEN_FILE", "").strip()
        if not token_file and runtime:
            token_file = os.path.join(runtime, "daemon.token")
        if token_file:
            try:
                with open(token_file, "r", encoding="utf-8") as handle:
                    token = handle.readline().strip()
            except OSError:
                token = ""
    return socket_path, token


def _validate_brain_url(value):
    _safe_value(value, MAX_URL, "大脑地址")
    parsed = urllib.parse.urlparse(value)
    if parsed.scheme not in ("http", "https") or not parsed.netloc:
        raise BadRequest("大脑地址必须是 http(s):// 开头的完整地址")
    return value


def parse_full_agent(headers):
    executor = EXECUTOR_ALIASES.get(
        _header(headers, "x-klina-executor").lower()
    )
    if executor is None:
        raise BadRequest("不支持的外部执行器")
    permission = PERMISSION_ALIASES.get(
        (_header(headers, "x-klina-permission") or "full").lower()
    )
    if permission is None:
        raise BadRequest("执行器权限级别无效")
    base_url = _validate_brain_url(_header(headers, "x-klina-brain-base-url"))
    model = _header(headers, "x-klina-brain-model")
    if model:
        _safe_value(model, MAX_MODEL, "模型名称")
    brain_token = _safe_value(
        _header(headers, "x-klina-brain-token"), MAX_TOKEN, "大脑 API Key"
    )
    socket_path = ""
    daemon_token = ""
    if permission != "ask":
        socket_path, daemon_token = _daemon_settings()
        if not socket_path or not daemon_token:
            raise NotConfigured(
                "全权限 Agent 缺少设备桥：请设置 KLINA_RUNTIME_DIR 指向守护进程的运行目录"
            )
    return {
        "executor": executor,
        "permission": permission,
        "base_url": base_url,
        "model": model or MODEL,
        "brain_token": brain_token,
        "socket_path": socket_path,
        "daemon_token": daemon_token,
    }


def permission_arguments(permission):
    if permission == "ask":
        return ["--permission-mode", "plan"]
    if permission == "edits":
        return ["--permission-mode", "acceptEdits"]
    if permission == "auto":
        return ["--permission-mode", "auto"]
    return ["--dangerously-skip-permissions"]


def _claude_env(brain):
    """A CLI environment with unrelated service credentials removed."""
    drop_prefixes = (
        "ANTHROPIC_", "CLAUDE_CODE_", "OPENAI_", "AWS_", "AZURE_",
        "GOOGLE_", "GEMINI_", "GITHUB_", "GH_", "HF_", "HUGGINGFACE_",
        "KLINA_",
    )
    env = {}
    for key, value in os.environ.items():
        if key.startswith(drop_prefixes):
            continue
        env[key] = value
    if brain is not None:
        env["ANTHROPIC_BASE_URL"] = brain["base_url"]
        env["ANTHROPIC_AUTH_TOKEN"] = brain["brain_token"]
        env["ANTHROPIC_API_KEY"] = brain["brain_token"]
        if brain.get("model"):
            env["ANTHROPIC_MODEL"] = brain["model"]
    # Startup work that adds latency but nothing to a one-shot turn.
    env["CLAUDE_CODE_DISABLE_NONESSENTIAL_TRAFFIC"] = "1"
    env["DISABLE_TELEMETRY"] = "1"
    env["DISABLE_ERROR_REPORTING"] = "1"
    # The brain model is a provider id served by ANTHROPIC_BASE_URL, not one in
    # the Claude Code catalog (deepseek-chat, for example). A CLI update made an
    # unknown id a hard exit in some invocations, which surfaced as "claude
    # 退出码 1: unrecognized_model" and failed the whole turn. This is the
    # documented switch back to trusting the endpoint.
    env["CLAUDE_CODE_DISABLE_UNKNOWN_MODEL_WINDOW_ENFORCEMENT"] = "1"
    return env


def _collect_stream(text):
    """(result document, tool names) from --output-format stream-json.

    The agent loop is invisible in a single JSON blob: a turn that spent
    18 round trips looked exactly like one long generation. The stream
    carries every assistant message, so the tool calls can be counted and
    attributed while the final result keeps its usual shape.
    """
    document = None
    tools = []
    for line in text.splitlines():
        line = line.strip()
        if not line:
            continue
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict):
            continue
        kind = event.get("type")
        if kind == "assistant":
            content = (event.get("message") or {}).get("content") or []
            for block in content:
                if isinstance(block, dict) and block.get("type") == "tool_use":
                    tools.append(str(block.get("name") or "tool"))
        elif kind == "result":
            document = event
    if document is None:
        raise BadRequest("claude 没有返回可解析的结果")
    document["_tool_calls"] = tools
    return document


def _trace_path():
    explicit = os.environ.get("KLINA_BRIDGE_TRACE", "").strip()
    if explicit:
        return os.path.abspath(explicit)
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    base = runtime or tempfile.gettempdir()
    return os.path.join(base, "bridge-trace.jsonl")


def _runtime_dir():
    """The directory the daemon and the bridge share for turn evidence."""
    return (os.environ.get("KLINA_RUNTIME_DIR", "").strip()
            or tempfile.gettempdir())


def read_runtime_context():
    """Read the desktop's viewport snapshot for metrics.

    The daemon owns per-turn injection; this is a read-only copy for the
    metrics record. A missing or malformed file is unavailable, never a
    guessed resolution.
    """
    path = os.path.join(_runtime_dir(), "visual-runtime-context.json")
    try:
        with open(path, "r", encoding="utf-8") as handle:
            text = handle.read(16 * 1024 + 1)
        if len(text) > 16 * 1024:
            return {"availability": "unavailable"}
        document = json.loads(text)
    except (OSError, ValueError):
        return {"availability": "unavailable"}
    if (not isinstance(document, dict)
            or document.get("schema") != "klina.visual-runtime-context.v1"):
        return {"availability": "unavailable"}
    display = document.get("display")
    display = display if isinstance(display, dict) else {}
    return {
        "availability": "reported",
        "revision": document.get("revision"),
        "viewport_css": display.get("viewport_css"),
        "source": document.get("source"),
        "status": document.get("status"),
        "measured_at": document.get("measured_at"),
        "heartbeat_at": document.get("heartbeat_at"),
        "context_id": document.get("context_id"),
        "desktop_pid": document.get("desktop_pid"),
    }


def _desktop_log_path():
    explicit = os.environ.get("KLINA_DESKTOP_LOG", "").strip()
    if explicit:
        return explicit
    return os.path.join(_runtime_dir(), "desktop.log")


def _turn_metrics_path():
    explicit = os.environ.get("KLINA_TURN_METRICS_FILE", "").strip()
    if explicit:
        return explicit
    return os.path.join(_runtime_dir(), "context", "turn-metrics.jsonl")


def _display_status_path():
    explicit = os.environ.get("KLINA_DISPLAY_STATUS", "").strip()
    if explicit:
        return explicit
    # AssistantWindow writes this beside the display root, not inside it.
    return os.path.join(os.path.dirname(display_root()),
                        "display-status.jsonl")


def _line_count(path):
    """Complete lines currently in *path*; a missing file has none.

    Used as the start offset for the runner's tailing sources so history from
    an earlier turn can never refresh this turn's progress or gate state.
    """
    if not path:
        return 0
    try:
        with open(path, "rb") as handle:
            return handle.read().count(b"\n")
    except OSError:
        return 0


def _gate_start_line(path, turn_id):
    """First gate line that belongs to *turn_id*.

    The desktop writes ``holding ... for turn <id>`` before the bridge spawns
    the CLI, so the current EOF would skip the opening line of this very turn.
    Start at the last holding line for this turn instead; if there is none
    yet, start at EOF so an earlier turn's failure cannot be inherited.
    """
    if not path or not turn_id:
        return 0
    needle = "holding text and speech for turn {}".format(turn_id)
    try:
        with open(path, "r", encoding="utf-8", errors="replace") as handle:
            lines = handle.readlines()
    except OSError:
        return _line_count(path)
    for index in range(len(lines) - 1, -1, -1):
        if needle in lines[index]:
            return index
    return len(lines)


def _runner_config(absolute_timeout=None):
    """Production D0 defaults, with an env seam for short budgets.

    The seam lets a caller exercise the real process-group path without
    waiting 600 s.  Unset variables keep the production values.
    """
    def number(name, default):
        try:
            return float(os.environ.get(name, default))
        except (TypeError, ValueError):
            return float(default)

    values = {
        "no_progress_timeout_s": number("KLINA_D0_NO_PROGRESS_S", 180.0),
        "thinking_grace_s": number("KLINA_D0_THINKING_GRACE_S", 600.0),
        "absolute_timeout_s": number("KLINA_D0_ABSOLUTE_TIMEOUT_S", 1200.0),
        "sigterm_wait_s": number("KLINA_D0_SIGTERM_WAIT_S", 15.0),
        "sigkill_wait_s": number("KLINA_D0_SIGKILL_WAIT_S", 5.0),
        "poll_interval_s": number("KLINA_D0_POLL_S", 1.0),
    }
    if absolute_timeout is not None and absolute_timeout > 0:
        values["absolute_timeout_s"] = min(
            values["absolute_timeout_s"], absolute_timeout)
    return progress_runner.RunnerConfig(**values).validated()


def _skip_snapshot(**_kwargs):
    """No workspace exists for a non-agent CLI call; nothing to snapshot."""
    return {}


def _iso_time(wall_seconds):
    return time.strftime(
        "%Y-%m-%dT%H:%M:%S", time.localtime(wall_seconds)
    ) + ".{:03d}".format(int((wall_seconds % 1) * 1000))


class _TurnTrace:
    """Timing trace for one CLI turn.

    The final result only says how long the whole turn took. This records the
    arrival time of each stream event, the first text delta, every assistant
    message and tool round trip, and the display publication, so a slow turn
    can be attributed instead of guessed at. No prompt or reply text is
    written: only counts, ids and timings.
    """

    def __init__(self, mode):
        self.mode = mode
        self.started = time.monotonic()
        self.wall_started = time.time()
        self.trace_id = "{}-{}".format(
            os.getpid(), int(self.wall_started * 1000))
        self.path = _trace_path()
        self.first_token_ms = None
        self.first_text_ms = None
        self.assistant_messages = 0
        self.pending_tools = {}
        self.tool_calls = []
        self.tool_results = []
        self.classify_tool_results = (
            os.environ.get("KLINA_TOOL_RESULT_TYPES", "0").strip() == "1")
        self.result = None
        self._disabled = False
        self._record("turn_start")

    @staticmethod
    def _content_types(raw):
        """Classify one tool result without keeping its content.

        Bytes are the serialized JSON of each content block, i.e. the same
        budget the model pays. MIME is the only detail kept for images; no
        text, path or base64 payload is stored.
        """
        summary = {}

        def entry(kind):
            return summary.setdefault(
                kind, {"count": 0, "bytes": 0, "mimes": {}})

        blocks = raw if isinstance(raw, list) else [raw]
        for block in blocks:
            if isinstance(block, dict):
                kind = str(block.get("type") or "unknown")
            else:
                kind = "text"
            if kind not in ("text", "image"):
                kind = "unknown"
            try:
                size = len(json.dumps(block, ensure_ascii=False)
                           .encode("utf-8"))
            except (TypeError, ValueError):
                size = 0
            item = entry(kind)
            item["count"] += 1
            item["bytes"] += size
            if kind == "image":
                source = block.get("source") if isinstance(block, dict) else {}
                mime = (source.get("media_type")
                        if isinstance(source, dict) else None)
                mime = str(mime or "unknown")[:80]
                item["mimes"][mime] = item["mimes"].get(mime, 0) + 1
        return summary

    def _record(self, event, at=None, **fields):
        if self._disabled:
            return
        at = time.monotonic() if at is None else at
        wall = self.wall_started + (at - self.started)
        entry = {
            "ts": _iso_time(wall),
            "trace_id": self.trace_id,
            "mode": self.mode,
            "event": event,
            "t_ms": round((at - self.started) * 1000.0, 1),
        }
        entry.update(fields)
        try:
            with open(self.path, "a", encoding="utf-8") as handle:
                handle.write(json.dumps(entry, ensure_ascii=False) + "\n")
        except OSError:
            # Telemetry must never break a turn.
            self._disabled = True

    def _ms(self, at):
        return round((at - self.started) * 1000.0, 1)

    def observe(self, at, line):
        line = line.strip()
        if not line:
            return
        try:
            event = json.loads(line)
        except ValueError:
            return
        if not isinstance(event, dict):
            return
        kind = event.get("type")

        if kind == "stream_event":
            self._observe_stream_event(at, event.get("event") or {})
            return

        if kind == "assistant":
            message = event.get("message") or {}
            content = message.get("content") or []
            text_chars = 0
            thinking_chars = 0
            tool_calls = []
            for block in content:
                if not isinstance(block, dict):
                    continue
                if block.get("type") == "text":
                    text_chars += len(str(block.get("text") or ""))
                elif block.get("type") == "thinking":
                    thinking_chars += len(str(
                        block.get("thinking")
                        or block.get("text") or ""))
                elif block.get("type") == "tool_use":
                    tool_id = str(block.get("id") or "")
                    name = str(block.get("name") or "tool")
                    try:
                        payload = json.dumps(
                            block.get("input") or {}, ensure_ascii=False)
                    except (TypeError, ValueError):
                        payload = ""
                    call = {
                        "name": name,
                        "tool_use_id": tool_id,
                        "input_bytes": len(payload.encode("utf-8")),
                    }
                    tool_calls.append(call)
                    self.tool_calls.append(call)
                    self.pending_tools[tool_id] = {
                        "name": name,
                        "started": at,
                    }
            self.assistant_messages += 1
            if self.first_token_ms is None and (text_chars or thinking_chars):
                self.first_token_ms = self._ms(at)
                self._record(
                    "first_token", at=at,
                    source=("assistant_message_text" if text_chars
                            else "assistant_message_thinking"),
                    text_chars=text_chars, thinking_chars=thinking_chars)
            if self.first_text_ms is None and text_chars:
                self.first_text_ms = self._ms(at)
            self._record(
                "assistant_message", at=at,
                index=self.assistant_messages,
                text_chars=text_chars,
                thinking_chars=thinking_chars,
                tool_calls=tool_calls,
            )
            return

        if kind == "user":
            message = event.get("message") or {}
            content = message.get("content") or []
            if not isinstance(content, list):
                return
            for block in content:
                if not isinstance(block, dict):
                    continue
                if block.get("type") != "tool_result":
                    continue
                tool_id = str(block.get("tool_use_id") or "")
                info = self.pending_tools.pop(tool_id, None)
                name = info["name"] if info else "tool"
                duration = (
                    self._ms(at) - self._ms(info["started"])
                    if info else None
                )
                raw = block.get("content")
                try:
                    result_bytes = len(json.dumps(
                        raw, ensure_ascii=False).encode("utf-8"))
                except (TypeError, ValueError):
                    result_bytes = 0
                record = {
                    "name": name,
                    "tool_use_id": tool_id,
                    "duration_ms": (round(duration, 1)
                                    if duration is not None else None),
                    "result_bytes": result_bytes,
                    "is_error": bool(block.get("is_error")),
                }
                if self.classify_tool_results:
                    record["content_types"] = self._content_types(raw)
                self.tool_results.append(record)
                self._record("tool_result", at=at, **record)
            return

        if kind == "result":
            usage = event.get("usage") or {}
            output_details = usage.get("output_tokens_details") or {}
            self.result = {
                "duration_ms": event.get("duration_ms"),
                "duration_api_ms": event.get("duration_api_ms"),
                "num_turns": event.get("num_turns"),
                "input_tokens": usage.get("input_tokens"),
                "output_tokens": usage.get("output_tokens"),
                "thinking_tokens": output_details.get("thinking_tokens"),
                "cache_read_input_tokens":
                    usage.get("cache_read_input_tokens"),
                "cache_creation_input_tokens":
                    usage.get("cache_creation_input_tokens"),
                "total_cost_usd": event.get("total_cost_usd"),
                "is_error": bool(event.get("is_error")),
            }
            self._record("result", at=at, **self.result)

    def _observe_stream_event(self, at, event):
        if not isinstance(event, dict):
            return
        kind = event.get("type")
        if kind == "message_start":
            self._record("model_turn_start", at=at)
        elif kind == "content_block_delta":
            delta = event.get("delta") or {}
            delta_type = delta.get("type")
            if delta_type == "text_delta":
                text = str(delta.get("text") or "")
                if self.first_token_ms is None:
                    self.first_token_ms = self._ms(at)
                    self._record(
                        "first_token", at=at, source="stream_text_delta",
                        text_chars=len(text))
                if self.first_text_ms is None:
                    self.first_text_ms = self._ms(at)
            elif delta_type == "thinking_delta":
                thinking = str(delta.get("thinking") or "")
                if self.first_token_ms is None:
                    self.first_token_ms = self._ms(at)
                    self._record(
                        "first_token", at=at, source="stream_thinking_delta",
                        thinking_chars=len(thinking))
            elif delta_type == "input_json_delta":
                payload = str(delta.get("partial_json") or "")
                if self.first_token_ms is None:
                    self.first_token_ms = self._ms(at)
                    self._record(
                        "first_token", at=at, source="stream_tool_input_delta",
                        input_chars=len(payload))

    def note_exit(self, returncode):
        self._record("cli_exit", returncode=returncode)

    def summary(self):
        durations = [
            (item.get("duration_ms"), item.get("name"))
            for item in self.tool_results
            if item.get("duration_ms") is not None
        ]
        slowest = max(durations) if durations else (None, None)
        display = next(
            (item for item in self.tool_results
             if "display_publish" in str(item.get("name") or "")),
            None,
        )
        craft = [
            item for item in self.tool_results
            if "craft_index" in str(item.get("name") or "")
            or "craft_read" in str(item.get("name") or "")
        ]
        craft_index_calls = sum(
            1 for item in craft
            if "craft_index" in str(item.get("name") or ""))
        craft_read_calls = sum(
            1 for item in craft
            if "craft_read" in str(item.get("name") or ""))
        craft_failed_calls = sum(
            1 for item in craft if item.get("is_error"))
        craft_bytes = [item.get("result_bytes") for item in craft]
        craft_durations = [item.get("duration_ms") for item in craft]
        result = self.result or {}
        by_name = {}
        for call in self.tool_calls:
            entry = by_name.setdefault(
                call["name"], {"calls": 0, "input_bytes": 0,
                               "results": 0, "output_bytes": 0,
                               "errors": 0})
            entry["calls"] += 1
            entry["input_bytes"] += call["input_bytes"]
        for item in self.tool_results:
            entry = by_name.setdefault(
                item["name"], {"calls": 0, "input_bytes": 0,
                               "results": 0, "output_bytes": 0,
                               "errors": 0})
            entry["results"] += 1
            if item.get("is_error"):
                entry["errors"] += 1
            if item.get("result_bytes") is not None:
                entry["output_bytes"] += item["result_bytes"]
        content_types = {}
        for item in self.tool_results:
            for kind, value in (item.get("content_types") or {}).items():
                target = content_types.setdefault(
                    kind, {"count": 0, "bytes": 0, "mimes": {}})
                target["count"] += value.get("count", 0)
                target["bytes"] += value.get("bytes", 0)
                for mime, count in (value.get("mimes") or {}).items():
                    target["mimes"][mime] = (
                        target["mimes"].get(mime, 0) + count)
        # Usage comes from the CLI's final `result` event exactly once. Never
        # sum per-message or stream_event usage here: that counts the same
        # turn repeatedly.
        payload = {
            "first_token_ms": self.first_token_ms,
            "first_text_ms": self.first_text_ms,
            "tools": len(self.tool_results),
            "tool_calls": len(self.tool_calls),
            "tool_input_bytes": sum(
                item["input_bytes"] for item in self.tool_calls),
            "tool_output_bytes": (
                None if any(item.get("result_bytes") is None
                            for item in self.tool_results)
                else sum(item["result_bytes"]
                         for item in self.tool_results)),
            "tool_result_types": content_types,
            "tool_calls_by_name": by_name,
            "slowest_tool": slowest[1],
            "slowest_tool_ms": slowest[0],
            "display_publish_ms": (
                display.get("duration_ms") if display else None),
            "assistant_messages": self.assistant_messages,
            "num_turns": result.get("num_turns"),
            "usage_scope": "cli_turn",
            "input_tokens": result.get("input_tokens"),
            "output_tokens": result.get("output_tokens"),
            "thinking_tokens": result.get("thinking_tokens"),
            "cache_read_input_tokens":
                result.get("cache_read_input_tokens"),
            "cache_creation_input_tokens":
                result.get("cache_creation_input_tokens"),
            "total_cost_usd": result.get("total_cost_usd"),
            "craft_index_calls": craft_index_calls,
            "craft_read_calls": craft_read_calls,
            "craft_total_calls": len(craft),
            "craft_failed_calls": craft_failed_calls,
            "craft_result_bytes": (
                sum(craft_bytes)
                if craft and all(value is not None for value in craft_bytes)
                else (0 if not craft else None)),
            "craft_duration_ms": (
                round(sum(craft_durations), 1)
                if craft and all(value is not None
                                 for value in craft_durations)
                else (0 if not craft else None)),
            "total_ms": round(
                (time.monotonic() - self.started) * 1000.0, 1),
            "path": self.path,
        }
        return payload

    def finish(self):
        summary = self.summary()
        self._record("turn_end", **summary)
        return summary


class _TurnStream:
    """Convert CLI stream-json lines into the turn event contract.

    Events carry ids, timings and tool names only. Tool arguments, tool
    results, thinking, prompts and credentials never leave this object.
    Reply text is streamed only when the model is already writing plain text;
    a structured JSON envelope is held until it can be parsed, then its
    ``reply`` is emitted once. That prevents braces and field names from
    reaching the speech path.
    """

    SCHEMA = "klina.turn_event.v1"

    def __init__(self, session_id, turn_id, write):
        self.session_id = str(session_id or "")[:160]
        self.turn_id = str(turn_id or "")[:160]
        self._write = write
        self.seq = 0
        self.started = time.monotonic()
        self.pending = {}
        self.text_parts = []
        self.json_mode = False
        self.emitted_text = False
        self.final_text_sent = False
        self.usage = None
        self.audit_path = ""
        self.published = set()
        # Durable evidence for the daemon's agent_events. The HTTP stream is
        # ephemeral; these few lifecycle facts survive the turn. Bounds match
        # the ingestion contract: <=256 events, <=8 KiB per payload.
        self.durable = []
        self._durable_bytes = 0
        self.process_pid = None
        self.process_pgid = None

    def _durable(self, kind, payload):
        # The array also rides the final turn_complete event, whose line must
        # stay under the daemon's 64 KiB stream-line cap. Keep a 32 KiB budget
        # in addition to the per-event limit.
        if len(self.durable) >= 256:
            return
        try:
            encoded = json.dumps(payload, ensure_ascii=False,
                                 separators=(",", ":"))
        except (TypeError, ValueError):
            return
        size = len(encoded.encode("utf-8"))
        if size > 8192 or self._durable_bytes + size > 32 * 1024:
            return
        self._durable_bytes += size
        self.durable.append({"kind": kind, "payload": payload})

    def durable_events(self):
        return list(self.durable)

    def process_started(self, pid, pgid):
        self.process_pid = pid
        self.process_pgid = pgid
        self._durable("agent_process_started", {
            "executor": "claude_code",
            "pid": pid,
            "pgid": pgid,
            "started_at": round(time.time() * 1000.0),
        })

    def process_exited(self, exit_code):
        self._durable("agent_process_exited", {
            "executor": "claude_code",
            "pid": self.process_pid,
            "exit_code": exit_code,
            "finished_at": round(time.time() * 1000.0),
        })

    def process_crashed(self, error):
        self._durable("agent_process_crashed", {
            "executor": "claude_code",
            "pid": self.process_pid,
            "error": str(error)[:120],
            "finished_at": round(time.time() * 1000.0),
        })

    def emit(self, event, data=None):
        self.seq += 1
        payload = {
            "schema": self.SCHEMA,
            "event": event,
            "session_id": self.session_id,
            "turn_id": self.turn_id,
            "seq": self.seq,
            "timestamp": round(
                (time.monotonic() - self.started) * 1000.0, 1),
            "data": data or {},
        }
        try:
            self._write(payload)
        except (OSError, ValueError):
            # A disconnected client must not kill the turn. The durable reply
            # still reaches the daemon through the normal response path.
            self._write = lambda _payload: None

    def _on_text(self, text):
        if not text:
            return
        if not self.text_parts:
            self.json_mode = text.lstrip().startswith("{")
        self.text_parts.append(text)
        if not self.json_mode:
            self.emitted_text = True
            self.emit("text_delta", {"text": text, "channel": "reply"})

    def _on_tool_use(self, block):
        tool_id = str(block.get("id") or "")
        name = str(block.get("name") or "tool")
        self.pending[tool_id] = {"name": name, "started": time.monotonic()}
        self.emit("tool_start", {"tool": name, "tool_use_id": tool_id})
        self._durable("tool_call_started", {
            "tool": name,
            "tool_call_id": tool_id,
            "started_at": round(time.time() * 1000.0),
        })

    def _on_tool_result(self, block):
        tool_id = str(block.get("tool_use_id") or "")
        info = self.pending.pop(tool_id, None)
        name = info["name"] if info else "tool"
        duration = None
        if info is not None:
            duration = round(
                (time.monotonic() - info["started"]) * 1000.0, 1)
        raw = block.get("content")
        try:
            result_bytes = len(json.dumps(
                raw, ensure_ascii=False).encode("utf-8"))
        except (TypeError, ValueError):
            result_bytes = 0
        is_error = bool(block.get("is_error"))
        self.emit("tool_complete", {
            "tool": name,
            "tool_use_id": tool_id,
            "duration_ms": duration,
            "result_bytes": result_bytes,
            "is_error": is_error,
        })
        self._durable("tool_call_finished", {
            "tool": name,
            "tool_call_id": tool_id,
            "duration_ms": duration,
            "result_bytes": result_bytes,
            "outcome": "failed" if is_error else "succeeded",
            "finished_at": round(time.time() * 1000.0),
        })
        if "display" in name:
            self._publish_artifacts()

    def _publish_artifacts(self):
        if not self.audit_path:
            return
        try:
            manifests = read_display_publications(self.audit_path)
        except OSError:
            return
        for manifest in manifests:
            if not isinstance(manifest, dict):
                continue
            manifest_turn = manifest.get("turn_id")
            if manifest_turn and self.turn_id and manifest_turn != self.turn_id:
                # The audit file is per-turn already; this is the second
                # identity check, so a copied manifest cannot cross turns.
                sys.stderr.write(
                    "[bridge] display dropped: manifest turn {} != {}\n"
                    .format(manifest_turn, self.turn_id))
                continue
            key = json.dumps(manifest, ensure_ascii=False, sort_keys=True)
            if key in self.published:
                continue
            self.published.add(key)
            self.emit("artifact_published", {
                "artifact_id": manifest.get("artifact_id"),
                "revision": manifest.get("version"),
                "turn_id": manifest_turn or self.turn_id,
                "content_hash": manifest.get("content_hash", ""),
                "manifest": manifest,
            })

    def observe(self, event):
        if not isinstance(event, dict):
            return
        kind = event.get("type")
        if kind == "stream_event":
            inner = event.get("event") or {}
            if inner.get("type") == "content_block_delta":
                delta = inner.get("delta") or {}
                if delta.get("type") == "text_delta":
                    self._on_text(str(delta.get("text") or ""))
            return
        if kind == "assistant":
            content = (event.get("message") or {}).get("content") or []
            for block in content:
                if isinstance(block, dict) and block.get("type") == "tool_use":
                    self._on_tool_use(block)
            return
        if kind == "user":
            content = (event.get("message") or {}).get("content") or []
            if not isinstance(content, list):
                return
            for block in content:
                if isinstance(block, dict) and \
                        block.get("type") == "tool_result":
                    self._on_tool_result(block)
            return
        if kind == "result":
            self.usage = event.get("usage") or {}

    def finish(self, proposal, status="completed"):
        reply = proposal.get("reply") if isinstance(proposal, dict) else ""
        if isinstance(reply, str) and reply and not self.final_text_sent:
            if self.json_mode or not self.emitted_text:
                self.emit("text_delta", {"text": reply, "channel": "reply"})
                self.emitted_text = True
            else:
                streamed = "".join(self.text_parts)
                if reply.startswith(streamed) and len(reply) > len(streamed):
                    self.emit("text_delta", {
                        "text": reply[len(streamed):], "channel": "reply"})
                elif reply != streamed:
                    # The final reply corrected an earlier fragment. Send the
                    # corrected suffix; the desktop reconciles the spoken
                    # prefix instead of replaying it.
                    self.emit("text_delta", {
                        "text": reply, "channel": "reply", "correction": True})
            self.final_text_sent = True
        self.emit("turn_complete", {
            "status": status,
            "usage": self.usage or {},
            "proposal": proposal if isinstance(proposal, dict) else {},
        })

    def fail(self, code, message):
        self.emit("turn_error", {
            "code": str(code or "turn_error")[:80],
            "message": str(message or "")[:500],
        })


def encode_stream_chunk(payload):
    """One HTTP chunk carrying one NDJSON line.

    The trailing newline is the framing: HTTP chunk boundaries are invisible
    to the reader (curl decodes them), so without it every event is
    concatenated into one unparseable line on the daemon side.
    """
    data = (json.dumps(payload, ensure_ascii=False,
                       separators=(",", ":")) + "\n").encode("utf-8")
    return "{:x}\r\n".format(len(data)).encode("ascii") + data + b"\r\n"


def _controller_alive(controller):
    if controller.poll() is None:
        return True
    probe = getattr(controller, "group_alive", None)
    if callable(probe):
        try:
            return bool(probe())
        except OSError:
            return False
    return False


def _terminate_controller(controller, config):
    """Stop the whole CLI group after an unexpected bridge-side exception."""
    try:
        controller.terminate()
    except OSError:
        pass
    deadline = time.monotonic() + config.sigterm_wait_s
    while _controller_alive(controller) and time.monotonic() < deadline:
        time.sleep(min(config.poll_interval_s,
                       max(0.01, deadline - time.monotonic())))
    if _controller_alive(controller):
        try:
            controller.kill()
        except OSError:
            pass


def _run_controller(arguments, env, workdir, timeout, trace, on_event,
                    streaming, turn_id="", session_id="", lifecycle=None):
    """The single production path: spawn, watch and stop the CLI once.

    The D0 runner owns the subprocess lifecycle: it starts the CLI in its own
    process group, drains stdout, tails the real trace/gate files, applies the
    180/600/1200 s decisions, signals the group and captures an abort
    snapshot.  This function only supplies arguments, evidence paths and the
    line observer that records the trace and feeds the streaming reply.
    """
    turn_id = turn_id or "bridge-cli-{}".format(os.urandom(8).hex())
    # Cancellation fence: never spawn for a turn that was already cancelled
    # while it queued for a session lock or a scene slot.
    if _cancel_requested(turn_id):
        raise TurnCancelled("turn cancelled before spawn")
    config = _runner_config(timeout)
    trace_path = getattr(trace, "path", None) if trace is not None else None
    desktop_log = _desktop_log_path()

    sources = []
    trace_start_line = 0
    gate_start_line = 0
    if streaming and trace_path:
        trace_start_line = _line_count(trace_path)
        sources.append(progress_runner.JsonlEventSource(
            trace_path, start_line=trace_start_line))
        gate_start_line = _gate_start_line(desktop_log, turn_id)
        sources.append(progress_runner.GateLogSource(
            desktop_log, turn_id, start_line=gate_start_line))
    source = progress_runner.CompositeEventSource(sources)

    snapshot_kwargs = {}
    if trace_path:
        snapshot_kwargs = {
            "runtime_dir": _runtime_dir(),
            "workspace_dir": workdir or "",
            "display_dir": display_root(),
            "trace_path": trace_path,
            "trace_start_line": trace_start_line,
            "metrics_path": _turn_metrics_path(),
            "desktop_log": desktop_log,
            "gate_start_line": gate_start_line,
            "display_status_path": _display_status_path(),
        }

    def observe_line(at, line):
        if trace is not None:
            trace.observe(at, line)
        if on_event is None:
            return
        try:
            parsed = json.loads(line)
        except (TypeError, ValueError):
            return
        if isinstance(parsed, dict):
            try:
                on_event(parsed)
            except Exception:  # noqa: BLE001 - never break the turn
                pass

    controller = progress_runner.SubprocessController(
        arguments, env=env, cwd=workdir, stream=True)
    # The window between the fence above and this attach is tiny but real;
    # losing that race must still stop the child, not run it to completion.
    if not _attach_controller(turn_id, controller):
        _terminate_controller(controller, config)
        controller.close()
        raise TurnCancelled("turn cancelled during spawn")
    if lifecycle is not None:
        lifecycle.process_started(getattr(controller, "pid", None),
                                  getattr(controller, "pgid", None))
    try:
        result = progress_runner.run_turn(
            session_id=session_id or "",
            turn_id=turn_id,
            controller=controller,
            event_source=source,
            config=config,
            trace_id=getattr(trace, "trace_id", None),
            line_observer=observe_line,
            # A non-agent call has no workspace and no trace evidence; there
            # is nothing honest to snapshot.  Agent turns use the default
            # writer.
            snapshotter=None if trace_path else _skip_snapshot,
            snapshot_kwargs=snapshot_kwargs,
        )
    except BaseException as error:
        _terminate_controller(controller, config)
        controller.close()
        if lifecycle is not None:
            lifecycle.process_crashed(type(error).__name__)
        raise
    runner_info = result.get("runner") or {}
    process_info = runner_info.get("process") or {}
    sys.stderr.write(
        "[bridge][d0] state={} reason={} pid={} pgid={} events={} "
        "progress={} errors={} sigterm={} sigkill={} snapshot={}\n".format(
            result.get("state"), result.get("termination_reason"),
            process_info.get("pid"), process_info.get("pgid"),
            (runner_info.get("counts") or {}).get("events"),
            (runner_info.get("counts") or {}).get("progress"),
            (runner_info.get("counts") or {}).get("source_errors"),
            result.get("sigterm_sent"), result.get("sigkill_sent"),
            result.get("snapshot_path")))
    stdout_text = controller.stdout_text()
    stderr_text = controller.stderr_text()
    returncode = result.get("exit_code")
    if returncode is None:
        returncode = controller.poll()
    controller.close()
    if lifecycle is not None:
        lifecycle.process_exited(returncode)
    if trace is not None:
        trace.note_exit(returncode)
    # A killed subprocess exits with a signal and no output. Report the real
    # reason instead of letting the caller interpret that as a planner error.
    if _cancel_requested(turn_id):
        raise TurnCancelled("turn cancelled while running")
    if result.get("state") == "ABORTED":
        budget = (timeout if timeout is not None
                  else result.get("termination_reason"))
        raise subprocess.TimeoutExpired(arguments[0], budget)
    return stdout_text, stderr_text, returncode


def _run_streaming(arguments, env, workdir, timeout, trace,
                   on_event=None, turn_id="", session_id="", lifecycle=None):
    """Read stream-json line by line so each event keeps its arrival time."""
    return _run_controller(
        arguments, env, workdir, timeout, trace, on_event,
        streaming=True, turn_id=turn_id, session_id=session_id,
        lifecycle=lifecycle)


def _run_cli(arguments, env, timeout, stream=False, workdir=None,
             on_event=None, turn_id="", session_id="", lifecycle=None):
    """Run one CLI turn, optionally inside the caller's turn workspace.

    When ``workdir`` is given the caller owns its lifetime; otherwise this
    function keeps the historical throw-away temp directory. The workspace
    path is passed by keyword so existing callers stay valid.
    """
    trace = None
    if stream:
        arguments = list(arguments)
        try:
            index = arguments.index("--output-format")
            arguments[index + 1] = "stream-json"
            arguments.insert(index + 2, "--verbose")
            arguments.insert(index + 3, "--include-partial-messages")
            trace = _TurnTrace("full")
        except ValueError:
            stream = False
    if workdir is not None:
        return _run_cli_at(arguments, env, timeout, stream, trace, workdir,
                           on_event, turn_id=turn_id, session_id=session_id,
                           lifecycle=lifecycle)
    with tempfile.TemporaryDirectory(prefix="klina-claude-") as temporary:
        return _run_cli_at(arguments, env, timeout, stream, trace, temporary,
                           on_event, turn_id=turn_id, session_id=session_id,
                           lifecycle=lifecycle)


def _run_cli_at(arguments, env, timeout, stream, trace, workdir,
                on_event=None, turn_id="", session_id="", lifecycle=None):
    if stream:
        stdout_text, stderr_text, returncode = _run_streaming(
            arguments, env, workdir, timeout, trace, on_event,
            turn_id=turn_id, session_id=session_id, lifecycle=lifecycle)
    else:
        stdout_text, stderr_text, returncode = _run_controller(
            arguments, env, workdir, timeout, None, None,
            streaming=False, turn_id=turn_id, session_id=session_id,
            lifecycle=lifecycle)
    if returncode != 0:
        detail = (stderr_text or stdout_text or "").strip()[-400:]
        # The CLI often reduces a provider failure (a 402 billing error, for
        # example) to a one-line "unrecognized_model" banner. Keep the whole
        # stderr in the bridge log so the real cause is visible next time a
        # turn dies here. No prompt text is logged.
        sys.stderr.write(
            "[bridge][debug] exit={} stderr={!r}\n".format(
                returncode, (stderr_text or "")[-2000:]))
        if trace is not None:
            trace.finish()
        raise RuntimeError(
            "claude 退出码 {}：{}".format(returncode, detail or "无输出")
        )
    if stream:
        document = _collect_stream(stdout_text)
    else:
        try:
            document = json.loads(stdout_text)
        except json.JSONDecodeError:
            raise BadRequest("claude 没有返回可解析的结果")
    if not isinstance(document, dict):
        raise BadRequest("claude 返回的不是 JSON 对象")
    # Every CLI invocation is paid. Record it before any error path so a
    # charged-but-failed turn is settled as reported, not as unknown.
    _TURN_CHARGE.add(document)
    if document.get("is_error"):
        if trace is not None:
            trace.finish()
        raise RuntimeError(str(document.get("result") or "claude 报告错误"))
    # Where the wall time went, straight from the CLI: one turn can be one
    # long generation or several tool round trips, and only this tells them
    # apart. api_ms excludes local startup; duration_ms includes it.
    usage = document.get("usage") or {}
    sys.stderr.write(
        "[bridge] cli timing: wall={}ms api={}ms turns={} in={} out={} "
        "cache_read={}\n".format(
            document.get("duration_ms"), document.get("duration_api_ms"),
            document.get("num_turns"), usage.get("input_tokens"),
            usage.get("output_tokens"),
            usage.get("cache_read_input_tokens")))
    calls = document.get("_tool_calls") or []
    if calls:
        tally = {}
        for name in calls:
            tally[name] = tally.get(name, 0) + 1
        sys.stderr.write("[bridge] tools: {}\n".format(
            " ".join("{}×{}".format(name, count)
                     for name, count in sorted(tally.items()))))
    if trace is not None:
        summary = trace.finish()
        # Internal only: turn_metrics.py reads this after the turn. It is not
        # copied into the normalized reply, so no trace reaches the client.
        document["_klina_trace"] = summary
        sys.stderr.write(
            "[bridge] trace: first_token={}ms first_text={}ms tools={} "
            "slowest={}ms display_publish={}ms total={}ms file={}\n".format(
                summary["first_token_ms"], summary["first_text_ms"],
                summary["tools"], summary["slowest_tool_ms"],
                summary["display_publish_ms"], summary["total_ms"],
                summary["path"]))
    return document


def run_claude(prompt):
    arguments = [
        CLAUDE_BIN,
        "-p",
        "--output-format", "json",
        "--tools", "",
        "--restricted",
        "--strict-mcp-config",
        "--no-session-persistence",
        "--json-schema", json.dumps(SCHEMA, ensure_ascii=False),
    ]
    if MODEL:
        arguments.extend(["--model", MODEL])
    arguments.append(prompt)
    document = _run_cli(arguments, _claude_env(None), TIMEOUT)
    structured = document.get("structured_output")
    if isinstance(structured, dict):
        return structured
    return parse_json_text(str(document.get("result") or ""))


def write_mcp_config(socket_path, daemon_token, scene_scope="",
                     scene_dir="", workspace="", turn_id="", session_id=""):
    directory = tempfile.mkdtemp(prefix="klina-claude-mcp-")
    os.chmod(directory, 0o700)
    path = os.path.join(directory, "mcp.json")
    audit_path = os.path.join(directory, "audit.jsonl")
    audit_descriptor = os.open(
        audit_path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    os.close(audit_descriptor)
    mcp_env = {
        "KLINA_DEVICE_SOCKET": socket_path,
        "KLINA_DAEMON_TOKEN": daemon_token,
        "KLINA_MCP_AUDIT_FILE": audit_path,
        # The MCP tool writes artifacts here; the desktop reads them from the
        # same root. Passing it explicitly keeps a custom runtime directory
        # (KLINA_RUNTIME_DIR) working for both sides.
        "KLINA_DISPLAY_ROOT": display_root(),
        # Artifact manifests record which visual prompt produced them. The
        # hash is over the prompt text, never the prompt itself.
        "KLINA_VISUAL_PROMPT_VERSION": VISUAL_PROMPT_VERSION,
        "KLINA_VISUAL_PROMPT_HASH": VISUAL_PROMPT_SHA256,
        "KLINA_SOURCE_EXECUTOR": "claude-code",
        # Empty means the model is not known here; the manifest says
        # "unknown" rather than inventing a name.
        "KLINA_SOURCE_MODEL": MODEL,
    }
    # A scene handle is only resolvable inside the request that created it.
    # Both processes read the same private directory and compare the scope.
    if scene_scope:
        mcp_env["KLINA_SCENE_SCOPE"] = scene_scope
    if scene_dir:
        mcp_env["KLINA_SCENE_HANDLE_DIR"] = scene_dir
    # display_stage_import reads only inside this directory. The CLI runs with
    # cwd == workspace, so the agent's relative paths and the server's path
    # containment check refer to the same tree.
    if workspace:
        mcp_env["KLINA_TURN_WORKSPACE"] = workspace
        mcp_env["KLINA_TURN_INPUT"] = os.path.join(workspace, "input")
        mcp_env["KLINA_TURN_WORK"] = os.path.join(workspace, "work")
        mcp_env["KLINA_TURN_OUTPUT"] = os.path.join(workspace, "output")
    # The committed manifest carries the turn it belongs to. Publishing and
    # display both check it, so a late artifact cannot cross turns.
    if turn_id:
        mcp_env["KLINA_TURN_ID"] = str(turn_id)
    if session_id:
        mcp_env["KLINA_SESSION_ID"] = str(session_id)
    config = {
        "mcpServers": {
            "klina": {
                "type": "stdio",
                "command": sys.executable,
                "args": [MCP_SERVER],
                "env": mcp_env,
                # A lost MCP reply must become a tool error, not an
                # unbounded wait. The CLI enforces this per call.
                "timeout": MCP_TOOL_TIMEOUT_MS,
            }
        }
    }
    descriptor = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o600)
    with os.fdopen(descriptor, "w", encoding="utf-8") as handle:
        json.dump(config, handle, ensure_ascii=False)
    return directory, path, audit_path


def read_tool_audit(path):
    """Read the private MCP tool-audit JSONL. Never fails a turn."""
    records = []
    try:
        with open(path, "r", encoding="utf-8") as handle:
            # A display manifest is appended last and may be tens of KB; the
            # old 64 KB window would cut it off and silently drop a real
            # artifact. The file is private and bounded by the MCP tool.
            for line in handle.read(512 * 1024).splitlines():
                if not line.strip():
                    continue
                try:
                    record = json.loads(line)
                except ValueError:
                    continue
                if isinstance(record, dict) and record.get("event") == "device":
                    records.append(record)
    except OSError as error:
        sys.stderr.write("[bridge] audit read failed: {}\n".format(error))
    return records[-32:]


def read_display_publications(path):
    """The display manifests the MCP tools published or reactivated this turn.

    This is the trust boundary for agent-authored web content: the bridge
    forwards only manifests that appear in this private per-turn file, and
    only after the envelope names their artifact_id. A model cannot invent a
    display by echoing a manifest it never published. ``display_show`` records
    a stored artifact under the same channel; its manifest was read from the
    artifact root by the tool, not supplied by the model.
    """
    publications = []
    try:
        size = os.path.getsize(path)
        with open(path, "r", encoding="utf-8") as handle:
            for line in handle.read(512 * 1024).splitlines():
                if not line.strip():
                    continue
                try:
                    record = json.loads(line)
                except ValueError:
                    continue
                if not isinstance(record, dict):
                    continue
                if record.get("event") not in ("display", "display_show"):
                    continue
                manifest = record.get("manifest")
                if isinstance(manifest, dict):
                    publications.append(manifest)
    except OSError as error:
        sys.stderr.write("[bridge] display audit read failed: {}\n".format(error))
        return []
    sys.stderr.write(
        "[bridge] display audit: {} bytes, {} publication(s)\n".format(
            size, len(publications)))
    return publications[-2:]


def run_full_agent(prompt, brain, timeout=None, scene_scope="",
                   scene_dir="", workspace_scope="", workspace_session="",
                   workspace_turn="", stream_sink=None):
    started = time.monotonic()
    document = None
    workspace = None
    config_dir = None
    status = "failed"
    error_type = ""
    # Snapshot before the executor starts: a later resize must not rewrite
    # what viewport this turn's prompt actually carried.
    runtime_context = read_runtime_context()
    try:
        if brain["permission"] == "ask":
            # Plan mode: no MCP server and no host tools. The reply may carry
            # calls; Klina submits them through its audited path after policy
            # checks. A workspace would add no value here.
            arguments = [
                CLAUDE_BIN,
                "-p",
                "--output-format", "json",
                "--tools", "",
                "--restricted",
                "--strict-mcp-config",
                "--no-session-persistence",
                # --bare skips plugin sync, hooks, LSP, memory and keychain
                # reads: every second here is dead time before a voice reply.
                "--bare",
                "--json-schema", json.dumps(SCHEMA, ensure_ascii=False),
            ]
            if brain["model"]:
                arguments.extend(["--model", brain["model"]])
            arguments.append(prompt)
            document = _run_cli(
                arguments, _claude_env(brain),
                _resolve_timeout(timeout, FULL_TIMEOUT),
                turn_id=workspace_turn, session_id=workspace_session,
                lifecycle=stream_sink)
            status = "completed"
            return document

        if not os.path.exists(MCP_SERVER):
            raise RuntimeError("设备 MCP 服务器 klina_mcp.py 不存在")
        try:
            workspace = turn_workspace.create(
                workspace_root(),
                scope=workspace_scope or workspace_turn or scene_scope,
                session_id=workspace_session,
                turn_id=workspace_turn,
            )
        except turn_workspace.WorkspaceError as error:
            # Keep the voice turn alive if the runtime directory is read-only;
            # path import then fails closed in the MCP server. Never pretend
            # an unmanaged directory is a turn workspace.
            sys.stderr.write(
                "[bridge] turn workspace unavailable: {}\n".format(error))
            workspace = None
        config_dir, config_path, audit_path = write_mcp_config(
            brain["socket_path"], brain["daemon_token"], scene_scope,
            scene_dir, workspace.path if workspace else "",
            turn_id=workspace_turn, session_id=workspace_session
        )
        if stream_sink is not None:
            stream_sink.audit_path = audit_path
        arguments = [
            CLAUDE_BIN,
            "-p",
            "--output-format", "json",
            "--no-session-persistence",
            "--strict-mcp-config",
            "--mcp-config", config_path,
            "--append-system-prompt", FULL_INSTRUCTIONS,
            "--bare",
            # No --json-schema here: the agent already answers in plain text,
            # and the structured-output pass costs an extra model round trip
            # before the voice can start. normalize_agent_result accepts either
            # the JSON the prompt asks for or plain text.
        ]
        arguments.extend(permission_arguments(brain["permission"]))
        if brain["permission"] in ("edits", "auto"):
            arguments.extend(["--allowedTools", ",".join(DEVICE_TOOLS)])
        if brain["model"]:
            arguments.extend(["--model", brain["model"]])
        arguments.append(prompt)
        document = _run_cli(
            arguments, _claude_env(brain),
            _resolve_timeout(timeout, FULL_TIMEOUT),
            stream=True, workdir=workspace.path if workspace else None,
            on_event=(stream_sink.observe if stream_sink is not None
                      else None),
            turn_id=workspace_turn, session_id=workspace_session,
            lifecycle=stream_sink)
        # The device tool audit is a private per-turn side channel: the MCP
        # server writes one JSONL record per control call, and the desktop's
        # fixed scenes read only that evidence. Without this merge a device
        # turn reaches the desktop as prose alone and the scene has no facts.
        audit = read_tool_audit(audit_path)
        if audit and isinstance(document, dict):
            document["_klina_audit"] = audit
        # Same side channel, different event: display_publish appends the
        # manifest it wrote. Only these can reach the desktop as a display.
        publications = read_display_publications(audit_path)
        if isinstance(document, dict):
            # The envelope builder checks a manifest's turn identity against
            # this value; an older-turn publication never reaches the reply.
            if workspace_turn:
                document["_klina_turn_id"] = workspace_turn
            if publications:
                document["_klina_display_publications"] = publications
            # Durable lifecycle evidence (tool calls, agent process). The
            # daemon persists these through AgentRuntime::AppendEvent; the
            # NDJSON stream above remains display-only.
            events = (stream_sink.durable_events()
                      if stream_sink is not None
                      and hasattr(stream_sink, "durable_events") else [])
            if events:
                document["_klina_events"] = events
        status = "completed"
        return document
    except BaseException as error:
        error_type = type(error).__name__
        raise
    finally:
        elapsed = round((time.monotonic() - started) * 1000.0, 1)
        trace = (document.get("_klina_trace")
                 if isinstance(document, dict) else None)
        turn_metrics.record(turn_metrics.build(
            document=document, trace=trace, workspace=workspace,
            duration_ms=elapsed, status=status, error_type=error_type,
            turn_id=workspace_turn or workspace_scope,
            session_id=workspace_session,
            visual_prompt_version=VISUAL_PROMPT_VERSION,
            visual_prompt_hash=VISUAL_PROMPT_SHA256,
            runtime_context=runtime_context))
        if workspace is not None:
            workspace.finish(status, error_type or None)
        if config_dir:
            shutil.rmtree(config_dir, ignore_errors=True)


def normalize_proposal(document):
    reply = document.get("reply")
    rationale = document.get("rationale", "")
    calls = document.get("calls", [])
    if not isinstance(reply, str):
        raise BadRequest("reply 必须是字符串")
    if not isinstance(rationale, str):
        rationale = ""
    if not isinstance(calls, list):
        raise BadRequest("calls 必须是数组")
    if len(calls) > MAX_CALLS:
        raise BadRequest("calls 超过 {} 个".format(MAX_CALLS))

    seen = set()
    normalized = []
    for item in calls:
        if not isinstance(item, dict):
            raise BadRequest("calls 的每一项必须是对象")
        tool_id = item.get("tool_id")
        if not isinstance(tool_id, str) or not tool_id:
            raise BadRequest("tool_id 必须是非空字符串")
        if tool_id in seen:
            raise BadRequest("同一个 tool_id 不能出现两次：" + tool_id)
        seen.add(tool_id)
        arguments = item.get("arguments", {})
        if arguments is None:
            arguments = {}
        if not isinstance(arguments, dict):
            raise BadRequest("arguments 必须是对象")
        values = {}
        for name, value in arguments.items():
            if not isinstance(name, str) or not name:
                raise BadRequest("参数名必须是非空字符串")
            if isinstance(value, bool):
                raise BadRequest("参数值必须是字符串或整数")
            if isinstance(value, str):
                values[name] = value
            elif isinstance(value, int):
                values[name] = str(value)
            else:
                raise BadRequest("参数值必须是字符串或整数")
        normalized.append({"tool_id": tool_id, "arguments": values})

    if not reply and not normalized:
        raise BadRequest("reply 和 calls 不能同时为空")
    return {
        "reply": reply[:MAX_REPLY],
        "rationale": rationale[:MAX_RATIONALE],
        "calls": normalized,
    }


def bounded_presentation(value):
    """Keep only a KHSE document within the 64 KB transport budget.

    Schema validity is not decided here: the desktop runs khse::Validate and
    drops a rejected scene without substituting a template. The bridge only
    refuses non-documents and obvious oversize, because the daemon silently
    drops a presentation above the transport cap and an oversized one would
    therefore never reach the stage.

    The size is measured on compact JSON: that is the smallest form the model
    can send, and the number validate_scene reports, so the tool and the
    gate agree about the same document.
    """
    if not isinstance(value, dict):
        return None
    if value.get("schema") != "khse.scene":
        sys.stderr.write(
            "[bridge] presentation dropped: schema is not khse.scene\n")
        return None
    try:
        serialized = json.dumps(
            value, ensure_ascii=False, separators=(",", ":"))
    except (TypeError, ValueError):
        return None
    size = len(serialized.encode("utf-8"))
    if size > MAX_PRESENTATION_BYTES:
        sys.stderr.write(
            "[bridge] presentation dropped: {} bytes over {} byte transport "
            "budget\n".format(size, MAX_PRESENTATION_BYTES))
        return None
    return value


AUDIT_DEVICE_FIELDS = (
    "name", "kind", "area", "status", "state", "value", "unit", "tool",
)


def contract_audit_devices(records):
    """Keep only the closed audit.device fields; the desktop rejects extras."""
    devices = []
    for record in records:
        device = {
            key: record[key]
            for key in AUDIT_DEVICE_FIELDS
            if key in record
        }
        if isinstance(device.get("name"), str) and device["name"]:
            devices.append(device)
    return devices


def merge_tool_audit_devices(records):
    """One merged record per device: later actions override scalar fields,
    while a confirmed value/unit survives a later power-on and is cleared
    only by an actual switch-off."""
    if not records:
        return []
    merged_devices = {}
    order = []
    for record in records:
        key = record.get("device_id") or record.get("name") or "?"
        if key not in merged_devices:
            merged_devices[key] = {}
            order.append(key)
        merged = merged_devices[key]
        for field in AUDIT_DEVICE_FIELDS:
            if field in record:
                merged[field] = record[field]
        if record.get("tool") == "set_power" and record.get("state") is False:
            merged.pop("value", None)
            merged.pop("unit", None)
    return contract_audit_devices([merged_devices[key] for key in order])


AUDIT_LIVE_FIELDS = (
    "kind", "source", "retrieved_at", "condition", "temperature_c",
)


def contract_audit_live(value):
    """Keep only the closed live-data fields and require provenance.

    A reading without a source and a retrieval time is not evidence; it is
    dropped so the scene shows NO DATA instead of an unbacked number.
    """
    if isinstance(value, dict):
        value = [value]
    if not isinstance(value, list):
        return []
    entries = []
    for entry in value[-8:]:
        if not isinstance(entry, dict):
            continue
        clean = {key: entry[key] for key in AUDIT_LIVE_FIELDS if key in entry}
        if not isinstance(clean.get("kind"), str) or not clean["kind"]:
            continue
        if not isinstance(clean.get("source"), str) or not clean["source"]:
            continue
        if (not isinstance(clean.get("retrieved_at"), str)
                or not clean["retrieved_at"]):
            continue
        number = clean.get("temperature_c")
        if number is not None and (
                not isinstance(number, (int, float)) or isinstance(number, bool)):
            clean.pop("temperature_c", None)
        if "condition" in clean and not isinstance(clean["condition"], str):
            clean.pop("condition", None)
        entries.append(clean)
    return entries


def build_turn_audit(envelope_audit, records):
    """The turn's evidence block: model-fetched live readings plus the
    bridge's own device records. Returns None when there is no evidence.

    Devices are the bridge's: the model never supplies them. Live data is the
    model's: the bridge only contracts the closed field set.
    """
    audit = {}
    if isinstance(envelope_audit, dict):
        live = contract_audit_live(envelope_audit.get("live_data"))
        if live:
            audit["live_data"] = live
    devices = merge_tool_audit_devices(records or [])
    if devices:
        audit["devices"] = devices
    return audit or None


def build_turn_display(envelope_display, publications, turn_id=""):
    """Resolve the envelope's display reference against this turn's publishes.

    The envelope may carry the full manifest or just an artifact id; either
    way only a manifest recorded by display_publish in this turn is accepted,
    and the recorded copy (not the envelope's) is forwarded. Anything else is
    dropped with a field-free log line.

    A manifest that names a different turn is dropped even when it appears in
    this audit: the publish side and the display side both enforce the current
    turn.
    """
    # The side-channel key is only attached when display_publish wrote
    # something this turn, so absence is the normal case, not an error.
    publications = publications or []
    if turn_id:
        publications = [manifest for manifest in publications
                        if not manifest.get("turn_id")
                        or manifest.get("turn_id") == turn_id]
    sys.stderr.write(
        "[bridge] display: {} publication(s) in audit, envelope field={}\n"
        .format(len(publications), type(envelope_display).__name__))
    if not publications:
        return None
    requested = None
    if isinstance(envelope_display, dict):
        requested = envelope_display.get("artifact_id")
    elif isinstance(envelope_display, str):
        requested = envelope_display.strip()
    chosen = None
    if isinstance(requested, str) and requested:
        for manifest in publications:
            if manifest.get("artifact_id") == requested:
                chosen = manifest
    if chosen is None:
        # The publish receipt, not the model's echo, is authoritative. A
        # missing or stale artifact_id in the final JSON must never hide work
        # that did reach display_publish this turn; forward the newest one.
        chosen = publications[-1]
        sys.stderr.write(
            "[bridge] display: envelope reference {}; forwarding latest "
            "published artifact\n".format(
                "stale" if isinstance(requested, str) and requested
                else "absent"))
    encoded = json.dumps(chosen, ensure_ascii=False)
    if len(encoded.encode("utf-8")) > MAX_DISPLAY_BYTES:
        sys.stderr.write("[bridge] display dropped: manifest over budget\n")
        return None
    return chosen


def strip_envelope_prose(presentation):
    """Drop envelope-only prose the model duplicated into the document.

    reply and rationale belong to the outer answer envelope. KHSE rejects any
    unknown top-level field, so duplicating them here would invalidate a scene
    that is otherwise fine. Removing them is a deterministic normalization,
    not an edit of the document's scene data.
    """
    if not isinstance(presentation, dict):
        return presentation
    if "reply" not in presentation and "rationale" not in presentation:
        return presentation
    return {
        key: value for key, value in presentation.items()
        if key not in ("reply", "rationale")
    }


def resolve_scene_reference(presentation, scope="", handle_directory=""):
    """Resolve a presentation that names a scene_ref into the full document.

    The brain may deliver the scene it built this turn by reference:
    ``{"scene": {"scene_ref": "sc-..."}}`` (optionally with ``ops``) or the ref
    as a bare string. Same-turn handles live in the request's private scene
    directory, so the scope check in ``load_handle_record`` still applies.
    A ref that cannot be resolved returns None instead of a guess.
    """
    reference = None
    if isinstance(presentation, str):
        reference = presentation.strip()
    elif isinstance(presentation, dict):
        scene_field = presentation.get("scene")
        if isinstance(scene_field, dict):
            reference = scene_field.get("scene_ref")
        if not isinstance(reference, str):
            reference = presentation.get("scene_ref")
    if (not isinstance(reference, str)
            or not reference.startswith(scene_plan.HANDLE_PREFIX)
            or len(reference) > 64):
        return presentation
    try:
        record = scene_plan.load_handle_record(
            reference, scope=scope or None, directory=handle_directory or None)
    except scene_plan.ScenePlanError as error:
        sys.stderr.write("[bridge] scene_ref unresolved: {}\n".format(error))
        return None
    document = record.get("document")
    if not isinstance(document, dict):
        return None
    ops = presentation.get("ops") if isinstance(presentation, dict) else None
    if ops is not None:
        try:
            document = scene_plan.apply_ops(document, ops)
        except scene_plan.ScenePlanError as error:
            sys.stderr.write("[bridge] scene_ref ops failed: {}\n".format(error))
            return None
    return document


def normalize_agent_result(document, scope="", handle_directory=""):
    """The full agent acted through MCP; never replay calls on top of that.

    The executor may emit the scene document and the reply envelope as two
    separate JSON objects separated by prose (or inside a fenced block). The
    envelope supplies the spoken reply; the khse.scene object supplies the
    presentation. Neither is allowed to leak into the other.
    """
    structured = document.get("structured_output")
    text = str(document.get("result") or "")
    objects = list(iter_json_objects(text))
    if not objects and text.lstrip().startswith("{"):
        # An unclosed array defeats the strict scan. Repair and retry so the
        # envelope's reply and presentation survive instead of being read
        # aloud as JSON.
        try:
            repaired = json.loads(repair_json_text(text).strip())
        except ValueError:
            repaired = None
        if isinstance(repaired, dict):
            objects = [(0, len(text), repaired)]
    # The CLI sometimes fills structured_output with an empty or unrelated
    # object while the actual reply envelope sits in the text. Treating that
    # object as authoritative leaked the whole JSON envelope to the user as
    # speech (turn 21 of the phase-14 extended run); only a structured object
    # that carries a reply may win.
    if (isinstance(structured, dict)
            and isinstance(structured.get("reply"), str)
            and structured["reply"].strip()):
        envelope = structured
    else:
        envelopes = [
            value for _, _, value in objects
            if isinstance(value.get("reply"), str) and value["reply"].strip()
        ]
        envelope = envelopes[-1] if envelopes else None
    # A scene document is recognized by its schema field, wherever the model
    # put it: inside the envelope, or as its own top-level object after the
    # reply.
    documents = [
        value for _, _, value in objects
        if isinstance(value, dict) and value.get("schema") == "khse.scene"
    ]
    candidate = envelope
    if candidate is None:
        candidate = documents[-1] if documents else {}
    reply = candidate.get("reply")
    if not isinstance(reply, str) or not reply.strip():
        if envelope is None and objects:
            # No reply envelope: speak the prose around the JSON blocks.
            reply = strip_json_spans(
                text, [(start, end) for start, end, _ in objects])
            if not reply.strip():
                reply = salvage_reply(text)
        else:
            reply = salvage_reply(text) or text
        if text.lstrip().startswith("{"):
            # A JSON blob is an envelope, never speech. If neither repair nor
            # salvage found a reply, say so instead of reading braces aloud.
            reply = salvage_reply(text)
    rationale = candidate.get("rationale")
    if not isinstance(rationale, str):
        rationale = ""
    reply = reply.strip()
    if not reply:
        raise BadRequest("Claude 没有给出回答")
    result = {
        "reply": reply[:MAX_REPLY],
        "rationale": rationale[:MAX_RATIONALE],
        "calls": [],
    }
    # Relay the scene document. A complete authored document is the only
    # delivery path; there is no template plan to fall back to. A malformed
    # document is dropped, so a failed scene never silently becomes some other
    # scene.
    presentation = candidate.get("presentation")
    if not isinstance(presentation, dict) and documents:
        presentation = documents[-1]
    presentation = strip_envelope_prose(presentation)
    presentation = resolve_scene_reference(presentation, scope=scope,
                                           handle_directory=handle_directory)
    if (isinstance(presentation, dict)
            and presentation.get("schema") != scene_plan.SCHEMA_NAME):
        presentation = None
    full_diagnostics = []
    if isinstance(presentation, dict):
        full_diagnostics = scene_plan.validate_document(presentation)
        if full_diagnostics:
            # Report the field path, never the document: the bridge log may
            # be shared and the document can contain user text.
            for item in full_diagnostics[:4]:
                sys.stderr.write("[bridge] presentation check: {} {}\n"
                                 .format(item.get("path"),
                                         item.get("message")))
            sys.stderr.write(
                "[bridge] presentation dropped: {} diagnostics\n"
                .format(len(full_diagnostics)))
            presentation = None
        else:
            sys.stderr.write(
                "[bridge] presentation: full document bytes={}\n"
                .format(scene_plan.document_bytes(presentation)))
    presentation = bounded_presentation(presentation)
    if presentation is not None:
        result["presentation"] = presentation
    # Turn evidence travels beside the scene document, never inside it: a
    # khse.scene document rejects unknown members, so adding audit to it would
    # invalidate the very scene it is meant to ground. The fixed scenes read
    # this block only.
    audit = build_turn_audit(candidate.get("audit"),
                            document.get("_klina_audit"))
    if audit is not None:
        result["audit"] = audit
    # Agent-authored web display: the manifest is resolved against the
    # per-turn publish audit, never trusted from the envelope's own bytes.
    display = build_turn_display(
        candidate.get("display"),
        document.get("_klina_display_publications"),
        document.get("_klina_turn_id", ""))
    if display is not None:
        sys.stderr.write(
            "[bridge] display forwarded: artifact_id={} bytes={}\n".format(
                display.get("artifact_id", ""),
                len(json.dumps(display, ensure_ascii=False).encode("utf-8"))))
        result["display"] = display
    # Optional durable evidence. Unknown kinds are the daemon's decision to
    # make; this layer only bounds the array and drops malformed entries so
    # one bad entry can never poison the whole turn.
    raw_events = document.get("_klina_events")
    if isinstance(raw_events, list):
        events = []
        for item in raw_events[:256]:
            if not isinstance(item, dict):
                continue
            kind = item.get("kind")
            payload = item.get("payload")
            if not isinstance(kind, str) or not kind or len(kind) > 64:
                continue
            if not isinstance(payload, dict):
                continue
            try:
                encoded = json.dumps(payload, ensure_ascii=False,
                                     separators=(",", ":"))
            except (TypeError, ValueError):
                continue
            if len(encoded.encode("utf-8")) > 8192:
                continue
            events.append({"kind": kind, "payload": payload})
        if events:
            result["events"] = events
    # Diagnostics: the console drops the presentation from its public turn
    # record, so keep the exact envelope the app receives. The file is small
    # (bounded above) and overwritten each turn.
    try:
        dump = os.path.join(os.environ.get("KLINA_RUNTIME_DIR", "/tmp"),
                            "klina-last-presentation.json")
        with open(dump, "w", encoding="utf-8") as handle:
            json.dump({"reply": result["reply"],
                       "presentation": presentation}, handle,
                      ensure_ascii=False, indent=1)
    except OSError:
        pass
    return result


# ---- Runtime health snapshot -----------------------------------------------
# A local file channel, not a monitoring service: every 5 s this process
# writes $KLINA_RUNTIME_DIR/health/bridge.json atomically. The console only
# reads it and never treats a stale or missing file as healthy.
_HEALTH_LOCK = threading.Lock()
_HEALTH_STARTED_MS = int(time.time() * 1000)
_HEALTH_LAST_AGENT_OK = None
_HEALTH_LAST_AGENT_AT_MS = 0
_HEALTH_LAST_AGENT_ERROR = ""
_HEALTH_LAST_AGENT_CODE = ""
_HEALTH_LAST_CANCEL_RESULT = None
_HEALTH_LAST_CANCEL_AT_MS = 0

_HEALTH_SEVERITY = {
    "healthy": 0,
    "not_applicable": 0,
    "not_configured": 1,
    "degraded": 2,
    "unknown": 3,
    "unavailable": 4,
}


def _record_agent_result(ok, code="", summary=""):
    global _HEALTH_LAST_AGENT_OK, _HEALTH_LAST_AGENT_AT_MS
    global _HEALTH_LAST_AGENT_ERROR, _HEALTH_LAST_AGENT_CODE
    with _HEALTH_LOCK:
        _HEALTH_LAST_AGENT_OK = ok
        _HEALTH_LAST_AGENT_AT_MS = int(time.time() * 1000)
        _HEALTH_LAST_AGENT_CODE = code if not ok else ""
        _HEALTH_LAST_AGENT_ERROR = summary[:300] if not ok else ""


def _record_cancel_result(result):
    global _HEALTH_LAST_CANCEL_RESULT, _HEALTH_LAST_CANCEL_AT_MS
    state = str(result.get("state") or "")
    with _HEALTH_LOCK:
        _HEALTH_LAST_CANCEL_RESULT = state
        _HEALTH_LAST_CANCEL_AT_MS = int(time.time() * 1000)


def _health_component(name, status, checked_ms, impact="",
                      error_code="", error_summary="",
                      last_success_ms=0, last_error_ms=0):
    return {
        "name": name,
        "status": status,
        "checked_at": checked_ms,
        "last_success_at": last_success_ms if status == "healthy" else 0,
        "last_error_at": last_error_ms,
        "error_code": error_code,
        "error_summary": error_summary,
        "impact": impact,
    }


def _health_snapshot():
    now_ms = int(time.time() * 1000)
    components = []

    components.append(_health_component(
        "bridge", "healthy", now_ms,
        impact="Klina cannot start Claude Code turns",
        last_success_ms=now_ms,
        error_summary="http://{}:{}".format(HOST, PORT)))

    claude_found = (CLAUDE_BIN if os.path.sep in CLAUDE_BIN
                    else shutil.which(CLAUDE_BIN))
    if claude_found and os.access(claude_found, os.X_OK):
        components.append(_health_component(
            "claude", "healthy", now_ms,
            impact="Claude Code turns fail",
            error_summary=CLAUDE_BIN))
    else:
        components.append(_health_component(
            "claude", "unavailable", now_ms,
            impact="Claude Code turns fail",
            error_code="claude_not_found",
            error_summary="claude CLI is not executable: " + CLAUDE_BIN,
            last_error_ms=now_ms))

    with _HEALTH_LOCK:
        agent_ok = _HEALTH_LAST_AGENT_OK
        agent_at = _HEALTH_LAST_AGENT_AT_MS
        agent_error = _HEALTH_LAST_AGENT_ERROR
        agent_code = _HEALTH_LAST_AGENT_CODE
        cancel_state = _HEALTH_LAST_CANCEL_RESULT
        cancel_at = _HEALTH_LAST_CANCEL_AT_MS
    if agent_ok is None:
        components.append(_health_component(
            "agent", "unknown", now_ms,
            impact="No evidence that a Claude Code turn can succeed",
            error_summary="no /v1/agent turn has completed yet"))
    elif agent_ok:
        components.append(_health_component(
            "agent", "healthy", now_ms,
            impact="Claude Code turns fail",
            last_success_ms=agent_at,
            error_summary="last /v1/agent turn succeeded"))
    else:
        components.append(_health_component(
            "agent", "degraded", now_ms,
            impact="Claude Code turns fail",
            error_code=agent_code or "agent_failed",
            error_summary=agent_error or "last /v1/agent turn failed",
            last_error_ms=agent_at))

    if agent_ok is None:
        components.append(_health_component(
            "mcp", "unknown", now_ms,
            impact="Klina device tools may not work during a turn",
            error_summary="no turn has exercised the MCP tools yet"))
    elif agent_ok:
        components.append(_health_component(
            "mcp", "healthy", now_ms,
            impact="Klina device tools may not work during a turn",
            last_success_ms=agent_at,
            error_summary="last turn finished with its MCP tools available"))
    else:
        components.append(_health_component(
            "mcp", "degraded", now_ms,
            impact="Klina device tools may not work during a turn",
            error_code="last_turn_failed",
            error_summary="the last turn failed; MCP call state is unknown",
            last_error_ms=agent_at))

    socket_path, daemon_token = _daemon_settings()
    if socket_path and daemon_token:
        components.append(_health_component(
            "device_bridge", "healthy", now_ms,
            impact="Klina MCP tools cannot reach the daemon",
            last_success_ms=now_ms,
            error_summary=socket_path))
    else:
        components.append(_health_component(
            "device_bridge", "degraded", now_ms,
            impact="Klina MCP tools cannot reach the daemon",
            error_code="device_bridge_unconfigured",
            error_summary="no daemon socket or token in KLINA_RUNTIME_DIR",
            last_error_ms=now_ms))

    if cancel_state is None:
        components.append(_health_component(
            "cancel_channel", "not_applicable", now_ms,
            impact="A running turn cannot be stopped",
            error_summary="no cancel has been requested yet"))
    elif cancel_state == "kill_timeout":
        components.append(_health_component(
            "cancel_channel", "degraded", now_ms,
            impact="A running turn cannot be stopped",
            error_code="cancel_kill_timeout",
            error_summary="the last cancel could not confirm the process exit",
            last_error_ms=cancel_at))
    else:
        components.append(_health_component(
            "cancel_channel", "healthy", now_ms,
            impact="A running turn cannot be stopped",
            last_success_ms=cancel_at,
            error_summary="last cancel state: " + cancel_state))

    overall = "healthy"
    for component in components:
        if (_HEALTH_SEVERITY.get(component["status"], 3)
                >= _HEALTH_SEVERITY["degraded"]):
            if (_HEALTH_SEVERITY.get(component["status"], 3)
                    > _HEALTH_SEVERITY.get(overall, 0)):
                overall = component["status"]

    return {
        "schema_version": 1,
        "process": "bridge",
        "pid": os.getpid(),
        "started_at": _HEALTH_STARTED_MS,
        "checked_at": now_ms,
        "last_success_at": max(agent_at, cancel_at, _HEALTH_STARTED_MS),
        "status": overall,
        "components": components,
        "source": "claude agent bridge",
        "ttl_seconds": 15,
    }


def _write_health_once():
    runtime = os.environ.get("KLINA_RUNTIME_DIR", "").strip()
    if not runtime:
        return
    directory = os.path.join(runtime, "health")
    os.makedirs(directory, exist_ok=True)
    os.chmod(directory, 0o700)
    target = os.path.join(directory, "bridge.json")
    temporary = target + ".tmp.{}".format(os.getpid())
    with open(temporary, "w", encoding="utf-8") as handle:
        json.dump(_health_snapshot(), handle, ensure_ascii=False)
    os.chmod(temporary, 0o600)
    os.replace(temporary, target)
    os.chmod(target, 0o600)


def _health_loop():
    while True:
        try:
            _write_health_once()
        except OSError as error:
            sys.stderr.write(
                "[bridge] health write failed: {}\n".format(error))
        time.sleep(5)


class Handler(BaseHTTPRequestHandler):
    server_version = "klina-claude-bridge/2.0"
    protocol_version = "HTTP/1.1"

    def log_message(self, fmt, *args):
        sys.stderr.write(
            "[bridge] {} {}\n".format(self.address_string(), fmt % args)
        )

    def _json(self, status, payload):
        if (self.path in ("/v1/agent", "/agent")
                and not getattr(self, "_health_suppress", False)):
            if status < 400:
                _record_agent_result(True)
            else:
                message = ""
                if isinstance(payload, dict):
                    error = payload.get("error")
                    if isinstance(error, dict):
                        message = str(error.get("message") or "")
                _record_agent_result(False,
                                     "http_{}".format(status), message)
        body = json.dumps(payload, ensure_ascii=False).encode("utf-8")
        self.send_response(status)
        self.send_header("content-type", "application/json; charset=utf-8")
        self.send_header("content-length", str(len(body)))
        self.send_header("cache-control", "no-store")
        self.send_header("connection", "close")
        self.end_headers()
        self.close_connection = True
        self.wfile.write(body)

    def _error(self, status, message):
        self._json(status, {"error": {"message": message}})

    def _stream_start(self):
        self.send_response(200)
        self.send_header("content-type",
                         "application/x-ndjson; charset=utf-8")
        self.send_header("transfer-encoding", "chunked")
        self.send_header("cache-control", "no-store")
        self.send_header("connection", "close")
        self.end_headers()
        self.close_connection = True

    def _stream_write(self, payload):
        self.wfile.write(encode_stream_chunk(payload))
        self.wfile.flush()

    def _stream_close(self):
        try:
            self.wfile.write(b"0\r\n\r\n")
            self.wfile.flush()
        except OSError:
            pass

    def _failure(self, sink, status, code, message):
        if code != "cancelled":
            _record_agent_result(False, code, message)
        elif sink is None:
            # A user-initiated cancel is not an agent-health failure.
            self._health_suppress = True
        if sink is not None:
            sink.fail(code, message)
            self._stream_close()
        else:
            self._error(status, message)

    def _authorized(self):
        if not TOKEN:
            return True
        header = self.headers.get("authorization", "")
        return hmac.compare_digest(header, "Bearer " + TOKEN)

    def _handle_cancel(self):
        if not self._authorized():
            self._error(401, "未授权：请检查外部 Agent 的 API Key")
            return
        try:
            length = int(self.headers.get("content-length", "0"))
        except ValueError:
            self._error(400, "content-length 无效")
            return
        if length <= 0:
            self._error(400, "请求体为空")
            return
        if length > MAX_BODY:
            self._error(413, "请求体过大")
            return
        try:
            body = json.loads(self.rfile.read(length).decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            self._error(400, "请求体不是 JSON")
            return
        if not isinstance(body, dict):
            self._error(400, "请求体必须是 JSON 对象")
            return
        turn_id = str(body.get("turn_id") or "").strip()
        if not turn_id or not _SESSION_RE.match(turn_id):
            self._error(400, "turn_id 无效")
            return
        task_id = str(body.get("task_id") or "").strip()[:64]
        reason = str(body.get("reason") or "").strip()[:200]
        result = request_turn_cancel(turn_id, task_id, reason)
        _record_cancel_result(result)
        sys.stderr.write(
            "[bridge] cancel turn={} task={} state={} reason={!r}\n".format(
                turn_id, task_id or "-", result.get("state"), reason[:60]))
        self._json(200 if result.get("cancelled") else 404, result)

    def _handle_visual_reindex(self):
        """One fixed, authenticated operation: rebuild the derived index.

        The Console never writes the index and never runs Python itself; the
        daemon forwards this request here, and visual_library.py (the only
        writer) performs a locked single-transaction rebuild.
        """
        started = time.time()
        if not self._authorized():
            self._error(401, "未授权：请检查外部 Agent 的 API Key")
            return
        try:
            length = int(self.headers.get("content-length", "0"))
        except ValueError:
            self._error(400, "content-length 无效")
            return
        if length < 0 or length > MAX_BODY:
            self._error(413, "请求体过大")
            return
        if length:
            try:
                self.rfile.read(length)
            except OSError:
                self._error(400, "请求体读取失败")
                return
        try:
            import visual_library
            result = visual_library.handle_request({"op": "reindex"})
        except Exception as error:  # noqa: BLE001 - report, never crash
            sys.stderr.write(
                "[bridge] reindex failed: {}: {}\n".format(
                    type(error).__name__, str(error)[:200]))
            self._json(500, {
                "ok": False,
                "error_code": "reindex_failed",
                "error": "index rebuild failed: "
                         + type(error).__name__,
            })
            return
        ok = bool(result.get("ok"))
        sys.stderr.write(
            "[bridge] visual reindex ok={} indexed={} elapsed={:.2f}s\n"
            .format(ok, result.get("indexed"), time.time() - started))
        self._json(200 if ok else 500, result)

    def _handle_visual_lifecycle(self):
        """Metadata-only archive/restore/trash/restore_from_trash.

        The daemon forwards the Console request here after checking origin
        and JSON shape; visual_library.py remains the only writer and owns
        the durable lifecycle table plus the idempotency/audit record.
        """
        started = time.time()
        if not self._authorized():
            self._error(401, "未授权：请检查外部 Agent 的 API Key")
            return
        try:
            length = int(self.headers.get("content-length", "0"))
        except ValueError:
            self._error(400, "content-length 无效")
            return
        if length <= 0 or length > MAX_BODY:
            self._error(400 if length <= 0 else 413,
                        "请求体为空" if length <= 0 else "请求体过大")
            return
        try:
            request = json.loads(self.rfile.read(length).decode("utf-8"))
        except (OSError, UnicodeDecodeError, json.JSONDecodeError):
            self._error(400, "请求体不是 JSON")
            return
        if not isinstance(request, dict):
            self._error(400, "请求体必须是 JSON 对象")
            return
        try:
            import visual_library
            result = visual_library.handle_request({
                "op": "lifecycle",
                "action": request.get("action"),
                "artifact_id": request.get("artifact_id"),
                "idempotency_key": request.get("idempotency_key"),
                "operation_id": request.get("operation_id"),
                "expected_state": request.get("expected_state", ""),
                "actor": "local_console",
            })
        except Exception as error:  # noqa: BLE001 - report, never crash
            sys.stderr.write(
                "[bridge] lifecycle failed: {}: {}\n".format(
                    type(error).__name__, str(error)[:200]))
            self._json(500, {
                "ok": False,
                "error_code": "lifecycle_failed",
                "error": "lifecycle update failed: "
                         + type(error).__name__,
            })
            return
        ok = bool(result.get("ok"))
        code = result.get("error_code", "")
        if ok:
            status = 200
        elif code == "not_found":
            status = 404
        elif code in ("invalid_state", "state_conflict",
                      "idempotency_conflict"):
            status = 409
        elif code == "invalid_argument":
            status = 400
        elif code in ("unavailable", "lifecycle_state_unavailable"):
            status = 503
        else:
            status = 500
        sys.stderr.write(
            "[bridge] visual lifecycle ok={} action={} artifact={} "
            "elapsed={:.2f}s\n".format(
                ok, result.get("action"), result.get("artifact_id"),
                time.time() - started))
        self._json(status, result)

    def do_GET(self):
        if self.path == "/health":
            socket_path, daemon_token = _daemon_settings()
            self._json(200, {
                "ok": True,
                "claude": CLAUDE_BIN,
                "model": MODEL or "default",
                "token_required": bool(TOKEN),
                "executors": ["builtin", "claude_code"],
                "permissions": ["ask", "edits", "auto", "full"],
                "device_bridge": bool(socket_path and daemon_token),
                "cancellable": True,
                "active_turns": _active_turn_count(),
                "last_cancel_at": _LAST_CANCEL_AT or None,
            })
            return
        self._error(404, "未知路径")

    def do_POST(self):
        started = time.time()
        if self.path == "/v1/cancel":
            self._handle_cancel()
            return
        if self.path == "/v1/visual/reindex":
            self._handle_visual_reindex()
            return
        if self.path == "/v1/visual/lifecycle":
            self._handle_visual_lifecycle()
            return
        if self.path not in ("/v1/agent", "/agent"):
            self._error(404, "未知路径")
            return
        if not self._authorized():
            self._error(401, "未授权：请检查外部 Agent 的 API Key")
            return
        try:
            length = int(self.headers.get("content-length", "0"))
        except ValueError:
            self._error(400, "content-length 无效")
            return
        if length <= 0:
            self._error(400, "请求体为空")
            return
        if length > MAX_BODY:
            self._error(413, "请求体过大")
            return
        raw = self.rfile.read(length)
        try:
            body = json.loads(raw.decode("utf-8"))
            if not isinstance(body, dict):
                raise BadRequest("请求体必须是 JSON 对象")
        except (UnicodeDecodeError, json.JSONDecodeError) as error:
            # Diagnostic only: never log the body itself.
            sys.stderr.write(
                "[bridge] body rejected len={} head={!r} tail={!r} err={}: {}\n"
                .format(len(raw), raw[:1], raw[-1:],
                        type(error).__name__, str(error)[:120]))
            self._error(400, "请求体不是 JSON")
            return
        except BadRequest as error:
            self._error(400, str(error))
            return

        stream_requested = (
            "application/x-ndjson" in self.headers.get("accept", "")
            or self.headers.get("x-klina-stream", "").strip() == "1")
        session, turn = session_identity(self.headers, body)
        scope = "{}:{}".format(session, turn)
        stream_sink = None
        if stream_requested:
            self._stream_start()
            stream_sink = _TurnStream(session, turn, self._stream_write)
        # The durable evidence collector must exist even for a buffered
        # request: its events ride the JSON response, not the NDJSON stream.
        event_sink = stream_sink or _TurnStream(
            session, turn, lambda _payload: None)

        # A recorded rehearsal answers first when the demo asks for it. The
        # pause keeps the thinking state on screen long enough to read as
        # thinking instead of a flicker; model, tools and TTS paths are
        # untouched, and with no KLINA_REPLAY_FILE nothing here runs.
        try:
            replayed = replay_proposal(body)
        except (OSError, ValueError, TypeError) as error:
            sys.stderr.write(
                "[bridge] replay skipped: {}\n".format(type(error).__name__))
            replayed = None
        if replayed is not None:
            delay = float(os.environ.get("KLINA_REPLAY_DELAY_S", "1.2") or 0)
            if delay > 0:
                time.sleep(delay)
            sys.stderr.write("[bridge] replay request={!r}\n".format(
                str(body.get("request", ""))[:60]))
            if stream_sink is not None:
                stream_sink.finish(replayed)
                self._stream_close()
            else:
                self._json(200, replayed)
            return

        executor = _header(self.headers, "x-klina-executor")
        brain = None
        if executor:
            try:
                brain = parse_full_agent(self.headers)
            except BadRequest as error:
                if stream_sink is not None:
                    stream_sink.fail("bad_request", str(error))
                    self._stream_close()
                else:
                    self._error(400, str(error))
                return
            except NotConfigured as error:
                if stream_sink is not None:
                    stream_sink.fail("not_configured", str(error))
                    self._stream_close()
                else:
                    self._error(503, str(error))
                return
        scene_dir = ""
        session_entry = None
        turn_entry = None
        pooled = False
        budget_token = None
        try:
            # A greeting has fixed wording and no side effects. Answering it
            # without a CLI process removes the 4-6 s startup from the most
            # common short turn; anything with actual content still runs the
            # full agent.
            greeting = _greeting_reply(body.get("request"))
            if greeting is not None:
                sys.stderr.write(
                    "[bridge] fast reply: greeting session={}\n".format(
                        session))
                proposal = {
                    "reply": greeting,
                    "rationale": "问候不需要执行器。",
                    "calls": [],
                }
                if stream_sink is not None:
                    stream_sink.finish(proposal)
                    self._stream_close()
                else:
                    self._json(200, proposal)
                return
            # Claim the turn before any queue wait: a cancel arriving while
            # this request waits for a session/scene slot must be remembered,
            # not answered with "unknown turn".
            turn_entry = _register_turn(
                turn, _header(self.headers, "x-klina-task-id").strip(),
                session)
            if turn_entry is None:
                self._failure(stream_sink, 409, "duplicate_turn",
                              "该回合已在执行")
                return
            session_entry = acquire_session_lock(session)
            _TURN_CHARGE.reset()
            budget_token = _budget_preflight(turn or session)
            if brain is not None and brain["permission"] != "ask":
                if not _SCENE_POOL.acquire(timeout=_SCENE_QUEUE_TIMEOUT):
                    raise Busy(
                        "场景通道繁忙（并发上限 {}），请稍后重试".format(
                            _SCENE_CONCURRENCY))
                pooled = True
                scene_dir = tempfile.mkdtemp(prefix="klina-scene-")
                os.chmod(scene_dir, 0o700)
                prompt = build_agent_prompt(body)
                proposal = normalize_agent_result(
                    run_full_agent(prompt, brain, scene_scope=scope,
                                   scene_dir=scene_dir,
                                   workspace_scope=scope,
                                   workspace_session=session,
                                   workspace_turn=turn,
                                   stream_sink=event_sink),
                    scope=scope, handle_directory=scene_dir)
                sys.stderr.write(
                    "[bridge] full agent executor={} permission={} model={} "
                    "session={}\n".format(
                        brain["executor"], brain["permission"],
                        brain["model"] or "default", session,
                    )
                )
            elif brain is not None:
                prompt = build_prompt(body)
                proposal = normalize_proposal(
                    _first_document(run_full_agent(
                        prompt, brain, stream_sink=event_sink,
                        workspace_scope=scope, workspace_session=session,
                        workspace_turn=turn))
                )
                sys.stderr.write(
                    "[bridge] full agent executor={} permission={} model={} "
                    "session={}\n".format(
                        brain["executor"], brain["permission"],
                        brain["model"] or "default", session,
                    )
                )
            else:
                prompt = build_prompt(body)
                document = run_claude(prompt)
                proposal = normalize_proposal(document)
        except budget_ledger.BudgetBlocked as error:
            # Refused before the CLI started: no charge, and the caller sees
            # why instead of a silently skipped turn.
            self._failure(stream_sink, 402, "budget_blocked", str(error))
        except Busy as error:
            self._failure(stream_sink, 503, "busy", str(error))
        except BadRequest as error:
            self._failure(stream_sink, 502, "bad_plan",
                          "Claude 返回无效计划：" + str(error))
        except subprocess.TimeoutExpired:
            self._failure(stream_sink, 504, "timeout", "Claude 响应超时")
        except NotConfigured as error:
            self._failure(stream_sink, 503, "not_configured", str(error))
        except TurnCancelled:
            # The daemon already owns the task state after asking for this
            # cancel; report it clearly instead of as an agent failure.
            self._failure(stream_sink, 409, "cancelled", "回合已取消")
        except RuntimeError as error:
            self._failure(stream_sink, 502, "agent_failed",
                          "Claude 调用失败：" + str(error))
        except Exception as error:  # unexpected; never leak a traceback to Klina
            self._failure(stream_sink, 500, "internal",
                          "桥接内部错误：" + type(error).__name__)
        else:
            if stream_sink is not None:
                stream_sink.finish(proposal)
                self._stream_close()
            else:
                self._json(200, proposal)
        finally:
            _unregister_turn(turn, turn_entry)
            _budget_settle(budget_token, turn or session)
            if pooled:
                _SCENE_POOL.release()
            if session_entry is not None:
                release_session_lock(session, session_entry)
            if scene_dir:
                shutil.rmtree(scene_dir, ignore_errors=True)
            sys.stderr.write(
                "[bridge] POST {} {}ms executor={}\n".format(
                    self.path, int((time.time() - started) * 1000),
                    executor or "plan",
                )
            )


def _first_document(document):
    structured = document.get("structured_output")
    if isinstance(structured, dict):
        return structured
    return parse_json_text(str(document.get("result") or ""))


def main():
    try:
        _write_health_once()
    except OSError as error:
        sys.stderr.write("[bridge] health write failed: {}\n".format(error))
    threading.Thread(target=_health_loop, name="klina-health",
                     daemon=True).start()
    server = ThreadingHTTPServer((HOST, PORT), Handler)
    print(
        "[bridge] listening on http://{}:{}/v1/agent (claude={}{})".format(
            HOST, PORT, CLAUDE_BIN,
            ", model=" + MODEL if MODEL else "",
        ),
        flush=True,
    )
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
