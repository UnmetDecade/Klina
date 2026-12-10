
(function () {
  "use strict";

  // HTTP lives in api.js; pages never call fetch directly.
  const { requestFailure, api, apiOnce, postControl } =
    window.KlinaConsoleApi;

  // Per-page refresh cadence. History and static-content pages are loaded when
  // they become active (selectTab) and then stay put; live operational views
  // keep polling. 0 means "activation/manual refresh only".
  const REFRESH_POLICY_MS = {
    overview: 5000,
    devices: 15000,
    entities: 10000,
    tasks: 4000,
    audit: 25000,
    commands: 25000,
    health: 5000,
    agents: 15000,
    sessions: 0,
    memory: 0,
    visual: 0,
    knowledge: 0,
    display: 5000,
    prompts: 0,
    metrics: 45000,
    assets: 0,
    storage: 0,
    tests: 0,
    settings: 0,
  };
  const REFRESH_TICK_MS = 1000;

  const PAGE_META = {
    overview: "概览",
    devices: "设备",
    entities: "实体",
    tasks: "任务",
    audit: "审计",
    commands: "命令",
    health: "健康中心",
    agents: "Agent 与模型",
    sessions: "会话",
    memory: "记忆",
    visual: "视觉项目库",
    knowledge: "知识卡",
    display: "显示运行时",
    prompts: "提示词",
    metrics: "指标",
    assets: "静态资源与许可证",
    storage: "存储概览",
    tests: "测试中心",
    settings: "设置",
  };

  // Server-side list configuration. Every list page reads one page at a time
  // through the opaque cursor; filter changes reset the cursor stack.
  const SERVER_LISTS = {
    tasks: {
      path: "/api/tasks", unit: "个", searchKey: "taskFilter",
      statusKey: "taskStatus", statusParam: "status",
      statuses: ["running", "planning", "queued", "waiting_for_confirmation",
        "completed", "failed", "cancelled", "recovery_required",
        "unknown_outcome"],
    },
    audit: {
      path: "/api/audit", unit: "条", searchKey: "auditFilter",
      phaseKey: "auditPhase",
    },
    commands: {
      path: "/api/commands", unit: "条", searchKey: "commandFilter",
      statusKey: "commandState", statusParam: "state",
      statuses: ["confirmed", "dispatched", "accepted", "resolved", "revoked",
        "sent", "authorized", "audit_written", "command_written", "prepared"],
    },
    sessions: {
      path: "/api/sessions", unit: "个", searchKey: "sessionFilter",
    },
    memory: {
      path: "/api/memory", unit: "条", searchKey: "memoryFilter",
      statusKey: "memoryKind", statusParam: "kind",
      statuses: ["preference", "fact", "project", "task", "experience",
        "environment"],
    },
    visual: {
      path: "/api/visual-projects", unit: "个", searchKey: "visualFilter",
      statusKey: "visualKind", statusParam: "kind",
      extraParams: [["lifecycle", "visualLifecycle"]],
    },
    metrics: {
      path: "/api/metrics/turns", unit: "个", searchKey: "metricsFilter",
    },
  };

  function freshServerList() {
    return {
      rows: [], stack: [], usedCursor: "", hasMore: false, nextCursor: "",
      total: null, totalExact: false, partial: false, warnings: [],
      available: true, loaded: false, loading: false, error: "", generatedAt: 0,
    };
  }

  const STATUS_LABELS = {
    completed: "完成", failed: "失败", cancelled: "已取消", running: "运行中",
    planning: "规划中", queued: "排队中", waiting_for_confirmation: "等待确认",
    recovery_required: "需要恢复", unknown_outcome: "结果未知", confirmed: "已确认",
    dispatched: "已派发", prepared: "已准备", accepted: "已受理", resolved: "已解决",
    revoked: "已撤销", sent: "已发送", authorized: "已授权", audit_written: "审计已写",
    command_written: "命令已写", started: "已开始", created: "已创建", verified: "已验证",
    status_changed: "状态变更", tool_result: "工具结果", tool_call: "工具调用",
    tool_call_started: "工具开始", tool_call_progress: "工具进度",
    tool_call_finished: "工具结束", agent_process_started: "Agent 进程开始",
    agent_process_exited: "Agent 进程退出", agent_process_crashed: "Agent 进程崩溃",
    wake: "唤醒", error: "错误", reply: "回复",
    preference: "偏好", fact: "事实", project: "项目", task: "任务",
    experience: "经验", environment: "环境",
    user_explicit: "用户明确", task_result: "任务结果",
    external_document: "外部文档", system_observation: "系统观察",
    model_inference: "模型推测", unverified: "未验证", observed: "已观察",
    user: "用户", assistant: "助手", system: "系统",
    result: "结果", ready: "就绪", online: "在线", offline: "离线", stale: "状态过期",
    passed: "通过", partial: "部分通过", skipped: "跳过",
    not_available: "不可用", invalid: "无效",
    present: "存在", absent: "缺失",
    published: "已发布", review: "待审核", quarantined: "隔离",
    rejected: "已拒绝", disabled: "已停用",
    healthy: "正常", ok: "正常", degraded: "降级", unknown: "未知",
    not_run: "未运行", not_configured: "未配置", not_measured: "未测量",
    not_collected: "未采集", not_queried: "未查询", unavailable: "不可用",
    paused: "暂停", visible: "可见", hidden: "隐藏", rebuilding: "重建中",
    measured: "已测量", reported: "已上报", derived: "派生",
    unknown_availability: "未知", all: "全部",
    active: "活跃", archived: "已归档", trashed: "回收站",
  };

  const DOMAIN_LABELS = {
    light: "灯", switch: "开关", lock: "门锁", fan: "风扇", sensor: "传感器",
    binary_sensor: "二元传感器", climate: "空调", cover: "窗帘", media_player: "媒体",
    vacuum: "扫地机", camera: "摄像头", scene: "场景", script: "脚本",
    automation: "自动化", person: "人员", weather: "天气", sun: "太阳",
  };

  const PHASE_LABELS = { prepared: "PREPARED", result: "RESULT" };
  const ROLE_LABELS = { user: "用户", assistant: "助手", system: "系统" };

  const TONE = {
    completed: "good", confirmed: "good", resolved: "good", accepted: "good",
    ready: "good", verified: "good", online: "good", present: "good",
    passed: "good",
    failed: "critical", revoked: "critical", offline: "critical", absent: "critical",
    unknown_outcome: "serious", recovery_required: "serious", invalid: "serious",
    warning: "warning", waiting_for_confirmation: "warning", prepared: "warning",
    stale: "warning", partial: "warning", not_available: "warning", skipped: "neutral",
    running: "info", planning: "info", queued: "info", dispatched: "info",
    sent: "info", authorized: "info", audit_written: "info", command_written: "info",
    started: "info", created: "info", result: "info",
    status_changed: "info", tool_call: "info", wake: "info",
    tool_call_started: "info", tool_call_progress: "info",
    tool_call_finished: "info", agent_process_started: "info",
    agent_process_exited: "info", agent_process_crashed: "critical",
    tool_result: "good", reply: "good", error: "critical",
    preference: "violet", fact: "violet", project: "info",
    task: "neutral", experience: "violet", environment: "neutral",
    user_explicit: "good", task_result: "info", external_document: "info",
    system_observation: "neutral", model_inference: "warning",
    unverified: "warning", observed: "info", system: "violet",
    user: "info", assistant: "warning",
    published: "good", review: "warning", quarantined: "serious",
    rejected: "critical",
    healthy: "good", ok: "good", degraded: "warning", unknown: "neutral",
    not_run: "neutral", not_configured: "neutral", not_measured: "neutral",
    not_collected: "neutral", not_queried: "neutral", unavailable: "neutral",
    paused: "warning", visible: "good", hidden: "neutral",
    rebuilding: "warning", measured: "good", reported: "info",
    derived: "info", legacy: "warning", web_bundle: "info",
    active: "good", archived: "info", trashed: "warning",
  };

  const state = {
    tab: "overview",
    overview: null,
    recentTasks: null,
    devices: null,
    areaFilter: "",
    deviceDetail: null,
    devicePointerDown: false,
    entities: null,
    entitiesAt: 0,
    entityFilter: "",
    onlyControllable: false,
    lists: {
      tasks: freshServerList(),
      audit: freshServerList(),
      commands: freshServerList(),
      sessions: freshServerList(),
      memory: freshServerList(),
      visual: freshServerList(),
      metrics: freshServerList(),
    },
    listLimit: 25,
    taskFilter: "",
    taskStatus: "",
    auditFilter: "",
    auditPhase: "",
    auditTool: "",
    auditTask: "",
    auditRange: "",
    commandFilter: "",
    commandState: "",
    sessionFilter: "",
    memoryFilter: "",
    memoryKind: "",
    visualFilter: "",
    visualKind: "",
    visualLifecycle: "active",
    health: null,
    agents: null,
    modelUsage: null,
    display: null,
    displayEvents: null,
    displayCycles: null,
    prompts: null,
    metricSummary: null,
    metricTurns: freshServerList(),
    benchmarks: null,
    assets: null,
    thirdParty: null,
    licenses: null,
    knowledge: null,
    knowledgeFilter: "",
    knowledgeType: "",
    storage: null,
    storageHealth: null,
    tests: null,
    pages: { tasks: 0, audit: 0, commands: 0, sessions: 0, memory: 0, entities: 0, devices: 0, tests: 0 },
    lastRefresh: 0,
    drawer: null,
    autoRefresh: true,
    refreshing: false,
    controlBusy: false,
    loadSeq: 0,
    assistantSettings: null,
    commandBusy: false,
  };

  const $ = (id) => document.getElementById(id);

  // ---------------------------------------------------------------- navigation
  const NAV_COLLAPSE_KEY = "klina.console.nav.collapsed";

  function readCollapsedGroups() {
    try {
      const value = JSON.parse(localStorage.getItem(NAV_COLLAPSE_KEY) || "[]");
      return new Set(Array.isArray(value) ? value.filter(
        (item) => typeof item === "string") : []);
    } catch (_) {
      return new Set();
    }
  }

  function writeCollapsedGroups(collapsed) {
    try {
      localStorage.setItem(NAV_COLLAPSE_KEY,
        JSON.stringify([...collapsed].slice(0, 20)));
    } catch (_) { /* storage can be unavailable; the menu still works */ }
  }

  function navLabels() {
    return [...document.querySelectorAll("#sidebar .nav-label")];
  }

  function applyNavGroups() {
    const collapsed = readCollapsedGroups();
    navLabels().forEach((label) => {
      const group = label.textContent.trim();
      const isCollapsed = collapsed.has(group);
      label.setAttribute("aria-expanded", String(!isCollapsed));
      let item = label.nextElementSibling;
      while (item && !item.classList.contains("nav-label")) {
        if (item.classList.contains("nav-item")) {
          item.classList.toggle("collapsed", isCollapsed);
        }
        item = item.nextElementSibling;
      }
    });
  }

  function toggleNavGroup(label) {
    const group = label.textContent.trim();
    if (!group) return;
    const collapsed = readCollapsedGroups();
    if (collapsed.has(group)) collapsed.delete(group);
    else collapsed.add(group);
    writeCollapsedGroups(collapsed);
    applyNavGroups();
  }

  function setNavOpen(open) {
    const sidebar = $("sidebar");
    const backdrop = $("nav-backdrop");
    const toggle = $("nav-toggle");
    if (!sidebar || !backdrop || !toggle) return;
    sidebar.classList.toggle("open", open);
    backdrop.classList.toggle("hidden", !open);
    document.body.classList.toggle("nav-open", open);
    toggle.setAttribute("aria-expanded", String(open));
    toggle.setAttribute("aria-label", open ? "关闭导航" : "打开导航");
    if (open) {
      const active = sidebar.querySelector(".nav-item.active");
      if (active) active.focus({ preventScroll: true });
    } else if (sidebar.contains(document.activeElement)) {
      toggle.focus({ preventScroll: true });
    }
  }

  // Desktop sidebar collapse. Independent of the mobile overlay drawer: the
  // collapsed rail keeps icons and shows the page name as a native tooltip.
  const SIDEBAR_COLLAPSE_KEY = "klina.console.sidebar.collapsed";

  function setSidebarCollapsed(collapsed, persist) {
    const app = document.querySelector(".app");
    const button = $("sidebar-collapse");
    if (!app || !button) return;
    app.classList.toggle("sidebar-collapsed", collapsed);
    button.setAttribute("aria-expanded", String(!collapsed));
    button.setAttribute("aria-label", collapsed ? "展开侧边栏" : "收起侧边栏");
    button.title = collapsed ? "展开侧边栏" : "收起侧边栏";
    document.querySelectorAll("#sidebar .nav-item").forEach((item) => {
      item.title = collapsed ? (item.dataset.tip || "") : "";
    });
    if (persist) {
      try {
        localStorage.setItem(SIDEBAR_COLLAPSE_KEY, collapsed ? "1" : "0");
      } catch (_) { /* storage can be unavailable; the rail still works */ }
    }
  }

  function navIsOverlay() {
    return window.matchMedia("(max-width: 980px)").matches;
  }

  function esc(value) {
    return String(value === undefined || value === null ? "" : value)
      .replace(/[&<>"']/g, (character) => ({
        "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;",
      }[character]));
  }

  // Absolute data paths are real but the account name is not page content:
  // collapse the home prefix to `~` so screenshots and shared views do not
  // carry a local user name.
  function shortPath(value) {
    const text = String(value === undefined || value === null ? "" : value);
    return text
      .replace(/^\/Users\/[^/]+\//, "~/")
      .replace(/^\/home\/[^/]+\//, "~/")
      .replace(/^[A-Za-z]:\\Users\\[^\\]+\\/, "~\\");
  }

  // Conservative Markdown renderer for knowledge cards and project docs.
  // Every input byte is escaped first; only headings, paragraphs, lists,
  // fenced code, blockquotes, tables, inline code, emphasis and http(s) links
  // are recognised. Raw HTML, images, iframes and javascript: URLs are never
  // emitted.
  function inlineMarkdown(raw) {
    let text = esc(raw);
    text = text.replace(/`([^`]+)`/g, "<code>$1</code>");
    text = text.replace(/\[([^\]]+)\]\((https?:\/\/[^\s)]+)\)/g,
      '<a href="$2" rel="noopener noreferrer" target="_blank">$1</a>');
    text = text.replace(/\*\*([^*]+)\*\*/g, "<strong>$1</strong>");
    text = text.replace(/(^|[^*])\*([^*]+)\*/g, "$1<em>$2</em>");
    return text;
  }

  function stripFrontmatter(source) {
    const match = String(source || "").match(
      /^\s*---\r?\n[\s\S]*?\r?\n---\r?\n?/);
    return match ? String(source).slice(match[0].length) : String(source || "");
  }

  function renderMarkdownSafe(source) {
    const lines = String(source || "").replace(/\r\n?/g, "\n").split("\n");
    const html = [];
    let paragraph = [];
    let list = "";
    const flushParagraph = () => {
      if (paragraph.length === 0) return;
      html.push("<p>" + inlineMarkdown(paragraph.join(" ")) + "</p>");
      paragraph = [];
    };
    const closeList = () => {
      if (list) html.push("</" + list + ">");
      list = "";
    };
    const cellsOf = (line) => line.trim()
      .replace(/^\|/, "").replace(/\|$/, "").split("|")
      .map((cell) => cell.trim());
    const isSeparator = (line) => {
      const cells = cellsOf(line);
      return cells.length > 0 && cells.every(
        (cell) => /^:?-{3,}:?$/.test(cell));
    };

    for (let index = 0; index < lines.length;) {
      const line = lines[index];
      if (/^\s*```/.test(line)) {
        flushParagraph();
        closeList();
        const code = [];
        index += 1;
        while (index < lines.length && !/^\s*```/.test(lines[index])) {
          code.push(lines[index]);
          index += 1;
        }
        index += 1;
        html.push("<pre><code>" + esc(code.join("\n")) + "</code></pre>");
        continue;
      }
      if (!line.trim()) {
        flushParagraph();
        closeList();
        index += 1;
        continue;
      }
      const heading = line.match(/^(#{1,6})\s+(.*)$/);
      if (heading) {
        flushParagraph();
        closeList();
        const level = heading[1].length;
        html.push("<h" + level + ">" + inlineMarkdown(heading[2])
          + "</h" + level + ">");
        index += 1;
        continue;
      }
      if (line.includes("|") && index + 1 < lines.length
        && isSeparator(lines[index + 1])) {
        flushParagraph();
        closeList();
        const head = cellsOf(line);
        index += 2;
        const body = [];
        while (index < lines.length && lines[index].includes("|")
          && lines[index].trim()) {
          body.push(cellsOf(lines[index]));
          index += 1;
        }
        html.push("<table><thead><tr>"
          + head.map((cell) => "<th>" + inlineMarkdown(cell) + "</th>").join("")
          + "</tr></thead><tbody>"
          + body.map((row) => "<tr>" + row.map(
            (cell) => "<td>" + inlineMarkdown(cell) + "</td>").join("")
            + "</tr>").join("")
          + "</tbody></table>");
        continue;
      }
      const bullet = line.match(/^\s*[-*+]\s+(.*)$/);
      const ordered = line.match(/^\s*\d+\.\s+(.*)$/);
      if (bullet || ordered) {
        flushParagraph();
        const wanted = bullet ? "ul" : "ol";
        if (list !== wanted) {
          closeList();
          html.push("<" + wanted + ">");
          list = wanted;
        }
        html.push("<li>" + inlineMarkdown((bullet || ordered)[1]) + "</li>");
        index += 1;
        continue;
      }
      const quote = line.match(/^\s*>\s?(.*)$/);
      if (quote) {
        flushParagraph();
        closeList();
        html.push("<blockquote>" + inlineMarkdown(quote[1]) + "</blockquote>");
        index += 1;
        continue;
      }
      closeList();
      paragraph.push(line);
      index += 1;
    }
    flushParagraph();
    closeList();
    return html.join("");
  }

  function shortId(id) {
    if (!id) return "—";
    return String(id).slice(0, 8);
  }

  function formatCount(value) {
    if (value === null || value === undefined) return "—";
    const number = Number(value);
    if (Number.isNaN(number) || number < 0) return "—";
    if (number >= 10000) return (number / 1000).toFixed(number >= 100000 ? 0 : 1) + "k";
    return number.toLocaleString("zh-CN");
  }

  function formatNumber(value) {
    if (value === null || value === undefined) return "—";
    const number = Number(value);
    if (Number.isNaN(number) || number < 0) return "—";
    return number.toLocaleString("zh-CN");
  }

  function fmtBytes(value) {
    const bytes = Number(value);
    if (!Number.isFinite(bytes) || bytes < 0) return "—";
    if (bytes < 1024) return bytes + " B";
    if (bytes < 1024 * 1024) return (bytes / 1024).toFixed(1) + " KB";
    if (bytes < 1024 * 1024 * 1024) return (bytes / 1024 / 1024).toFixed(1) + " MB";
    return (bytes / 1024 / 1024 / 1024).toFixed(2) + " GB";
  }

  function fmtIso(value) {
    if (!value) return "—";
    const date = new Date(value);
    if (Number.isNaN(date.getTime())) return String(value);
    return date.toLocaleString("zh-CN", { hour12: false });
  }

  function fmtTime(ms) {
    if (!ms) return "—";
    const date = new Date(Number(ms));
    if (Number.isNaN(date.getTime())) return "—";
    return date.toLocaleString("zh-CN", { hour12: false });
  }

  function fmtRelative(ms) {
    if (!ms) return "—";
    const delta = Math.max(0, Date.now() - Number(ms));
    if (delta < 5000) return "刚刚";
    if (delta < 60000) return Math.floor(delta / 1000) + " 秒前";
    if (delta < 3600000) return Math.floor(delta / 60000) + " 分钟前";
    if (delta < 86400000) return Math.floor(delta / 3600000) + " 小时前";
    return Math.floor(delta / 86400000) + " 天前";
  }

  function fmtBytes(bytes) {
    const value = Number(bytes);
    if (!value || value < 0) return "—";
    const units = ["B", "KB", "MB", "GB"];
    let index = 0;
    let size = value;
    while (size >= 1024 && index < units.length - 1) { size /= 1024; index += 1; }
    return (index === 0 ? size : size.toFixed(1)) + " " + units[index];
  }

  function statusLabel(value) {
    const key = String(value || "unknown");
    return STATUS_LABELS[key] || key;
  }

  function toneClass(value) {
    return "tone-" + (TONE[String(value || "")] || "neutral");
  }

  function badge(value, context) {
    const key = String(value || "unknown");
    let label = STATUS_LABELS[key] || key;
    if (context === "phase") label = PHASE_LABELS[key] || key;
    if (context === "role") label = ROLE_LABELS[key] || key;
    if (context === "domain") label = DOMAIN_LABELS[key] || key;
    return '<span class="badge" title="' + esc(key) + '">'
      + '<i class="badge-dot ' + toneClass(key) + '"></i>' + esc(label) + "</span>";
  }

  function emptyRow(cols, message) {
    return '<tr><td colspan="' + cols + '" class="empty">' + esc(message) + "</td></tr>";
  }

  function payloadBlock(raw) {
    if (!raw) return "";
    let pretty = raw;
    try { pretty = JSON.stringify(JSON.parse(raw), null, 2); } catch (_) { pretty = raw; }
    return '<pre class="payload">' + esc(pretty) + "</pre>";
  }

  let dismissedBanner = "";
  function showBanner(message, tone) {
    const banner = $("banner");
    banner.classList.toggle("ok", tone === "ok");
    if (!message) {
      dismissedBanner = "";
      banner.classList.add("hidden");
      $("banner-text").textContent = "";
      return;
    }
    if (message === dismissedBanner) {
      banner.classList.add("hidden");
      return;
    }
    $("banner-text").textContent = message;
    banner.classList.remove("hidden");
  }

  // Conversation lives in the voice channel only. The console keeps the
  // transcripts on the session/task pages; it never renders a chat panel.

  let toastTimer = null;
  function toast(message, isError) {
    const element = $("toast");
    element.textContent = message;
    element.classList.toggle("error", Boolean(isError));
    element.classList.remove("hidden");
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => element.classList.add("hidden"), 3200);
  }

  function statCard(value, label, tone) {
    return '<article class="card stat tone-' + tone + '">'
      + '<div class="stat-label">' + esc(label) + "</div>"
      + '<div class="stat-value">' + formatNumber(value) + "</div>"
      + "</article>";
  }

  // Overview KPI: `value` is already formatted ("—" when unknown) so the
  // card never prints NaN. Clicking the whole tile jumps to the owning page.
  function kpiCard(value, label, tone, sub, target) {
    return '<article class="card stat tone-' + tone + '" data-goto="' + esc(target)
      + '" role="button" tabindex="0">'
      + '<div class="stat-label">' + esc(label) + "</div>"
      + '<div class="stat-value">' + esc(value) + "</div>"
      + '<div class="stat-sub">' + esc(sub) + "</div>"
      + "</article>";
  }

  function summaryTile(value, label, tone) {
    return '<div class="summary-tile">'
      + '<span class="summary-value">' + formatNumber(value) + "</span>"
      + '<span class="summary-label">' + esc(label) + "</span>"
      + (tone ? '<span class="status-dot ' + tone + '"></span>' : "")
      + "</div>";
  }

  function pagerHtml(key, page, pages, total, unit) {
    return '<span class="pager-total">共 ' + formatNumber(total) + " " + (unit || "条") + "</span>"
      + '<span class="pager-right">'
      + '<span class="pager-page">' + (page + 1) + " / " + pages + "</span>"
      + '<button class="btn small" type="button" data-pager="' + key + '" data-dir="-1"'
      + (page <= 0 ? " disabled" : "") + ">上一页</button>"
      + '<button class="btn small" type="button" data-pager="' + key + '" data-dir="1"'
      + (page >= pages - 1 ? " disabled" : "") + ">下一页</button>"
      + "</span>";
  }

  function fitRows(wrap, rowHeight) {
    if (window.innerWidth <= 980) return 8;
    const height = wrap ? wrap.clientHeight : 0;
    if (!height || height < 150) return 7;
    return Math.max(3, Math.floor((height - 46) / rowHeight));
  }

  function paginateItems(items, key, wrap, rowHeight) {
    const size = fitRows(wrap, rowHeight);
    const pages = Math.max(1, Math.ceil(items.length / size));
    let page = state.pages[key] || 0;
    if (page > pages - 1) page = pages - 1;
    state.pages[key] = page;
    const start = page * size;
    return { rows: items.slice(start, start + size), page, pages, total: items.length };
  }

  function resetPage(key) {
    state.pages[key] = 0;
  }

  // Server-side lists. The console never filters a full history client-side:
  // filters and cursors go to the API, and each page is at most 200 rows.
  function serverListUrl(key, cursor) {
    const conf = SERVER_LISTS[key];
    const params = new URLSearchParams();
    params.set("limit", String(state.listLimit));
    if (cursor) params.set("cursor", cursor);
    const query = String(state[conf.searchKey] || "").trim();
    if (query) params.set("q", query);
    if (conf.statusKey && state[conf.statusKey]) {
      params.set(conf.statusParam, state[conf.statusKey]);
    }
    if (conf.phaseKey && state[conf.phaseKey]) {
      params.set("phase", state[conf.phaseKey]);
    }
    if (Array.isArray(conf.extraParams)) {
      for (const pair of conf.extraParams) {
        if (pair && pair[0] && pair[1] && state[pair[1]]) {
          params.set(pair[0], state[pair[1]]);
        }
      }
    }
    if (key === "audit") {
      // These map to real audit_logs columns; empty values are omitted so the
      // console never invents a filter the query cannot honour.
      const tool = String(state.auditTool || "").trim();
      const task = String(state.auditTask || "").trim();
      if (tool) params.set("tool_id", tool);
      if (task) params.set("task_id", task);
      if (state.auditRange) {
        params.set("from", String(Date.now() - Number(state.auditRange)));
      }
    }
    return conf.path + "?" + params.toString();
  }

  async function loadServerList(key, options) {
    const list = state.lists[key];
    if (!list) return;
    const opts = options || {};
    if (opts.reset) {
      list.stack = [];
      list.usedCursor = "";
      list.nextCursor = "";
    }
    list.loading = true;
    try {
      const data = await api(serverListUrl(key, list.usedCursor), 20000);
      const page = data.page || {};
      list.rows = Array.isArray(data.items) ? data.items : [];
      list.available = data.available !== false;
      list.hasMore = Boolean(page.has_more);
      list.nextCursor = page.next_cursor || "";
      list.total = typeof page.total === "number" ? page.total : null;
      list.totalExact = Boolean(page.total_is_exact);
      list.partial = Boolean(data.partial_history);
      list.warnings = Array.isArray(data.warnings) ? data.warnings : [];
      list.stats = data.stats || null;
      list.generatedAt = data.generated_at_ms || Date.now();
      list.loaded = true;
      list.error = list.available ? "" : (data.reason || data.message || "unavailable");
    } catch (error) {
      list.error = error.message;
      list.rows = [];
      list.loaded = true;
      list.available = false;
      list.hasMore = false;
      list.nextCursor = "";
    } finally {
      list.loading = false;
    }
    if (RERENDER[key]) RERENDER[key]();
  }

  async function serverPage(key, direction) {
    const list = state.lists[key];
    if (!list || list.loading) return;
    if (direction > 0) {
      if (!list.hasMore || !list.nextCursor) return;
      list.stack.push(list.usedCursor);
      list.usedCursor = list.nextCursor;
    } else {
      if (list.stack.length === 0) return;
      list.usedCursor = list.stack.pop();
    }
    await loadServerList(key, {});
  }

  function serverPagerHtml(key) {
    const list = state.lists[key];
    const conf = SERVER_LISTS[key];
    const pageNumber = list.stack.length + 1;
    const total = list.totalExact && list.total !== null
      ? "共 " + formatNumber(list.total) + " " + conf.unit
      : "总数未精确统计";
    const limits = [25, 50, 100].map((size) =>
      '<option value="' + size + '"' + (state.listLimit === size ? " selected" : "")
      + ">" + size + "</option>").join("");
    return '<span class="pager-total">' + total + "</span>"
      + '<span class="pager-right">'
      + '<span class="pager-limit">每页 <select data-limit="' + key + '">'
      + limits + "</select></span>"
      + '<span class="pager-page">第 ' + pageNumber + " 页</span>"
      + '<button class="btn small" type="button" data-server-pager="' + key
      + '" data-dir="-1"' + (list.stack.length === 0 || list.loading ? " disabled" : "")
      + ">上一页</button>"
      + '<button class="btn small" type="button" data-server-pager="' + key
      + '" data-dir="1"' + (!list.hasMore || list.loading ? " disabled" : "")
      + ">下一页</button>"
      + "</span>";
  }

  function renderFilterChips(containerId, values, selected, stateKey, listKey) {
    const chip = (value, label) =>
      '<button class="chip' + (selected === value ? " active" : "") + '" type="button"'
      + ' data-status="' + esc(value) + '">' + esc(label) + "</button>";
    const container = $(containerId);
    if (!container) return;
    container.innerHTML = chip("", "全部")
      + values.map((value) => chip(value, statusLabel(value))).join("");
    if (!container.dataset.bound) {
      container.dataset.bound = "1";
      container.addEventListener("click", (event) => {
        const button = event.target.closest("button[data-status]");
        if (!button) return;
        state[stateKey] = button.dataset.status;
        loadServerList(listKey, { reset: true });
      });
    }
  }

  function serverLoadingRow(columns, list, emptyMessage) {
    if (!list.loaded) return emptyRow(columns, "加载中");
    if (list.error) return emptyRow(columns, "加载失败：" + list.error);
    return emptyRow(columns, emptyMessage);
  }

  // ------------------------------------------------- M9b read-only pages
  // Every new page keeps the availability vocabulary of its source: missing
  // measurements read "未测量"/"未采集"/"unavailable" rather than zero, and
  // partial history is labelled instead of being presented as complete.

  function textOr(value, fallback) {
    if (value === null || value === undefined || value === "") {
      return fallback === undefined ? "—" : fallback;
    }
    return String(value);
  }

  function toneName(value) {
    return TONE[String(value || "")] || "neutral";
  }

  function statusTile(label, value, tone) {
    return '<article class="card stat tone-' + toneName(tone || value) + '">'
      + '<div class="stat-label">' + esc(label) + "</div>"
      + '<div class="stat-value">' + esc(textOr(value)) + "</div>"
      + "</article>";
  }

  function kvLine(label, valueHtml, mono) {
    return '<div class="kv-cell"><div class="label">' + esc(label) + "</div>"
      + '<div class="value' + (mono ? " mono" : "") + '">' + valueHtml + "</div></div>";
  }

  function kvLines(items) {
    return items.map((item) => kvLine(item[0], item[1], item[2])).join("");
  }

  function kvDl(items) {
    return '<dl class="kv">' + items.map((item) =>
      "<dt>" + item[0] + "</dt><dd>" + item[1] + "</dd>").join("") + "</dl>";
  }

  function noticeBox(kind, text) {
    return '<div class="notice' + (kind ? " " + kind : "") + '">' + text + "</div>";
  }

  function sourceNotices(data, options) {
    const opts = options || {};
    const parts = [];
    if (data && data.available === false && opts.requireAvailable !== false) {
      parts.push(noticeBox("error", "数据源不可用："
        + esc(data.reason || data.message || "unavailable")));
    }
    const warnings = (data && Array.isArray(data.warnings)) ? data.warnings : [];
    warnings.slice(0, 5).forEach((warning) => {
      parts.push(noticeBox("warn", esc(typeof warning === "string"
        ? warning : JSON.stringify(warning))));
    });
    return parts.join("");
  }

  function metricText(field, unit) {
    if (!field || field.availability !== "measured"
      || field.value === null || field.value === undefined) {
      const availability = field && field.availability
        ? statusLabel(field.availability) : "未测量";
      return '<span class="sub">' + esc(availability) + "</span>";
    }
    const value = Number(field.value);
    if (!Number.isFinite(value)) return '<span class="sub">—</span>';
    const digits = value >= 100 ? 0 : (value >= 10 ? 1 : 2);
    return esc(value.toFixed(digits)) + esc(unit || "");
  }

  // ----------------------------------------------------------- health
  async function loadHealth() {
    const results = await Promise.allSettled([
      api("/api/health"),
      api("/api/health/components"),
      api("/api/runtime/resources"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.health = {
      health: value(results[0]),
      components: value(results[1]),
      resources: value(results[2]),
      errors: results.filter((entry) => entry.status === "rejected")
        .map((entry) => entry.reason && entry.reason.message
          ? entry.reason.message : "request failed"),
    };
    renderHealth();
  }

  function renderHealth() {
    const data = state.health;
    if (!data) return;
    const health = data.health || {};
    const runtime = health.runtime || {};
    const consoleInfo = health.console || {};
    const components = data.components || {};
    const processes = components.processes || data.processes
      || runtime.processes || {};
    const daemon = processes.daemon || {};
    const tasks = runtime.tasks || {};
    const databaseInfo = runtime.database || {};
    $("health-kpis").innerHTML = [
      statusTile("运行时", statusLabel(runtime.status || "unknown"), runtime.status),
      statusTile("控制台", statusLabel(consoleInfo.status || "unknown"), consoleInfo.status),
      statusTile("任务（运行 / 排队）",
        (formatNumber(tasks.running) || "0") + " / " + (formatNumber(tasks.queued) || "0"),
        tasks.status || "neutral"),
      statusTile("数据库", statusLabel(databaseInfo.status || "unknown"), databaseInfo.status),
    ].join("");
    const notices = [];
    if (!data.health) notices.push(noticeBox("error", "运行时健康接口不可用。"));
    if (!data.components) notices.push(noticeBox("error", "健康组件快照不可用。"));
    data.errors.forEach((message) => notices.push(noticeBox("warn", esc(message))));
    $("health-notice").innerHTML = notices.join("");
    $("health-source").textContent = components.source || "runtime/health/*.json";

    const items = Array.isArray(components.components) ? components.components : [];
    $("health-component-rows").innerHTML = items.length === 0
      ? emptyRow(5, "暂无健康组件")
      : items.map((item) => {
        const impact = item.impact ? "影响：" + esc(item.impact) : "";
        const error = item.error_summary
          ? '<div class="sub">' + esc(item.error_summary) + "</div>" : "";
        return "<tr>"
          + '<td><span class="mono">' + esc(item.name) + "</span></td>"
          + '<td><span class="sub">' + esc(item.process || "—") + "</span></td>"
          + "<td>" + badge(item.status) + "</td>"
          + "<td>" + (impact || '<span class="sub">—</span>') + error + "</td>"
          + '<td class="time">' + (item.last_success_at
            ? esc(fmtRelative(item.last_success_at))
            : '<span class="sub">从未成功</span>')
          + (item.last_error_at
            ? '<span class="sub">最近错误 ' + esc(fmtRelative(item.last_error_at)) + "</span>"
            : "") + "</td></tr>";
      }).join("");

    const processEntries = Object.entries(processes);
    $("health-process-rows").innerHTML = processEntries.length === 0
      ? emptyRow(5, "暂无进程快照")
      : processEntries.map(([name, info]) => {
        const reasons = [info.reason, info.reason_text].filter(Boolean).join(" · ");
        const source = info.source || reasons || "—";
        return "<tr>"
          + '<td><span class="mono">' + esc(info.process || name) + "</span></td>"
          + '<td class="mono">' + esc(info.pid || "—") + "</td>"
          + "<td>" + badge(info.status) + (info.fresh === false
            ? '<span class="sub">快照过期</span>' : "") + "</td>"
          + '<td class="sub" title="' + esc(source) + '">' + esc(source)
          + (info.trusted === false ? " · 未受信" : "") + "</td>"
          + '<td class="time">' + esc(fmtTime(info.checked_at)) + "</td></tr>";
      }).join("");

    const resources = data.resources || {};
    const disk = resources.disk || {};
    const rows = [
      ["CPU", resources.cpu_availability === "measured"
        ? esc(resources.cpu) : '<span class="sub">' + esc(statusLabel(resources.cpu_availability || "not_measured")) + "</span>"],
      ["RSS", resources.rss_availability === "measured"
        ? esc(fmtBytes(resources.rss_bytes)) : '<span class="sub">' + esc(statusLabel(resources.rss_availability || "not_measured")) + "</span>"],
      ["GPU", resources.gpu_availability === "measured"
        ? esc(resources.gpu) : '<span class="sub">' + esc(statusLabel(resources.gpu_availability || "not_measured")) + "</span>"],
      ["磁盘可用", disk.available_bytes !== undefined
        ? esc(fmtBytes(disk.available_bytes)) : '<span class="sub">不可用</span>'],
      ["磁盘总量", disk.total_bytes !== undefined
        ? esc(fmtBytes(disk.total_bytes)) : '<span class="sub">不可用</span>'],
      ["磁盘路径", esc(shortPath(disk.path || "—")), true],
    ];
    $("health-resources").innerHTML = kvLines(rows);
  }

  // ----------------------------------------------------------- agents
  async function loadAgents() {
    const results = await Promise.allSettled([
      api("/api/agents/observed?limit=200"),
      api("/api/models/usage"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.agents = value(results[0]);
    state.modelUsage = value(results[1]);
    renderAgents();
  }

  function renderAgents() {
    const data = state.agents;
    const usage = state.modelUsage;
    if (data) {
      $("agents-source").textContent = (data.source || "agent_tasks")
        + (data.registry_available === false
          ? " · AgentRegistry 仅在进程内注册，未作为历史事实源" : "");
      const items = Array.isArray(data.items) ? data.items : [];
      $("agent-rows").innerHTML = items.length === 0
        ? emptyRow(8, "暂无观察到的 Agent 记录")
        : items.map((item) => {
          const tasks = Number(item.tasks) || 0;
          const completed = Number(item.completed_tasks) || 0;
          const rate = tasks > 0 ? Math.round(completed / tasks * 100) + "%" : "—";
          return "<tr>"
            + '<td><span class="mono">' + esc(item.agent_id || "—") + "</span></td>"
            + '<td class="sub">' + esc(item.executor_id || "unknown")
            + (item.executor_id ? "" : '<span class="sub">未从进程事件派生</span>') + "</td>"
            + '<td class="sub">' + esc(item.model || "unknown")
            + (item.provider ? " · " + esc(item.provider) : "") + "</td>"
            + '<td class="mono">' + esc(formatNumber(tasks)) + "</td>"
            + '<td class="mono">' + esc(formatNumber(completed)) + "</td>"
            + '<td class="mono">' + esc(formatNumber(item.failed_tasks)) + "</td>"
            + '<td class="mono">' + esc(rate) + "</td>"
            + '<td class="time">' + esc(fmtRelative(item.last_seen_at)) + "</td></tr>";
        }).join("");
      $("model-usage-source").textContent = data.note
        || "observed aggregation only";
    } else {
      $("agents-source").textContent = "Agent 观察接口不可用";
      $("agent-rows").innerHTML = emptyRow(8, "加载失败");
    }
    if (usage) {
      const summary = usage.usage || {};
      const tokens = summary.tokens || {};
      const cost = summary.cost || {};
      const status = summary.status || {};
      const rows = [
        ["模型", usage.model
          ? esc(usage.model) : '<span class="sub">' + esc(statusLabel(usage.model_availability || "unavailable")) + "</span>"],
        ["供应商", usage.provider
          ? esc(usage.provider) : '<span class="sub">' + esc(statusLabel(usage.model_availability || "unavailable")) + "</span>"],
        ["回合数", esc(formatNumber(summary.turns))],
        ["完成 / 失败", esc(formatNumber(status.completed)) + " / " + esc(formatNumber(status.failed))],
        ["输入 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.input)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["输出 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.output)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["缓存读 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.cache_read)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["CLI 上报成本", cost.cli_reported_usd === null || cost.cli_reported_usd === undefined
          ? '<span class="sub">未上报</span>' : esc("$" + Number(cost.cli_reported_usd).toFixed(4))],
        ["供应商计费", cost.provider_billed_usd === null || cost.provider_billed_usd === undefined
          ? '<span class="sub">' + esc(statusLabel(cost.provider_billed_source || "not_queried")) + "</span>"
          : esc("$" + Number(cost.provider_billed_usd).toFixed(4))],
        ["扫描行数", esc(formatNumber(summary.scanned_lines))],
      ];
      $("model-usage").innerHTML = kvLines(rows);
    } else {
      $("model-usage").innerHTML = kvLines([["用量", '<span class="sub">不可用</span>']]);
    }
  }

  // ----------------------------------------------------------- visual
  function renderVisual() {
    const list = state.lists.visual;
    const rows = list.rows || [];
    const stats = list.stats || {};
    const backendNames = stats.by_backend
      ? Object.keys(stats.by_backend).slice(0, 3).join(" · ") : "";
    $("visual-kpis").innerHTML = [
      statusTile("活跃项目", stats.active_projects !== undefined
        ? formatNumber(stats.active_projects) : "—", "good"),
      statusTile("已归档", stats.archived_projects !== undefined
        ? formatNumber(stats.archived_projects) : "—", "info"),
      statusTile("回收站", stats.trashed_projects !== undefined
        ? formatNumber(stats.trashed_projects) : "—",
        stats.trashed_projects > 0 ? "warning" : "neutral"),
      statusTile("项目总数", stats.projects !== undefined
        ? formatNumber(stats.projects) : "—", "info"),
      statusTile("派生项目", stats.with_parent !== undefined
        ? formatNumber(stats.with_parent) : "—", "violet"),
      statusTile("第三方资源项目", stats.third_party_projects !== undefined
        ? formatNumber(stats.third_party_projects) : "—",
        stats.unverified_third_party > 0 ? "warning" : "neutral"),
    ].join("");
    if (stats.projects !== undefined) {
      $("visual-kpis").title = (backendNames ? "backend：" + backendNames : "")
        + " · 生命周期只改索引元数据，不移动或删除作品文件";
    }
    $("visual-notice").innerHTML = sourceNotices({
      available: list.available,
      reason: list.error,
      partial_history: list.partial,
      warnings: list.warnings,
    });
    const emptyText = state.visualLifecycle === "archived"
      ? "没有已归档项目"
      : state.visualLifecycle === "trashed"
        ? "回收站为空"
        : state.visualFilter || state.visualKind
          ? "没有匹配的视觉项目" : "暂无视觉项目";
    $("visual-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(7, list, emptyText)
      : rows.map((item) => {
        const title = item.title || item.artifact_id;
        const kind = item.kind || "—";
        const updated = item.created_at_ms;
        return '<tr class="clickable" data-visual="' + esc(item.artifact_id) + '">'
          + '<td><div class="truncate" title="' + esc(title) + '">' + esc(title) + "</div>"
          + '<div class="sub mono">' + esc(item.artifact_id) + "</div></td>"
          + "<td>" + badge(kind) + '<span class="sub">v' + esc(textOr(item.version, "—")) + "</span></td>"
          + '<td class="mono">' + esc(formatNumber(item.file_count)) + "</td>"
          + '<td class="mono">' + esc(fmtBytes(item.total_bytes)) + "</td>"
          + '<td class="sub">' + esc(textOr(item.source_executor || item.source_model, "unavailable")) + "</td>"
          + '<td class="time">' + esc(updated ? fmtRelative(updated) : "—")
          + (item.last_used_at_ms
            ? '<span class="sub">使用 ' + esc(fmtRelative(item.last_used_at_ms)) + "</span>"
            : '<span class="sub">无使用记录</span>') + "</td>"
          + '<td class="row-open" aria-hidden="true">›</td></tr>';
      }).join("");
    $("visual-pager").innerHTML = serverPagerHtml("visual");
  }

  async function openVisualProject(artifactId) {
    const drawer = {
      type: "visual", id: artifactId, project: null, files: [],
      relations: null, file: null,
    };
    state.drawer = drawer;
    openDrawer("视觉项目", artifactId, artifactId, "wide");
    let detail;
    let files;
    let relations;
    try {
      const results = await Promise.all([
        api("/api/visual-projects/" + encodeURIComponent(artifactId)),
        api("/api/visual-projects/" + encodeURIComponent(artifactId) + "/files"),
        api("/api/visual-projects/" + encodeURIComponent(artifactId) + "/relations"),
      ]);
      detail = results[0];
      files = results[1];
      relations = results[2];
    } catch (error) {
      if (state.drawer === drawer) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：'
          + esc(error.message) + "</div>";
      }
      return;
    }
    if (state.drawer !== drawer) return;
    drawer.project = detail.project || {};
    drawer.files = Array.isArray(files.files) ? files.files : [];
    drawer.relations = relations;
    renderVisualDrawer();
  }

  function renderVisualFileTree(node, filter) {
    let html = "";
    for (const [name, child] of node.dirs) {
      const childHtml = renderVisualFileTree(child, filter);
      if (filter && !childHtml) continue;
      html += "<details open><summary>" + esc(name) + "/</summary>"
        + childHtml + "</details>";
    }
    for (const file of node.files) {
      const path = String(file.path || "");
      if (filter && !path.toLowerCase().includes(filter)) continue;
      const name = path.split("/").pop();
      html += '<div class="file-row"><button type="button" data-visual-file="'
        + esc(path) + '">' + esc(name) + "</button>"
        + '<span class="sub mono">' + esc(fmtBytes(file.bytes)) + "</span>"
        + '<span class="sub mono">' + esc(shortId(file.sha256)) + "</span></div>";
    }
    return html;
  }

  function renderVisualDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "visual") return;
    const project = drawer.project || {};
    $("drawer-title").textContent = project.title || project.artifact_id || drawer.id;
    $("drawer-sub").textContent = (project.kind || "视觉项目") + " · " + drawer.id;
    const relations = drawer.relations || {};
    const derived = Array.isArray(relations.derived) ? relations.derived : [];
    const rows = [
      ["artifact_id", esc(project.artifact_id), true],
      ["版本", esc(textOr(project.version, "—"))],
      ["类型 / backend", esc(textOr(project.kind, "—")) + " · " + esc(textOr(project.backend, "—"))],
      ["生命周期", badge(project.lifecycle_state || "active")
        + '<span class="sub">只改索引元数据，不移动或删除文件</span>'],
      ["标题", esc(textOr(project.title, "—"))],
      ["摘要", esc(textOr(project.summary, "未记录"))],
      ["描述", esc(textOr(project.description, "未记录"))],
      ["技术", esc(textOr(project.technology, "未记录"))],
      ["来源模型", esc(textOr(project.source_model, "unavailable"))],
      ["来源执行器", esc(textOr(project.source_executor, "unavailable"))],
      ["会话归属", '<span class="sub">unavailable（派生索引不记录作品归属）</span>'],
      ["回合归属", '<span class="sub">unavailable（派生索引不记录作品归属）</span>'],
      ["创建", esc(fmtTime(project.created_at_ms))],
      ["最近使用", project.last_used_at_ms
        ? esc(fmtTime(project.last_used_at_ms)) : '<span class="sub">无使用记录</span>'],
      ["文件", esc(formatNumber(project.file_count)) + " · " + esc(fmtBytes(project.total_bytes))],
      ["内容哈希", '<span class="mono">' + esc(textOr(project.content_hash, "—")) + "</span>"],
      ["元数据 schema", esc(textOr(project.metadata_schema, "—"))],
      ["许可证", badge(project.license_status || "unknown")
        + (project.license_summary ? '<span class="sub">' + esc(project.license_summary) + "</span>" : "")],
      ["视觉提示词", esc(textOr(project.visual_prompt_version, "unavailable"))
        + (project.visual_prompt_hash
          ? '<span class="sub mono">' + esc(shortId(project.visual_prompt_hash)) + "</span>" : "")],
      ["父项目", esc(textOr(project.parent_artifact_id, "—"))
        + (project.parent_version ? " · v" + esc(project.parent_version) : "")],
      ["领域标签", (Array.isArray(project.domain_tags) && project.domain_tags.length
        ? project.domain_tags.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : '<span class="sub">无</span>')],
      ["关键词", (Array.isArray(project.keywords) && project.keywords.length
        ? project.keywords.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : '<span class="sub">无</span>')],
      ["第三方资源", esc(textOr(project.third_party_count, "0")) + " 项"
        + (Array.isArray(project.third_party_assets) && project.third_party_assets.length
          ? '<span class="sub">' + esc(project.third_party_assets.join("、")) + "</span>" : "")],
      ["派生关系", derived.length
        ? derived.map((child) => '<span class="tag mono">' + esc(child) + "</span>").join("")
        : '<span class="sub">无已记录的子项目</span>'],
    ];
    let html = '<h3>概览</h3><div class="kv-grid">' + kvLines(rows) + "</div>";
    html += '<h3>文件 · ' + drawer.files.length + "</h3>";
    html += drawer.files.length === 0
      ? '<div class="empty-inline">索引未记录文件</div>'
      : '<input class="input" id="visual-file-filter" type="search" '
        + 'placeholder="按路径筛选文件" style="width:100%">'
        + '<div class="file-tree" id="visual-file-tree">'
        + renderVisualFileTree(buildAssetTree(drawer.files), "")
        + "</div>";
    html += '<h3>文件内容</h3><div id="visual-file-content">'
      + '<div class="empty-inline">选择上方文件，经 Daemon IPC 按需读取（上限 4 MiB）。</div></div>';
    const lifecycleState = project.lifecycle_state || "active";
    let lifecycleActions = "";
    if (lifecycleState === "active") {
      lifecycleActions += '<button class="btn" type="button" data-visual-lifecycle="archive">归档</button>'
        + '<button class="btn" type="button" data-visual-lifecycle="trash">移入回收站</button>';
    } else if (lifecycleState === "archived") {
      lifecycleActions += '<button class="btn" type="button" data-visual-lifecycle="restore">恢复为活跃</button>'
        + '<button class="btn" type="button" data-visual-lifecycle="trash">移入回收站</button>';
    } else if (lifecycleState === "trashed") {
      lifecycleActions += '<button class="btn" type="button" data-visual-lifecycle="restore_from_trash">从回收站还原</button>';
    }
    html += '<h3>生命周期</h3>'
      + '<div class="notice">归档与回收站只改变索引元数据，作品文件仍保留在产物目录；'
      + "Console 不提供永久删除。重建索引不会清除生命周期状态。</div>"
      + '<div class="row-actions" style="margin-top:8px">'
      + (lifecycleActions || '<span class="sub">当前状态没有可用操作</span>')
      + "</div>";
    html += '<h3>操作</h3><div class="notice">在桌面端展示需要 Console→Daemon→Desktop 的类型化 show IPC；'
      + "该协议尚未实现，因此这里不提供可用按钮。</div>"
      + '<div class="row-actions" style="margin-top:8px">'
      + '<button class="btn" type="button" disabled title="缺少类型化 show IPC">在桌面端展示（未提供）</button>'
      + "</div>";
    html += '<h3>派生任务</h3>'
      + '<div class="notice">复用 POST /api/assistant/turn 创建正常大脑回合，不直接写 manifest；'
      + "新作品由 Agent 走正常 display_publish 路径生成。</div>"
      + '<textarea class="input" id="visual-derive-request" rows="3" '
      + 'placeholder="描述要基于该项目派生的新版本要求" style="width:100%;margin-top:8px"></textarea>'
      + '<div class="row-actions" style="margin-top:8px">'
      + '<button class="btn" type="button" data-visual-derive>创建派生任务</button></div>';
    $("drawer-body").innerHTML = html;
  }

  function fileExtension(path) {
    const name = String(path || "").split("/").pop() || "";
    const dot = name.lastIndexOf(".");
    return dot >= 0 ? name.slice(dot + 1).toLowerCase() : "";
  }

  function fileKind(path, mime) {
    const ext = fileExtension(path);
    const type = String(mime || "").toLowerCase();
    if (["png", "jpg", "jpeg", "gif", "webp", "avif", "bmp"].includes(ext)
      || /^image\/(png|jpeg|gif|webp|avif|bmp)$/.test(type)) return "image";
    if (ext === "json" || type.includes("json")) return "json";
    if (["md", "markdown"].includes(ext)) return "markdown";
    if (type.startsWith("text/")
      || ["js", "mjs", "ts", "tsx", "jsx", "css", "html", "htm", "py", "cpp",
        "cc", "c", "h", "hpp", "txt", "yml", "yaml", "toml", "sh", "xml",
        "svg", "glsl", "frag", "vert"].includes(ext)) return "text";
    return "binary";
  }

  function renderFileContent(data, path) {
    const kind = fileKind(path, data.mime);
    const encoding = data.encoding || "utf-8";
    if (encoding === "base64") {
      const mime = data.mime || "application/octet-stream";
      if (kind === "image" && data.content) {
        const url = "data:" + mime + ";base64," + data.content;
        return '<div class="file-preview"><img alt="' + esc(path)
          + '" src="' + esc(url) + '"></div>'
          + '<div class="row-actions" style="margin-top:8px">'
          + '<a class="btn" download="' + esc(String(path).split("/").pop())
          + '" href="' + esc(url) + '">下载文件</a></div>';
      }
      if (mime.startsWith("audio/") && data.content) {
        return '<audio controls preload="metadata" style="width:100%" src="data:'
          + esc(mime) + ";base64," + esc(data.content) + '"></audio>';
      }
      if (mime.startsWith("video/") && data.content) {
        return '<video controls preload="metadata" style="max-width:100%;max-height:56vh;background:#111" src="data:'
          + esc(mime) + ";base64," + esc(data.content) + '"></video>';
      }
      return '<div class="empty-inline">该二进制格式不在此渲染（'
        + esc(mime) + "）。</div>";
    }
    const content = data.content || "";
    if (kind === "image") {
      // A text-encoded image is unusual; show its source rather than guessing.
      return '<pre class="payload tall">' + esc(content) + "</pre>";
    }
    if (kind === "json") {
      let pretty = content;
      try { pretty = JSON.stringify(JSON.parse(content), null, 2); }
      catch (_) { /* malformed JSON is shown verbatim */ }
      return '<pre class="payload tall">' + esc(pretty) + "</pre>";
    }
    if (kind === "markdown") {
      return '<div class="markdown">' + renderMarkdownSafe(content) + "</div>"
        + '<details class="raw-details"><summary>查看原始 Markdown</summary>'
        + '<pre class="payload tall">' + esc(content) + "</pre></details>";
    }
    return '<pre class="payload tall">' + esc(content) + "</pre>";
  }

  async function loadVisualFile(path) {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "visual") return;
    const target = $("visual-file-content");
    if (target) target.innerHTML = '<div class="empty-inline">读取中</div>';
    try {
      const data = await api("/api/visual-projects/" + encodeURIComponent(drawer.id)
        + "/files/content?path=" + encodeURIComponent(path), 20000);
      if (state.drawer !== drawer) return;
      const holder = $("visual-file-content");
      if (!holder) return;
      const meta = '<div class="sub mono" style="margin-bottom:6px">'
        + esc(data.path || path) + " · " + esc(data.mime || "unknown") + " · "
        + esc(fmtBytes(data.bytes)) + " · " + esc(data.encoding || "utf-8") + "</div>";
      if (data.ok === false) {
        holder.innerHTML = noticeBox("error", esc(data.error || "读取失败")
          + (data.error_code ? ' <span class="mono">' + esc(data.error_code) + "</span>" : ""));
      } else {
        holder.innerHTML = meta + renderFileContent(data, path);
      }
    } catch (error) {
      if (state.drawer === drawer && $("visual-file-content")) {
        $("visual-file-content").innerHTML = noticeBox("error", "读取失败：" + esc(error.message));
      }
    }
  }

  function visualDeriveText() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "visual") return "";
    const project = drawer.project || {};
    const request = ($("visual-derive-request") && $("visual-derive-request").value || "").trim();
    return "基于视觉作品「" + (project.title || drawer.id) + "」"
      + "（artifact_id: " + drawer.id + "，version: " + textOr(project.version, "unknown")
      + "，摘要: " + textOr(project.summary || project.description, "无") + "）"
      + "创建一个派生版本。要求：" + (request || "在保持原有可用性的前提下改进视觉表达。")
      + " 请走正常 display_publish 路径发布新作品，并记录 parent_artifact_id。";
  }

  async function deriveVisualProject(button) {
    const utterance = visualDeriveText();
    if (!utterance) return;
    if (button) button.disabled = true;
    try {
      const data = await postControl("/api/assistant/turn", { utterance }, 30000);
      toast("已创建派生任务：" + shortId(data.task_id || data.job_id));
      closeDrawer();
      await loadServerList("visual", { reset: true });
      await refreshHeaderOverview();
    } catch (error) {
      toast("派生任务失败：" + error.message, true);
      if (button) button.disabled = false;
    }
  }

  async function reindexVisualProjects() {
    const button = $("visual-reindex");
    button.disabled = true;
    const original = button.textContent;
    button.textContent = "重建中…";
    try {
      await postControl("/api/visual-projects/reindex", {}, 45000);
      toast("索引重建完成");
      await loadServerList("visual", { reset: true });
    } catch (error) {
      toast("索引重建失败：" + error.message, true);
    } finally {
      button.disabled = false;
      button.textContent = original;
    }
  }

  function operationId() {
    // crypto.randomUUID is available on the loopback page; the fallback keeps
    // older embedded browsers working without inventing a non-unique id.
    if (window.crypto && typeof window.crypto.randomUUID === "function") {
      return window.crypto.randomUUID();
    }
    return Date.now().toString(36) + "-" + Math.random().toString(36).slice(2);
  }

  async function visualLifecycleAction(action, button) {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "visual") return;
    const project = drawer.project || {};
    const expected = project.lifecycle_state || "active";
    const labels = {
      archive: "归档", restore: "恢复为活跃", trash: "移入回收站",
      restore_from_trash: "从回收站还原",
    };
    if (button) {
      button.disabled = true;
      button.textContent = "处理中…";
    }
    try {
      const data = await postControl(
        "/api/visual-projects/" + encodeURIComponent(drawer.id) + "/lifecycle",
        {
          action,
          idempotency_key: operationId(),
          operation_id: operationId(),
          expected_state: expected,
        }, 20000);
      const result = data && data.result ? data.result : {};
      toast("已" + (labels[action] || action) + "："
        + (result.state || expected));
      await loadServerList("visual", { reset: true });
      await openVisualProject(drawer.id);
    } catch (error) {
      toast("生命周期操作失败：" + error.message, true);
      if (button) {
        button.disabled = false;
        button.textContent = labels[action] || "重试";
      }
    }
  }

  // -------------------------------------------------------- knowledge
  async function loadKnowledge() {
    state.knowledge = await api("/api/knowledge/visual");
    renderKnowledge();
  }

  function knowledgeMatches(card) {
    const query = state.knowledgeFilter.trim().toLowerCase();
    if (state.knowledgeType && card.type !== state.knowledgeType) return false;
    if (!query) return true;
    const haystack = [card.card_id, card.title, card.summary, card.path]
      .filter(Boolean).join(" ").toLowerCase();
    return haystack.indexOf(query) >= 0;
  }

  function renderKnowledge() {
    const data = state.knowledge;
    if (!data) return;
    $("knowledge-notice").innerHTML = sourceNotices(data);
    const cards = Array.isArray(data.items) ? data.items : [];
    const visible = cards.filter(knowledgeMatches);
    $("knowledge-source").textContent = (data.root || "knowledge/visual/cards")
      + " · " + visible.length + " / " + cards.length + " 张";
    $("knowledge-cards").innerHTML = visible.length === 0
      ? '<div class="empty">没有匹配的知识卡</div>'
      : visible.map((card) => {
        const scope = Array.isArray(card.scope) && card.scope.length
          ? card.scope.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("")
          : "";
        const tags = Array.isArray(card.tags) && card.tags.length
          ? card.tags.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : "";
        return '<article class="mini-card clickable" data-knowledge="' + esc(card.card_id) + '">'
          + '<div class="meta">' + badge(card.type) + " · " + esc(textOr(card.status, "draft"))
          + " · " + esc(textOr(card.updated, "未注明"))
          + (card.editable
            ? ' · <span class="tag">用户</span>'
            : ' · <span class="sub">内置</span>') + "</div>"
          + "<h3>" + esc(card.title || card.card_id) + "</h3>"
          + '<div class="mono meta">' + esc(card.card_id) + "</div>"
          + '<div class="summary">' + esc(textOr(card.summary, "无摘要")) + "</div>"
          + '<div class="tags">' + scope + tags + "</div></article>";
      }).join("");
    const archived = Array.isArray(data.archived_items) ? data.archived_items : [];
    $("knowledge-archived-count").textContent = archived.length + " 张";
    $("knowledge-archived").innerHTML = archived.length === 0
      ? '<div class="empty-inline">没有归档的知识卡</div>'
      : archived.map((card) =>
        '<div class="agent-mini-row"><span class="agent-mini-name" title="'
        + esc(card.card_id) + '">' + esc(card.title || card.card_id) + "</span>"
        + '<button class="btn small" type="button" data-knowledge-restore="'
        + esc(card.card_id) + '">恢复</button></div>').join("");
    const invalid = Array.isArray(data.invalid_items) ? data.invalid_items : [];
    $("knowledge-invalid-count").textContent = invalid.length + " 张";
    $("knowledge-invalid-rows").innerHTML = invalid.length === 0
      ? emptyRow(3, "没有无效元数据")
      : invalid.map((item) =>
        '<tr><td class="mono truncate" title="' + esc(item.path) + '">' + esc(item.path) + "</td>"
        + '<td><span class="sub">' + esc(item.reason) + "</span></td>"
        + '<td class="mono">' + esc(fmtBytes(item.bytes)) + "</td></tr>").join("");
  }

  async function openKnowledgeCard(cardId) {
    const drawer = { type: "knowledge", id: cardId, card: null };
    state.drawer = drawer;
    openDrawer("知识卡", cardId, cardId, "wide");
    try {
      drawer.card = await api("/api/knowledge/visual/" + encodeURIComponent(cardId));
    } catch (error) {
      if (state.drawer === drawer) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：'
          + esc(error.message) + "</div>";
      }
      return;
    }
    if (state.drawer !== drawer) return;
    renderKnowledgeDrawer();
  }

  function renderKnowledgeDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "knowledge") return;
    const card = drawer.card || {};
    $("drawer-title").textContent = card.title || drawer.id;
    $("drawer-sub").textContent = (card.metadata_status === "ok" ? "知识卡" : "无效元数据")
      + " · " + drawer.id;
    const sources = Array.isArray(card.sources) && card.sources.length
      ? card.sources.map((source) => '<div class="mono sub">' + esc(
        typeof source === "string" ? source : JSON.stringify(source)) + "</div>").join("")
      : '<span class="sub">无</span>';
    const license = card.license || {};
    const rows = [
      ["card_id", esc(card.card_id), true],
      ["类型", badge(card.type)],
      ["状态", esc(textOr(card.status, "—"))],
      ["版本", esc(textOr(card.version, "—"))],
      ["更新", esc(textOr(card.updated, "—"))],
      ["适用范围", (Array.isArray(card.scope) && card.scope.length
        ? card.scope.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : '<span class="sub">未声明</span>')],
      ["何时使用", esc(textOr(card.when, "未声明"))],
      ["摘要", esc(textOr(card.summary, "无"))],
      ["章节", (Array.isArray(card.sections) && card.sections.length
        ? card.sections.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : '<span class="sub">无</span>')],
      ["路径", esc(textOr(card.path, "—")), true],
      ["大小", esc(fmtBytes(card.bytes))],
      ["来源", sources],
      ["许可", esc(textOr(license.derivative, "未声明")) + " · 资源 "
        + esc(textOr(license.assets, "未声明"))
        + (license.notes ? '<span class="sub">' + esc(license.notes) + "</span>" : "")],
      ["审阅", esc(textOr(card.reviewed_by, "未记录"))],
      ["相关", (Array.isArray(card.related) && card.related.length
        ? card.related.map((tag) => '<span class="tag">' + esc(tag) + "</span>").join("") : '<span class="sub">无</span>')],
    ];
    let html = '<div class="kv-grid">' + kvLines(rows) + "</div>";
    const actions = card.editable
      ? '<div class="assistant-actions">'
        + '<button class="btn primary" type="button" data-knowledge-edit="'
        + esc(drawer.id) + '">编辑</button>'
        + '<button class="btn danger" type="button" data-knowledge-archive="'
        + esc(drawer.id) + '">归档</button>'
        + '<span class="pager-total" id="knowledge-save-state"></span></div>'
      : '<div class="assistant-actions"><span class="sub">内置知识卡只读；'
        + "需要改动请新建一张用户知识卡。</span></div>";
    html += actions;
    html += "<h3>正文</h3>"
      + (card.content_truncated
        ? noticeBox("warn", "正文超过 256 KiB，已截断。") : "")
      + '<div class="markdown">'
      + renderMarkdownSafe(stripFrontmatter(card.content || ""))
      + "</div>"
      + '<details class="raw-details"><summary>查看原始 Markdown</summary>'
      + '<pre class="payload tall">' + esc(card.content || "")
      + "</pre></details>";
    const versions = card.versions && Array.isArray(card.versions.items)
      ? card.versions.items : [];
    if (card.editable && versions.length > 0) {
      html += '<h3>历史版本</h3><div class="agent-mini">'
        + versions.map((version) =>
          '<div class="agent-mini-row"><span class="agent-mini-name">r'
          + esc(version.revision) + " · " + esc(fmtRelative(version.modified_ms))
          + "</span>"
          + (Number(version.revision) === Number(card.revision)
            ? '<span class="sub">当前</span>'
            : '<button class="btn small" type="button" data-knowledge-version="'
              + esc(drawer.id) + '" data-revision="' + esc(version.revision)
              + '">恢复此版本</button>')
          + "</div>").join("")
        + "</div>";
    }
    $("drawer-body").innerHTML = html;
  }

  async function openKnowledgeEditor(cardId) {
    const isNew = !cardId;
    const drawer = { type: "knowledge-edit", id: cardId || "", card: null, isNew };
    state.drawer = drawer;
    openDrawer(isNew ? "新建知识卡" : "编辑知识卡",
      isNew ? "用户知识卡 · 写入运行时目录" : cardId, isNew ? "" : cardId, "wide");
    if (!isNew) {
      try {
        drawer.card = await api("/api/knowledge/visual/"
          + encodeURIComponent(cardId));
      } catch (error) {
        if (state.drawer === drawer) {
          $("drawer-body").innerHTML = '<div class="empty">加载失败：'
            + esc(error.message) + "</div>";
        }
        return;
      }
    }
    if (state.drawer !== drawer) return;
    renderKnowledgeEditor();
  }

  function renderKnowledgeEditor() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "knowledge-edit") return;
    const card = drawer.card || {};
    const scope = Array.isArray(card.scope) ? card.scope.join(", ") : "";
    const type = textOr(card.type, "domain");
    const body = drawer.isNew
      ? "## 先判断\n\n\n\n## 视觉决策\n\n"
      : textOr(card.body, stripFrontmatter(card.content || ""));
    $("drawer-body").innerHTML =
      '<div class="form-grid">'
      + '<label class="field wide"><span>卡片 ID</span>'
      + '<input class="input" id="kc-id" value="' + esc(drawer.id)
      + '" ' + (drawer.isNew ? "" : "readonly")
      + ' placeholder="小写字母、数字、- _ ." autocomplete="off"></label>'
      + '<label class="field"><span>标题</span>'
      + '<input class="input" id="kc-title" value="' + esc(textOr(card.title, ""))
      + '" maxlength="200"></label>'
      + '<label class="field"><span>类型</span><select class="input" id="kc-type">'
      + ["principle", "case", "technique", "domain"].map((value) =>
        '<option value="' + value + '"' + (value === type ? " selected" : "")
        + ">" + value + "</option>").join("")
      + "</select></label>"
      + '<label class="field"><span>适用范围（逗号分隔）</span>'
      + '<input class="input" id="kc-scope" value="' + esc(scope)
      + '" placeholder="2d, 3d"></label>'
      + '<label class="field"><span>摘要</span>'
      + '<input class="input" id="kc-summary" value="' + esc(textOr(card.summary, ""))
      + '" maxlength="500"></label>'
      + '<label class="field wide"><span>正文（Markdown）</span>'
      + '<textarea class="input" id="kc-body" rows="18">' + esc(body)
      + "</textarea></label></div>"
      + '<div class="assistant-actions">'
      + '<button class="btn primary" id="kc-save" type="button">保存</button>'
      + '<button class="btn" id="kc-preview" type="button">预览</button>'
      + '<span class="pager-total" id="kc-state">'
      + (drawer.isNew ? "新建 · 保存后版本为 r1"
        : "当前版本 r" + esc(textOr(card.revision, "1"))) + "</span></div>"
      + '<div class="markdown" id="kc-preview-body"></div>';
    const preview = $("kc-preview");
    if (preview) {
      preview.addEventListener("click", () => {
        $("kc-preview-body").innerHTML =
          renderMarkdownSafe($("kc-body").value || "");
      });
    }
    const save = $("kc-save");
    if (save) save.addEventListener("click", saveKnowledgeCard);
  }

  async function saveKnowledgeCard() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "knowledge-edit") return;
    const id = ($("kc-id").value || "").trim();
    const title = ($("kc-title").value || "").trim();
    const body = $("kc-body").value || "";
    if (!id || !title) {
      toast("卡片 ID 和标题不能为空", true);
      return;
    }
    if (!/^[a-z0-9][a-z0-9._-]{0,63}$/.test(id)) {
      toast("卡片 ID 只能使用小写字母、数字、- _ .", true);
      return;
    }
    const payload = {
      title,
      type: $("kc-type").value,
      scope: ($("kc-scope").value || "").split(",")
        .map((entry) => entry.trim()).filter(Boolean).slice(0, 12),
      summary: ($("kc-summary").value || "").trim(),
      body,
    };
    const button = $("kc-save");
    button.disabled = true;
    $("kc-state").textContent = "保存中…";
    try {
      let result;
      if (drawer.isNew) {
        result = await postControl("/api/knowledge/cards/" + encodeURIComponent(id),
          payload);
      } else {
        payload.expected_version = String(drawer.card.revision || "1");
        result = await postControl("/api/knowledge/cards/" + encodeURIComponent(id)
          + "/update", payload);
      }
      drawer.card = result;
      drawer.id = result.card_id || id;
      drawer.isNew = false;
      await loadKnowledge();
      toast("知识卡已保存");
      renderKnowledgeEditor();
    } catch (error) {
      $("kc-state").textContent = "保存失败";
      toast(error.message, true);
    } finally {
      button.disabled = false;
    }
  }

  async function archiveKnowledgeCard(cardId) {
    if (!window.confirm("归档知识卡 " + cardId + "？归档后仍在运行时目录，可恢复。")) {
      return;
    }
    try {
      await postControl("/api/knowledge/cards/" + encodeURIComponent(cardId)
        + "/archive", {});
      closeDrawer();
      await loadKnowledge();
      toast("知识卡已归档");
    } catch (error) {
      toast(error.message, true);
    }
  }

  async function restoreKnowledgeCard(cardId) {
    try {
      await postControl("/api/knowledge/cards/" + encodeURIComponent(cardId)
        + "/restore", {});
      await loadKnowledge();
      toast("知识卡已恢复");
    } catch (error) {
      toast(error.message, true);
    }
  }

  async function restoreKnowledgeVersion(cardId, revision) {
    try {
      const card = await postControl("/api/knowledge/cards/"
        + encodeURIComponent(cardId) + "/versions/" + encodeURIComponent(revision)
        + "/restore", {});
      state.drawer.card = card;
      await loadKnowledge();
      renderKnowledgeDrawer();
      toast("已恢复到 r" + revision);
    } catch (error) {
      toast(error.message, true);
    }
  }

  // ---------------------------------------------------------- display
  async function loadDisplay() {
    const results = await Promise.allSettled([
      api("/api/display/runtime"),
      api("/api/display/events?limit=50"),
      api("/api/display/cycles"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.display = value(results[0]);
    state.displayEvents = value(results[1]);
    state.displayCycles = value(results[2]);
    renderDisplay();
  }

  function renderDisplay() {
    const runtime = state.display;
    const events = state.displayEvents;
    const cycles = state.displayCycles;
    const current = (runtime && runtime.current) || {};
    $("display-kpis").innerHTML = [
      statusTile("当前状态", current.state ? statusLabel(current.state) : "不可用", current.state || "unavailable"),
      statusTile("首帧证据", current.first_frame_proven ? "已证实" : (current.real_first_frame ? "存疑" : "未证实"),
        current.first_frame_proven ? "healthy" : "warning"),
      statusTile("显示实例", runtime && runtime.instances_availability === "unavailable"
        ? "unavailable" : formatNumber((runtime && runtime.instances || []).length),
        runtime && runtime.instances_availability === "unavailable" ? "neutral" : "info"),
      statusTile("显示周期", cycles ? formatNumber(cycles.count) : "—", "info"),
    ].join("");
    const notices = [];
    if (!runtime) notices.push(noticeBox("error", "Display Runtime 接口不可用。"));
    $("display-notice").innerHTML = notices.join("");
    $("display-source").textContent = (runtime && runtime.source) || "display-status.jsonl";
    const currentRows = [
      ["实例", esc(textOr(current.instance_id, "—")), true],
      ["角色", esc(textOr(current.instance_role, "—"))],
      ["artifact", esc(textOr(current.artifact_id, "—")), true],
      ["版本", esc(textOr(current.artifact_version, "—"))],
      ["backend", esc(textOr(current.backend, "—"))],
      ["状态", current.state ? badge(current.state) : '<span class="sub">不可用</span>'],
      ["可见", current.visible === undefined ? '<span class="sub">不可用</span>'
        : esc(current.visible ? "是" : "否")],
      ["首帧", current.first_frame_proven
        ? esc(textOr(current.first_frame_ms, "—")) + " ms · "
          + esc(textOr(current.first_frame_source, "—"))
        : '<span class="sub">未证实</span>'],
      ["首帧证据", esc(textOr(current.first_frame_evidence, "unavailable"))],
      ["content_verified", current.content_verified === undefined ? '<span class="sub">不可用</span>'
        : esc(current.content_verified ? "是" : "否")],
      ["帧率", Number(current.fps) > 0 ? esc(current.fps + " fps") : '<span class="sub">未测量</span>'],
      ["帧延迟 p50 / p95", Number(current.frame_p50_ms) > 0 || Number(current.frame_p95_ms) > 0
        ? esc(current.frame_p50_ms + " / " + current.frame_p95_ms + " ms")
        : '<span class="sub">未测量</span>'],
      ["切换依据", esc(textOr(current.switch_basis, "unavailable"))],
      ["任务", esc(textOr(current.task_id, "—")), true],
      ["会话", esc(textOr(current.session_id, "—")), true],
      ["观察时间", esc(fmtTime(runtime && runtime.current_observed_at_ms))],
    ];
    $("display-current").innerHTML = kvLines(currentRows);
    const items = events && Array.isArray(events.items) ? events.items : [];
    $("display-event-rows").innerHTML = items.length === 0
      ? emptyRow(4, "暂无生命周期事件")
      : items.map((event) =>
        '<tr><td class="time">' + esc(fmtTime(Number(event.ts) * 1000)) + "</td>"
        + "<td>" + badge(event.state) + "</td>"
        + '<td class="mono">' + esc(event.instance_id || "—") + "</td>"
        + '<td class="sub truncate" title="' + esc(event.artifact_id || "") + '">'
        + esc(event.artifact_id || "—") + " · v" + esc(textOr(event.artifact_version, "—"))
        + (event.first_frame_proven ? "" : " · 首帧未证实") + "</td></tr>").join("");
    const cycleItems = cycles && Array.isArray(cycles.items) ? cycles.items : [];
    $("display-cycles-source").textContent = cycles
      ? "derived_from " + (cycles.derived_from || "display-status.jsonl") : "不可用";
    $("display-cycle-rows").innerHTML = cycleItems.length === 0
      ? emptyRow(5, "暂无显示周期")
      : cycleItems.map((cycle) =>
        '<tr><td class="time">' + esc(fmtTime(cycle.first_seen_ms))
        + '<span class="sub">→ ' + esc(fmtTime(cycle.last_seen_ms)) + "</span></td>"
        + '<td class="truncate" title="' + esc(cycle.artifact_id || "") + '">'
        + esc(cycle.artifact_id || "—") + " · " + esc(textOr(cycle.backend, "—")) + "</td>"
        + '<td class="mono">' + esc(formatNumber(cycle.events)) + "</td>"
        + '<td class="mono">' + esc(textOr(cycle.instance_id, "—")) + "</td>"
        + "<td>" + badge(cycle.last_state) + "</td></tr>").join("");
  }

  // ---------------------------------------------------------- prompts
  async function loadPrompts() {
    try {
      state.prompts = await api("/api/prompts/visual");
    } catch (error) {
      state.prompts = null;
      const holder = $("prompt-notice");
      if (holder) {
        holder.innerHTML = '<div class="notice error">加载失败：'
          + esc(error.message) + "</div>";
      }
    }
    renderPrompts();
  }

  function renderPrompts() {
    const prompts = state.prompts;
    if (!prompts) {
      $("prompt-source").textContent = "—";
      $("prompt-doc").innerHTML = '<div class="empty">提示词信息不可用</div>';
      return;
    }
    $("prompt-source").textContent = prompts.source || "prompts/visual";
    const versions = Array.isArray(prompts.versions) ? prompts.versions : [];
    let html = kvDl([
      ["来源", esc(prompts.source || "prompts/visual")],
      ["文档", esc(prompts.documentation || "—")],
      ["可编辑", esc(prompts.editable ? "是" : "否")],
      ["使用口径", esc(statusLabel(prompts.usage || "reported"))],
    ]);
    html += versions.length === 0
      ? '<div class="empty-inline">没有记录到提示词版本</div>'
      : '<div class="table-wrap nested"><table><thead><tr><th>版本</th>'
        + '<th class="nowrap">回合</th><th>sha256</th></tr></thead><tbody>'
        + versions.map((version) =>
          '<tr><td class="mono">' + esc(version.version) + "</td>"
          + '<td class="mono">' + esc(formatNumber(version.turns)) + "</td>"
          + '<td class="mono sub">' + esc(version.sha256) + "</td></tr>").join("")
        + "</tbody></table></div>";
    html += '<div class="notice">提示词正文当前只读展示；编辑需要先确定权威源，'
      + "本页不提供保存入口。</div>";
    $("prompt-doc").innerHTML = html;
  }

  // ---------------------------------------------------------- metrics
  async function loadMetrics() {
    const results = await Promise.allSettled([
      api("/api/metrics/summary"),
      api("/api/metrics/benchmarks"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.metricSummary = value(results[0]);
    state.benchmarks = value(results[1]);
    await loadServerList("metrics", { reset: false });
  }

  function renderMetricsSummary() {
    const summary = state.metricSummary;
    const benchmarks = state.benchmarks;
    const cost = (summary && summary.cost) || {};
    const tokens = (summary && summary.tokens) || {};
    const status = (summary && summary.status) || {};
    const turns = summary ? Number(summary.turns) || 0 : 0;
    const completed = Number(status.completed) || 0;
    const rate = turns > 0 ? Math.round(completed / turns * 100) + "%" : "—";
    $("metrics-kpis").innerHTML = [
      statusTile("回合总数", summary ? formatNumber(turns) : "—", "info"),
      statusTile("完成率", rate, completed === turns && turns > 0 ? "healthy" : "warning"),
      statusTile("CLI 上报成本", cost.cli_reported_usd === null
        || cost.cli_reported_usd === undefined ? "未上报"
        : "$" + Number(cost.cli_reported_usd).toFixed(2), "info"),
      statusTile("Token 口径", statusLabel(tokens.availability || "unavailable"),
        tokens.availability === "measured" ? "healthy" : "neutral"),
    ].join("");
    const notices = [];
    if (!summary) notices.push(noticeBox("error", "回合指标汇总不可用。"));
    $("metrics-notice").innerHTML = notices.join("");
    if (summary) {
      $("metrics-source").textContent = (summary.source || "turn-metrics.jsonl")
        + " · 扫描 " + formatNumber(summary.scanned_lines) + " 行";
      const rows = [
        ["回合", esc(formatNumber(summary.turns))],
        ["完成", esc(formatNumber(status.completed))],
        ["失败", esc(formatNumber(status.failed))],
        ["输入 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.input)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["输出 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.output)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["缓存读 Token", tokens.availability === "measured"
          ? esc(formatNumber(tokens.cache_read)) : '<span class="sub">' + esc(statusLabel(tokens.availability || "unavailable")) + "</span>"],
        ["成本来源", esc(statusLabel(cost.provider_billed_source || "not_queried"))],
        ["CLI 上报", cost.cli_reported_usd === null || cost.cli_reported_usd === undefined
          ? '<span class="sub">未上报</span>' : esc("$" + Number(cost.cli_reported_usd).toFixed(4))],
        ["供应商计费", cost.provider_billed_usd === null || cost.provider_billed_usd === undefined
          ? '<span class="sub">未查询</span>' : esc("$" + Number(cost.provider_billed_usd).toFixed(4))],
        ["扫描行数", esc(formatNumber(summary.scanned_lines))],
        ["不可解析行", esc(formatNumber(summary.invalid_or_truncated_lines))],
      ];
      $("metrics-summary").innerHTML = kvDl(rows);
    } else {
      $("metrics-summary").innerHTML = '<div class="empty">不可用</div>';
    }
    if (benchmarks) {
      $("benchmark-source").textContent = benchmarks.schema || "—";
      const tasks = Array.isArray(benchmarks.tasks) ? benchmarks.tasks : [];
      const runs = Array.isArray(benchmarks.runs) ? benchmarks.runs : [];
      let html = '<div class="kv-grid">' + kvLines([
        ["schema", esc(benchmarks.schema || "—")],
        ["任务", esc(formatNumber(tasks.length))],
        ["运行结果", benchmarks.results_available
          ? esc(formatNumber(runs.length)) : '<span class="sub">未记录运行结果</span>'],
      ]) + "</div>";
      html += '<div class="table-wrap nested"><table><thead><tr>'
        + '<th class="nowrap">类别</th><th>任务</th><th>关注点</th></tr></thead><tbody>'
        + tasks.slice(0, 20).map((task) =>
          '<tr><td class="nowrap">' + esc(task.category || "—") + "</td>"
          + '<td class="mono">' + esc(task.id || "—") + "</td>"
          + '<td class="sub">' + esc(task.focus || "—") + "</td></tr>").join("")
        + "</tbody></table></div>";
      $("metric-benchmarks").innerHTML = html;
    } else {
      $("metric-benchmarks").innerHTML = '<div class="empty">不可用</div>';
    }
  }

  function renderMetrics() {
    renderMetricsSummary();
    const list = state.lists.metrics;
    const rows = list.rows || [];
    $("metric-turn-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(7, list, state.metricsFilter
        ? "没有匹配的回合" : "暂无回合指标")
      : rows.map((turn) =>
        '<tr><td class="time">' + esc(fmtTime(turn.timestamp_ms)) + "</td>"
        + '<td><div class="mono truncate" title="' + esc(turn.turn_id) + '">'
        + esc(shortId(turn.turn_id)) + "</div>"
        + '<div class="sub">' + esc(turn.schema || "") + "</div></td>"
        + "<td>" + badge(turn.status) + "</td>"
        + '<td class="mono">' + metricText(turn.first_render_ms, " ms") + "</td>"
        + '<td class="mono">' + metricText(turn.turn_complete_ms, " ms") + "</td>"
        + '<td class="sub">' + esc(turn.artifact_published_count
          && turn.artifact_published_count.availability === "measured"
          ? formatNumber(turn.artifact_published_count.value) : "未测量") + "</td>"
        + '<td class="sub">' + esc(turn.visual_gate_outcome
          && turn.visual_gate_outcome.availability === "measured"
          ? turn.visual_gate_outcome.value : "未测量") + "</td></tr>").join("");
    $("metrics-pager").innerHTML = serverPagerHtml("metrics");
  }

  // ----------------------------------------------------------- assets
  async function loadAssets() {
    const results = await Promise.allSettled([
      api("/api/assets/static"),
      api("/api/assets/third-party"),
      api("/api/assets/licenses/summary"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.assets = value(results[0]);
    state.thirdParty = value(results[1]);
    state.licenses = value(results[2]);
    renderAssets();
  }

  function renderAssets() {
    const assets = state.assets;
    const thirdParty = state.thirdParty;
    const licenses = state.licenses;
    const staticItems = assets && Array.isArray(assets.items) ? assets.items : [];
    const thirdItems = thirdParty && Array.isArray(thirdParty.items) ? thirdParty.items : [];
    const unverified = staticItems.filter((item) => item.sha256_status !== "verified").length;
    $("asset-kpis").innerHTML = [
      statusTile("静态资源包", assets ? formatNumber(assets.count) : "—", "info"),
      statusTile("第三方资源", thirdParty ? formatNumber(thirdParty.count) : "—", "info"),
      statusTile("许可种类", licenses && licenses.licenses
        ? formatNumber(Object.keys(licenses.licenses).length) : "—", "violet"),
      statusTile("未核实 SHA-256", formatNumber(unverified),
        unverified > 0 ? "warning" : "healthy"),
    ].join("");
    const notices = [];
    if (!assets) notices.push(noticeBox("error", "静态资源清单不可用。"));
    $("asset-notice").innerHTML = notices.join("");
    $("asset-source").textContent = assets
      ? "manifest 声明 · " + assets.count + " 个资源包" : "不可用";
    $("asset-rows").innerHTML = staticItems.length === 0
      ? emptyRow(5, "暂无静态资源包")
      : staticItems.map((item) =>
        '<tr class="clickable" data-package="' + esc(item.package_id) + '">'
        + '<td><div class="truncate" title="' + esc(item.title) + '">'
        + esc(item.title || item.package_id) + "</div>"
        + '<div class="sub mono">' + esc(item.relative_path || item.package_id) + "</div></td>"
        + '<td><span class="sub">' + esc(textOr(item.license, "unknown")) + "</span>"
        + (item.has_license_file ? "" : '<span class="sub">缺少许可文件</span>') + "</td>"
        + '<td class="mono">' + esc(formatNumber(item.file_count)) + "</td>"
        + '<td class="mono">' + esc(fmtBytes(item.total_bytes)) + "</td>"
        + '<td><span class="sub">' + esc(statusLabel(item.sha256_status || "unavailable")) + "</span></td></tr>").join("");
    $("third-party-source").textContent = thirdParty
      ? (thirdParty.verification_note || "manifest 声明未核实") : "不可用";
    $("third-party-rows").innerHTML = thirdItems.length === 0
      ? emptyRow(4, "没有已登记的第三方资源")
      : thirdItems.map((item, index) => {
        const name = item.name || item.title || item.artifact_id
          || JSON.stringify(item).slice(0, 60);
        return '<tr class="clickable" data-third="' + index + '"><td>'
          + '<div class="truncate">' + esc(name) + "</div>"
          + '<div class="sub mono">' + esc(textOr(item.artifact_id, "—"))
          + (item.artifact_version ? " · v" + esc(item.artifact_version) : "")
          + "</div></td>"
          + '<td class="sub">' + esc(textOr(item.license, "unknown")) + "</td>"
          + '<td><span class="sub">' + esc(statusLabel(item.verification || item.status || "unverified")) + "</span></td>"
          + '<td class="mono">' + esc(item.sha256 ? shortId(item.sha256) : "no hash") + "</td></tr>";
      }).join("");
    if (licenses) {
      const map = licenses.licenses || {};
      const entries = Object.entries(map);
      let html = '<div class="chart-rows">' + entries.map(([name, count]) => {
        const max = Math.max(1, ...entries.map((entry) => Number(entry[1]) || 0));
        const width = Math.round((Number(count) || 0) / max * 100);
        return '<div class="chart-row"><span class="name">' + esc(name) + "</span>"
          + '<span class="track"><span class="fill" style="width:' + width + '%"></span></span>'
          + '<span class="num">' + esc(formatNumber(count)) + "</span></div>";
      }).join("") + "</div>";
      html += '<div class="sub" style="margin-top:8px">'
        + esc(licenses.verification || "第三方声明未核实") + "</div>";
      $("license-summary").innerHTML = html;
    } else {
      $("license-summary").innerHTML = '<div class="empty">不可用</div>';
    }
  }

  async function openAssetPackage(packageId) {
    const drawer = { type: "asset", id: packageId, detail: null, filter: "" };
    state.drawer = drawer;
    openDrawer("静态资源包", packageId, packageId, "wide");
    let detail;
    try {
      detail = await api("/api/assets/static/" + encodeURIComponent(packageId));
    } catch (error) {
      if (state.drawer === drawer) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：'
          + esc(error.message) + "</div>";
      }
      return;
    }
    if (state.drawer !== drawer) return;
    drawer.detail = detail;
    $("drawer-title").textContent = detail.title || packageId;
    $("drawer-sub").textContent = "静态资源包 · " + (detail.package_id || packageId);
    renderAssetDrawer();
  }

  function buildAssetTree(files) {
    const root = { dirs: new Map(), files: [] };
    for (const file of files) {
      const parts = String(file.path || "").split("/");
      let node = root;
      for (const part of parts.slice(0, -1)) {
        if (!node.dirs.has(part)) {
          node.dirs.set(part, { dirs: new Map(), files: [] });
        }
        node = node.dirs.get(part);
      }
      node.files.push(file);
    }
    return root;
  }

  function renderAssetTree(node, filter) {
    let html = "";
    for (const [name, child] of node.dirs) {
      const childHtml = renderAssetTree(child, filter);
      if (filter && !childHtml) continue;
      html += "<details open><summary>" + esc(name) + "/</summary>"
        + childHtml + "</details>";
    }
    for (const file of node.files) {
      const path = String(file.path || "");
      if (filter && !path.toLowerCase().includes(filter)) continue;
      const name = path.split("/").pop();
      html += '<div class="file-row"><button type="button" data-asset-file="'
        + esc(path) + '">' + esc(name) + "</button>"
        + '<span class="sub mono">' + esc(fmtBytes(file.bytes)) + "</span>"
        + '<span class="sub mono">'
        + esc(file.sha256 ? shortId(file.sha256) : "no hash") + "</span></div>";
    }
    return html;
  }

  function renderAssetDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "asset" || !drawer.detail) return;
    const detail = drawer.detail;
    const files = Array.isArray(detail.files) ? detail.files : [];
    const rows = [
      ["package_id", esc(textOr(detail.package_id, "—")), true],
      ["目录", esc(textOr(detail.relative_path, "—")), true],
      ["版本", esc(textOr(detail.version, "—"))],
      ["许可证", badge(textOr(detail.license, "unknown"))
        + (detail.has_license_file
          ? '<span class="sub">' + esc(textOr(detail.license_file, "许可文件存在")) + "</span>"
          : '<span class="sub">缺少许可文件</span>')],
      ["作者", esc(textOr(detail.author, "—"))],
      ["来源", esc(textOr(detail.source, "—"))],
      ["来源页面", detail.original_page
        ? '<a href="' + esc(detail.original_page) + '" target="_blank" '
          + 'rel="noopener noreferrer">' + esc(detail.original_page) + "</a>"
        : '<span class="sub">未记录</span>'],
      ["获取日期", esc(textOr(detail.retrieved, "—"))],
      ["manifest", "存在 · " + esc(fmtBytes(detail.manifest_bytes))],
      ["文件", esc(formatNumber(detail.file_count)) + " · " + esc(fmtBytes(detail.total_bytes))],
      ["SHA-256", statusLabel(detail.sha256_status || "unavailable")
        + '<span class="sub">manifest 声明 ' + esc(formatNumber(detail.declared_hashes))
        + " · 匹配 " + esc(formatNumber(detail.matched_hashes)) + "</span>"],
    ];
    const notices = [];
    if (detail.truncated) {
      notices.push(noticeBox("warn", "文件数超过单次返回上限，仅展示前 "
        + formatNumber(detail.returned_files) + " 个。"));
    }
    notices.push(noticeBox("", "静态资源只读：console 不允许删除、覆盖或改名；"
      + "哈希来自 manifest，console 不会自行计算或标记为已验证。"));
    let html = notices.join("");
    html += "<h3>包信息</h3>" + '<div class="kv-grid">' + kvLines(rows) + "</div>";
    if (detail.notes) {
      html += '<h3>说明</h3><div class="markdown">'
        + renderMarkdownSafe(String(detail.notes)) + "</div>";
    }
    html += '<h3>文件树 · ' + formatNumber(files.length) + "</h3>"
      + '<input class="input" id="asset-file-filter" type="search" '
      + 'placeholder="按路径筛选文件" style="width:100%" value="'
      + esc(drawer.filter || "") + '">'
      + '<div class="file-tree" id="asset-file-tree">'
      + (files.length === 0
        ? '<div class="empty-inline">没有可列出的文件</div>'
        : renderAssetTree(buildAssetTree(files), drawer.filter || ""))
      + "</div>";
    html += '<h3>文件预览</h3><div id="asset-file-content">'
      + '<div class="empty-inline">选择文件查看；图片、JSON、Markdown 与文本'
      + "按类型渲染，其它二进制只提供下载。</div></div>";
    html += '<h3>下载</h3>'
      + '<div class="notice">项目包 ZIP 下载未配置（当前构建没有 ZIP 依赖）；'
      + "这里只提供 manifest 内的单文件下载。</div>";
    $("drawer-body").innerHTML = html;
  }

  async function loadAssetFile(path) {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "asset") return;
    const holder = $("asset-file-content");
    if (!holder) return;
    holder.innerHTML = '<div class="empty-inline">读取中</div>';
    const name = String(path).split("/").pop();
    const href = "/api/assets/static/" + encodeURIComponent(drawer.id)
      + "/file?path=" + encodeURIComponent(path);
    const ext = fileExtension(path);
    const head = '<div class="asset-file-head"><span class="mono">'
      + esc(path) + "</span>"
      + '<a class="btn" download="' + esc(name) + '" href="' + esc(href)
      + '">下载单文件</a></div>';
    if (["png", "jpg", "jpeg", "webp", "gif"].includes(ext)) {
      holder.innerHTML = head + '<div class="file-preview"><img alt="'
        + esc(path) + '" src="' + esc(href) + '"></div>';
      return;
    }
    try {
      const response = await fetch(href, { cache: "no-store" });
      if (!response.ok) {
        throw new Error("HTTP " + response.status);
      }
      const contentType = response.headers.get("content-type") || "";
      const kind = fileKind(path, contentType);
      if (kind === "binary") {
        holder.innerHTML = head + '<div class="empty-inline">该二进制格式不在此渲染（'
          + esc(contentType) + "）；请下载单文件。</div>";
        return;
      }
      const text = await response.text();
      let body;
      if (kind === "json") {
        let pretty = text;
        try { pretty = JSON.stringify(JSON.parse(text), null, 2); }
        catch (_) { /* malformed JSON is shown verbatim */ }
        body = '<pre class="payload tall">' + esc(pretty) + "</pre>";
      } else if (kind === "markdown") {
        body = '<div class="markdown">' + renderMarkdownSafe(text) + "</div>"
          + '<details class="raw-details"><summary>查看原始 Markdown</summary>'
          + '<pre class="payload tall">' + esc(text) + "</pre></details>";
      } else {
        body = '<pre class="payload tall">' + esc(text) + "</pre>";
      }
      if (state.drawer === drawer && $("asset-file-content")) {
        $("asset-file-content").innerHTML = head + body;
      }
    } catch (error) {
      if (state.drawer === drawer && $("asset-file-content")) {
        $("asset-file-content").innerHTML = head
          + noticeBox("error", "读取失败：" + esc(error.message));
      }
    }
  }

  function openThirdPartyAsset(index) {
    const thirdParty = state.thirdParty;
    const items = thirdParty && Array.isArray(thirdParty.items)
      ? thirdParty.items : [];
    const item = items[index];
    if (!item) return;
    state.drawer = { type: "third", id: item.artifact_id, item };
    openDrawer(item.name || item.artifact_id || "第三方资源",
      "第三方资源 · " + (item.artifact_id || "unknown"), item.artifact_id || "",
      "wide");
    const sourceUrl = String(item.source_url || "");
    const external = /^https?:\/\//i.test(sourceUrl)
      ? '<a href="' + esc(sourceUrl) + '" target="_blank" '
        + 'rel="noopener noreferrer">' + esc(sourceUrl) + "</a>"
      : '<span class="sub">' + esc(sourceUrl || "未记录") + "</span>";
    const rows = [
      ["作品", (item.artifact_id
        ? '<button class="link-btn mono" type="button" data-open-visual="'
          + esc(item.artifact_id) + '">' + esc(item.title || item.artifact_id)
          + "</button>"
        : '<span class="sub">unavailable</span>')
        + (item.artifact_version
          ? '<span class="sub">v' + esc(item.artifact_version) + "</span>" : "")],
      ["资源名称", esc(textOr(item.name, "—"))],
      ["kind", badge(textOr(item.kind, "unknown"))],
      ["来源", esc(textOr(item.source, "未记录"))],
      ["来源 URL", external],
      ["作者", esc(textOr(item.author, "未记录"))],
      ["版本 / commit", esc(textOr(item.version, "未记录"))],
      ["许可证", badge(textOr(item.license, "unknown"))],
      ["修改说明", esc(textOr(item.modified, "未记录"))],
      ["用途", esc(textOr(item.usage, "未记录"))],
      ["内容来源", item.generated === true
        ? "Agent 生成" : '<span class="sub">未标记为 Agent 生成；未区分第三方素材/混合内容</span>'],
      ["SHA-256", '<span class="mono">' + esc(textOr(item.sha256, "unavailable")) + "</span>"],
      ["校验状态", statusLabel(item.verification || "unverified")
        + '<span class="sub">' + esc(item.verification_note
          || "manifest 声明；console 不会自行升级为已验证") + "</span>"],
    ];
    $("drawer-body").innerHTML = noticeBox("warn",
      "许可证与来源均为 manifest 声明，未经独立核验；console 不能凭模型填报把状态升级为 verified。")
      + "<h3>资源详情</h3>" + '<div class="kv-grid">' + kvLines(rows) + "</div>";
  }

  // ---------------------------------------------------------- storage
  async function loadStorage() {
    const results = await Promise.allSettled([
      api("/api/storage/overview"),
      api("/api/storage/health"),
    ]);
    const value = (entry) => entry.status === "fulfilled" ? entry.value : null;
    state.storage = value(results[0]);
    state.storageHealth = value(results[1]);
    renderStorage();
  }

  function storageHealthRows(health) {
    return kvLines([
      ["数据库路径", esc(shortPath(textOr(health.database_path, "—"))), true],
      ["schema_version", esc(textOr(health.schema_version, "—"))],
      ["quick_check", statusLabel(health.quick_check || "not_run")
        + (health.quick_check_ok === true ? " · 通过"
          : health.quick_check_ok === false ? " · 失败" : "")],
      ["foreign_key_check", statusLabel(health.foreign_key_check || "not_run")
        + (health.foreign_key_violations === null
          || health.foreign_key_violations === undefined ? ""
          : " · 违规 " + health.foreign_key_violations)],
      ["检查时间", health.checked_at_ms ? esc(fmtTime(health.checked_at_ms)) : "—"],
      ["索引存在", health.visual_index && health.visual_index.present ? "是" : "否"],
      ["索引 schema", esc(textOr(health.visual_index && health.visual_index.schema_version, "—"))],
      ["索引项目数", esc(formatNumber(health.visual_index && health.visual_index.projects))],
      ["最近重建", esc(textOr(health.visual_index && health.visual_index.last_rebuild, "unavailable"))
        + (health.visual_index && health.visual_index.last_rebuild_reason
          ? '<span class="sub">' + esc(health.visual_index.last_rebuild_reason) + "</span>" : "")],
      ["manifest 校验", esc(statusLabel(health.manifests && health.manifests.status || "not_run"))],
      ["备份", esc(statusLabel(health.backup_status || "not_configured")),
      true],
    ]);
  }

  function renderStorage() {
    const overview = state.storage;
    const health = state.storageHealth;
    const roots = overview && Array.isArray(overview.roots) ? overview.roots : [];
    const db = (overview && overview.database) || {};
    const disk = (overview && overview.disk) || {};
    const index = (health && health.visual_index)
      || (overview && overview.visual_index) || {};
    $("storage-kpis").innerHTML = [
      statusTile("登记根", overview ? formatNumber(roots.length) : "—", "info"),
      statusTile("主库大小", overview ? fmtBytes(db.bytes) : "—", "info"),
      statusTile("磁盘可用", disk.available ? fmtBytes(disk.free_bytes) : "不可用",
        disk.available ? "healthy" : "neutral"),
      statusTile("视觉项目", overview ? formatNumber(index.projects) : "—", "info"),
    ].join("");
    const notices = [];
    if (!overview) notices.push(noticeBox("error", "存储概览不可用。"));
    $("storage-notice").innerHTML = notices.join("");
    $("storage-root-rows").innerHTML = roots.length === 0
      ? emptyRow(7, "没有登记的数据根")
      : roots.map((root) =>
        '<tr><td class="mono">' + esc(root.key) + "</td>"
        + '<td class="mono truncate" title="' + esc(shortPath(root.path)) + '">'
        + esc(shortPath(root.path)) + "</td>"
        + "<td>" + (root.exists ? "是" : "否") + "</td>"
        + "<td>" + (root.readable ? "是" : "否") + "</td>"
        + '<td class="mono">' + esc(fmtBytes(root.bytes)) + "</td>"
        + '<td class="mono">' + esc(formatNumber(root.files))
        + (root.truncated ? '<span class="sub">已截断</span>' : "") + "</td>"
        + '<td class="sub">' + esc(root.source || "—") + " · "
        + esc(textOr(root.validation, "ok")) + "</td></tr>").join("");
    if (health) {
      $("storage-health").innerHTML = storageHealthRows(health);
    } else {
      $("storage-health").innerHTML = '<div class="empty">不可用</div>';
    }
    if (!state.storageCheck) {
      $("storage-check-result").innerHTML = '<div class="empty-inline">尚未显式运行检查。</div>';
    }
  }

  async function runStorageCheck() {
    const button = $("storage-check");
    const target = $("storage-check-result");
    button.disabled = true;
    button.textContent = "检查中…";
    target.innerHTML = '<div class="empty-inline">正在对只读连接运行完整性检查</div>';
    try {
      const data = await api("/api/storage/health?check=1", 60000);
      state.storageCheck = data;
      target.innerHTML = storageHealthRows(data);
      toast(data.quick_check_ok === false
        ? "完整性检查发现问题" : "完整性检查完成", data.quick_check_ok === false);
    } catch (error) {
      target.innerHTML = noticeBox("error", "检查失败：" + esc(error.message));
      toast("完整性检查失败：" + error.message, true);
    } finally {
      button.disabled = false;
      button.textContent = "显式运行 quick_check";
    }
  }

  function updateNavCounts(counts) {
    const map = {
      "nav-tasks": "tasks",
      "nav-audit": "audit_rows",
      "nav-commands": "commands",
      "nav-sessions": "sessions",
      "nav-memory": "memories",
    };
    Object.entries(map).forEach(([elementId, key]) => {
      const element = $(elementId);
      if (element) element.textContent = formatCount(counts[key]);
    });
  }

  function setDaemonPill(data) {
    const daemon = (data && data.daemon) || {};
    const present = Boolean(daemon.socket_present);
    const pill = $("daemon-pill");
    pill.innerHTML = '<span class="status-dot ' + (present ? "on" : "off") + '"></span>'
      + "<span>" + (present ? "守护进程在线" : "守护进程离线") + "</span>";
    $("mini-dot").className = "status-dot " + (present ? "on" : "off");
    $("mini-label").textContent = present ? "守护进程在线" : "守护进程离线";
  }

  function applyOverviewMeta(data) {
    state.overview = data;
    setDaemonPill(data);
    updateNavCounts((data && data.counts) || {});
    const consoleInfo = (data && data.console) || {};
    if (consoleInfo.port) {
      $("mini-meta").textContent = (consoleInfo.bind_address || "127.0.0.1") + ":" + consoleInfo.port;
    }
  }

  function renderDistribution(container, distribution) {
    const entries = Object.entries(distribution || {})
      .map(([name, count]) => ({ name, count: Number(count) || 0 }))
      .filter((entry) => entry.count > 0)
      .sort((a, b) => b.count - a.count);
    if (entries.length === 0) {
      container.innerHTML = '<div class="empty-inline">暂无数据</div>';
      return;
    }
    const total = entries.reduce((sum, entry) => sum + entry.count, 0) || 1;
    const bar = entries.map((entry) =>
      '<span class="bar-seg ' + toneClass(entry.name) + '" style="flex-grow:' + entry.count
      + '" title="' + esc(statusLabel(entry.name)) + " " + entry.count + '"></span>').join("");
    const legend = entries.map((entry) => {
      const pct = Math.round((entry.count / total) * 100);
      return '<div class="legend-row">'
        + '<i class="swatch ' + toneClass(entry.name) + '"></i>'
        + '<span class="legend-name">' + esc(statusLabel(entry.name)) + "</span>"
        + '<span class="legend-value">' + formatNumber(entry.count) + "</span>"
        + '<span class="legend-pct">' + pct + "%</span>"
        + "</div>";
    }).join("");
    const aria = entries.map((entry) => statusLabel(entry.name) + " " + entry.count).join("，");
    container.innerHTML = '<div class="seg-bar" role="img" aria-label="' + esc(aria) + '">' + bar + "</div>"
      + '<div class="legend">' + legend + "</div>";
  }

  function renderOverview(data) {
    applyOverviewMeta(data);
    const counts = data.counts || {};
    const missingDatabase = Number(counts.tasks) < 0;
    const nonNegative = (value) => Math.max(0, Number(value) || 0);
    const unresolved = nonNegative(counts.unresolved_recovery);
    const pending = nonNegative(counts.pending_commands);
    const incomplete = nonNegative(counts.prepared_without_result);
    const issues = missingDatabase ? null : unresolved + pending + incomplete;

    const heroDot = $("hero-dot");
    if (missingDatabase) {
      $("hero-figure").textContent = "—";
      heroDot.className = "status-dot bad";
    } else {
      $("hero-figure").textContent = formatNumber(issues);
      heroDot.className = "status-dot " + (issues === 0 ? "on" : "bad");
    }

    // The breakdown rows are static buttons with data-goto; only the numbers
    // are refreshed so the click targets survive every poll.
    const breakdownNums = $("hero-breakdown").querySelectorAll(".num");
    [unresolved, pending, incomplete].forEach((value, index) => {
      if (breakdownNums[index]) breakdownNums[index].textContent = formatCount(value);
    });

    const taskStatus = counts.task_status || {};
    const activeTasks = ["queued", "planning", "running", "waiting_for_confirmation"]
      .reduce((sum, key) => sum + (Number(taskStatus[key]) || 0), 0);
    $("stat-cards").innerHTML = [
      kpiCard(missingDatabase ? "—" : formatNumber(activeTasks),
        "活跃任务", "info", "排队 + 运行", "tasks"),
      kpiCard(missingDatabase ? "—" : formatNumber(counts.sessions),
        "会话", "violet", "累计", "sessions"),
      kpiCard(missingDatabase ? "—" : formatNumber(issues),
        "待处理", issues > 0 ? "warning" : "good", "恢复 · 命令 · 审计", "audit"),
      kpiCard(missingDatabase ? "—" : (issues === 0 ? "正常" : "关注"),
        "整体健康", issues === 0 ? "good" : "warning", "运行态检查", "health"),
    ].join("");

    const daemon = data.daemon || {};
    const database = data.database || {};
    const healthRows = [
      ["UDS 套接字", Boolean(daemon.socket_present), daemon.socket_present ? "存在" : "缺失"],
      ["访问令牌", Boolean(daemon.token_present), daemon.token_present ? "存在" : "缺失"],
      ["数据库", Boolean(database.exists), database.exists ? fmtBytes(database.size_bytes) : "缺失"],
      ["Schema", Number(database.schema_version) >= 0,
        Number(database.schema_version) >= 0 ? "v" + database.schema_version : "等待迁移"],
      ["最后活动", Boolean(data.last_activity_ms),
        data.last_activity_ms ? fmtRelative(data.last_activity_ms) : "暂无"],
    ];
    $("health-list").innerHTML = healthRows.map((row) =>
      '<div class="health-row"><i class="status-dot ' + (row[1] ? "on" : "off") + '"></i>'
      + '<span class="health-name">' + row[0] + '</span>'
      + '<span class="health-value" title="' + esc(row[2]) + '">' + esc(row[2]) + "</span></div>"
    ).join("");
    $("health-meta").textContent = shortPath(database.path) || "";
    $("health-meta").title = shortPath(database.path) || "";

    renderDistribution($("task-dist"), counts.task_status);
    renderDistribution($("command-dist"), counts.command_state);

    if (data.error && data.error.message) {
      showBanner("数据库暂不可用：" + data.error.message);
    } else {
      showBanner("");
    }
  }

  const HEALTH_LABELS = {
    healthy: "正常",
    degraded: "降级",
    unavailable: "不可用",
    unknown: "未知",
    not_configured: "未配置",
    not_applicable: "不适用",
  };

  function healthLabel(status) {
    return HEALTH_LABELS[status] || status || "未知";
  }

  function healthTone(status) {
    if (status === "healthy") return "on";
    if (status === "degraded" || status === "not_configured") return "off";
    if (status === "unavailable") return "bad";
    return "";  // unknown / not_applicable stay neutral; never show as healthy
  }

  function fmtUptime(ms) {
    const seconds = Math.max(0, Math.floor((Number(ms) || 0) / 1000));
    if (seconds < 60) return seconds + " 秒";
    const minutes = Math.floor(seconds / 60);
    if (minutes < 60) return minutes + " 分钟";
    const hours = Math.floor(minutes / 60);
    if (hours < 24) return hours + " 小时 " + (minutes % 60) + " 分";
    return Math.floor(hours / 24) + " 天 " + (hours % 24) + " 小时";
  }

  function processDetail(process) {
    if (!process) return "";
    if (!process.trusted) return process.reason_text || process.reason || "没有新鲜上报";
    if (process.last_success_at) {
      return "上次成功 " + fmtRelative(process.last_success_at);
    }
    return "检查于 " + fmtRelative(process.checked_at);
  }

  function processTooltip(process) {
    if (!process) return "";
    const lines = [];
    lines.push("状态：" + healthLabel(process.status));
    if (process.pid) lines.push("PID：" + process.pid);
    if (process.checked_at) lines.push("检查：" + fmtRelative(process.checked_at));
    if (process.last_success_at) lines.push("最后成功：" + fmtRelative(process.last_success_at));
    if (!process.trusted && process.reason_text) lines.push("原因：" + process.reason_text);
    (process.components || []).forEach((component) => {
      let line = component.name + "：" + healthLabel(component.status);
      if (component.error_summary) line += "，" + component.error_summary;
      if (component.impact) line += "（影响：" + component.impact + "）";
      lines.push(line);
    });
    return lines.join("\n");
  }

  function renderRuntimeHealth(health) {
    const container = $("health-list");
    const meta = $("health-meta");
    if (!health || !health.runtime) {
      container.innerHTML = '<div class="empty-inline">运行健康暂不可用</div>';
      meta.textContent = "";
      return;
    }
    const runtime = health.runtime;
    const consoleInfo = health.console || {};
    const rows = [{
      name: "Console HTTP",
      status: consoleInfo.status || "healthy",
      detail: (consoleInfo.port ? "端口 " + consoleInfo.port + " · " : "")
        + "运行 " + fmtUptime(consoleInfo.uptime_ms),
      title: "网页控制台自身。它可用不代表 Klina 运行健康。",
    }];

    const processNames = {
      daemon: "Daemon",
      desktop: "桌面端",
      bridge: "Bridge",
      tts: "TTS 工作进程",
    };
    Object.entries(processNames).forEach(([key, label]) => {
      const process = (runtime.processes || {})[key];
      rows.push({
        name: label,
        status: process ? process.status : "unknown",
        detail: processDetail(process),
        title: processTooltip(process),
      });
    });

    const database = runtime.database || {};
    rows.push({
      name: "数据库",
      status: database.status || "unknown",
      detail: database.exists
        ? "Schema v" + database.schema_version + " · " + fmtBytes(database.size_bytes)
        : (database.error_summary || "缺失"),
      title: shortPath(database.path) || "",
    });

    const memory = runtime.memory || {};
    rows.push({
      name: "记忆",
      status: memory.status || "unknown",
      detail: Number(memory.count) >= 0 ? formatCount(memory.count) + " 条" : (memory.error_summary || ""),
    });

    const tasks = runtime.tasks || {};
    rows.push({
      name: "任务队列",
      status: tasks.status || "unknown",
      detail: [
        "排队 " + formatCount(tasks.queued),
        "运行 " + formatCount(tasks.running),
        "待恢复 " + formatCount(tasks.recovery_required),
      ].join(" · "),
      title: tasks.error_summary || "",
    });

    container.innerHTML = rows.map((row) =>
      '<div class="health-row" title="' + esc(row.title || "") + '">'
      + '<i class="status-dot ' + healthTone(row.status) + '"></i>'
      + '<span class="health-name">' + esc(row.name) + '</span>'
      + '<span class="health-value" title="' + esc(row.detail || "") + '">'
      + esc(healthLabel(row.status)) + (row.detail ? " · " + esc(row.detail) : "")
      + "</span></div>").join("");

    meta.textContent = "整体：" + healthLabel(runtime.status)
      + (runtime.checked_at ? " · 检查于 " + fmtRelative(runtime.checked_at) : "")
      + (database.path ? " · " + shortPath(database.path) : "");
    meta.title = meta.textContent;

    // Keep the overview KPI honest: the health tile reflects the live runtime
    // status rather than the issue count printed by the first render.
    const healthCard = $("stat-cards").querySelectorAll(".stat")[3];
    if (healthCard) {
      const value = healthCard.querySelector(".stat-value");
      if (value) value.textContent = healthLabel(runtime.status);
      healthCard.classList.remove("tone-good", "tone-warning", "tone-critical");
      healthCard.classList.add(runtime.status === "healthy" ? "tone-good"
        : runtime.status === "unavailable" ? "tone-critical" : "tone-warning");
    }
  }

  function renderRecentTasks() {
    const container = $("recent-tasks");
    const payload = state.recentTasks;
    if (!payload) {
      container.innerHTML = '<div class="empty-inline">加载中</div>';
      return;
    }
    if (!payload.available) {
      container.innerHTML = '<div class="empty-inline">任务表不可用</div>';
      return;
    }
    const items = payload.items || [];
    if (items.length === 0) {
      container.innerHTML = '<div class="empty-inline">暂无任务</div>';
      return;
    }
    const fit = window.innerWidth <= 980 ? 8 : Math.max(3, Math.floor((container.clientHeight || 320) / 46));
    container.innerHTML = items.slice(0, fit).map((task) =>
      '<button class="feed-item" type="button" data-task="' + esc(task.task_id) + '">'
      + '<i class="feed-dot ' + toneClass(task.status) + '"></i>'
      + '<span><span class="feed-title" title="' + esc(task.request_text) + '">'
      + esc(task.request_text) + "</span>"
      + '<span class="feed-meta">' + esc(task.agent_id || "—") + " · "
      + esc(fmtRelative(task.created_at)) + "</span></span>"
      + badge(task.status) + "</button>"
    ).join("");
  }

  async function loadRecent(seq) {
    const tasks = await api("/api/tasks?limit=20").catch(() => null);
    if (seq !== state.loadSeq) return;
    state.recentTasks = tasks;
    renderRecentTasks();
  }

  function renderOverviewAgents(payload) {
    const container = $("overview-agents");
    if (!container) return;
    const items = payload && Array.isArray(payload.items) ? payload.items : [];
    if (items.length === 0) {
      container.innerHTML = '<div class="empty-inline">暂无 Agent 任务</div>';
      return;
    }
    container.innerHTML = items.slice(0, 5).map((agent) =>
      '<div class="agent-mini-row">'
      + '<span class="agent-mini-name" title="' + esc(agent.agent_id) + '">'
      + esc(agent.agent_id || "—") + "</span>"
      + '<span class="agent-mini-meta">'
      + formatNumber(agent.active_tasks) + " 活跃 / " + formatNumber(agent.tasks) + " 总数"
      + "</span>"
      + '<span class="agent-mini-time">' + esc(fmtRelative(agent.last_seen_at)) + "</span>"
      + "</div>"
    ).join("");
  }

  async function loadOverviewAgents(seq) {
    const payload = await api("/api/agents/observed?limit=5").catch(() => null);
    if (seq !== state.loadSeq) return;
    renderOverviewAgents(payload);
  }

  function renderTasks() {
    const list = state.lists.tasks;
    renderFilterChips("task-status-filter", SERVER_LISTS.tasks.statuses,
      state.taskStatus, "taskStatus", "tasks");
    const rows = list.rows || [];
    $("task-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(7, list, state.taskFilter || state.taskStatus
        ? "没有匹配的任务" : "暂无任务")
      : rows.map((task) =>
        '<tr class="clickable" data-task="' + esc(task.task_id) + '">'
        + '<td class="time">' + esc(fmtRelative(task.created_at))
        + '<span class="sub">' + esc(fmtTime(task.created_at)) + "</span></td>"
        + '<td class="request truncate" title="' + esc(task.request_text) + '">' + esc(task.request_text) + "</td>"
        + '<td class="tool" title="' + esc(task.agent_id || "") + '">' + esc(task.agent_id || "—") + "</td>"
        + "<td>" + badge(task.status) + "</td>"
        + '<td class="mono">' + esc(task.attempts) + "</td>"
        + '<td class="id" title="' + esc(task.task_id) + '">' + esc(shortId(task.task_id)) + "</td>"
        + '<td class="row-open" aria-hidden="true">›</td></tr>'
      ).join("");
    $("tasks-pager").innerHTML = serverPagerHtml("tasks");
  }

  function renderAudit() {
    const list = state.lists.audit;
    const rows = list.rows || [];
    $("audit-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(7, list, state.auditFilter || state.auditPhase
        ? "没有匹配的审计记录" : "暂无审计记录")
      : rows.map((row) => {
        const clickable = Boolean(row.task_id);
        return '<tr class="' + (clickable ? "clickable" : "") + '"'
          + (clickable ? ' data-task="' + esc(row.task_id) + '"' : "") + ">"
          + '<td class="time">' + esc(fmtRelative(row.created_at))
          + '<span class="sub">' + esc(fmtTime(row.created_at)) + "</span></td>"
          + "<td>" + badge(row.phase, "phase") + "</td>"
          + '<td class="tool" title="' + esc(row.tool_id) + '">' + esc(row.tool_id) + "</td>"
          + '<td class="truncate" title="' + esc(row.summary) + '">' + esc(row.summary) + "</td>"
          + '<td class="truncate sub" title="' + esc(row.detail) + '">' + esc(row.detail || "—") + "</td>"
          + '<td class="id" title="' + esc(row.task_id) + '">' + esc(shortId(row.task_id)) + "</td>"
          + '<td class="row-open" aria-hidden="true">' + (clickable ? "›" : "") + "</td></tr>";
      }).join("");
    $("audit-pager").innerHTML = serverPagerHtml("audit");
  }

  function renderCommands() {
    const list = state.lists.commands;
    renderFilterChips("command-state-filter", SERVER_LISTS.commands.statuses,
      state.commandState, "commandState", "commands");
    const rows = list.rows || [];
    $("command-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(7, list, state.commandFilter || state.commandState
        ? "没有匹配的命令" : "暂无命令记录")
      : rows.map((row) =>
        '<tr class="clickable" data-command="' + esc(row.id) + '">'
        + '<td class="time">' + esc(fmtRelative(row.created_at))
        + '<span class="sub">' + esc(fmtTime(row.created_at)) + "</span></td>"
        + '<td class="tool" title="' + esc(row.tool_id) + '">' + esc(row.tool_id) + "</td>"
        + "<td>" + badge(row.state) + "</td>"
        + '<td class="mono">' + esc(row.attempt_count) + "</td>"
        + '<td class="truncate" title="' + esc(row.last_message) + '">' + esc(row.last_message || "—") + "</td>"
        + '<td class="id" title="' + esc(row.id) + '">' + esc(shortId(row.id)) + "</td>"
        + '<td class="row-open" aria-hidden="true">›</td></tr>'
      ).join("");
    $("commands-pager").innerHTML = serverPagerHtml("commands");
  }

  function renderSessions() {
    const list = state.lists.sessions;
    const rows = list.rows || [];
    $("session-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(5, list, state.sessionFilter ? "没有匹配的会话" : "暂无会话")
      : rows.map((row) =>
        '<tr class="clickable" data-session="' + esc(row.session_id) + '">'
        + '<td class="time">' + esc(fmtRelative(row.updated_at))
        + '<span class="sub">' + esc(fmtTime(row.updated_at)) + "</span></td>"
        + '<td class="truncate" title="' + esc(row.title || "") + '">' + esc(row.title || "（未命名）") + "</td>"
        + '<td class="mono">' + esc(row.message_count) + "</td>"
        + '<td class="id" title="' + esc(row.session_id) + '">' + esc(shortId(row.session_id)) + "</td>"
        + '<td class="row-open" aria-hidden="true">›</td></tr>'
      ).join("");
    $("sessions-pager").innerHTML = serverPagerHtml("sessions");
  }

  let memoryEditing = null;
  let memoryDeleting = null;

  function memoryById(id) {
    const items = (state.lists.memory && state.lists.memory.rows) || [];
    return items.find((row) => row.memory_id === id) || null;
  }

  function memoryActionButton(action, id, label, danger) {
    return '<button class="btn' + (danger ? " danger" : "") + '" type="button"'
      + ' data-memory-action="' + esc(action) + '" data-memory-id="' + esc(id) + '">'
      + esc(label) + "</button>";
  }

  function renderMemory() {
    const list = state.lists.memory;
    renderFilterChips("memory-kind-filter", SERVER_LISTS.memory.statuses,
      state.memoryKind, "memoryKind", "memory");
    const rows = list.rows || [];
    $("memory-rows").innerHTML = rows.length === 0
      ? serverLoadingRow(8, list, state.memoryFilter || state.memoryKind
        ? "没有匹配的记忆" : "暂无记忆记录")
      : rows.map((row) => {
        const updated = Number(row.updated_at) || Number(row.created_at);
        const superseded = Boolean(row.supersedes);
        const canVerify = !superseded && row.validation_status !== "verified"
          && row.validation_status !== "rejected";
        return "<tr>"
          + '<td class="time">' + esc(fmtRelative(updated))
          + '<span class="sub">' + esc(fmtTime(updated)) + "</span></td>"
          + "<td>" + badge(row.kind) + (superseded
            ? '<span class="sub">历史版本</span>' : "") + "</td>"
          + '<td class="mono">' + esc(row.key)
          + (row.project_id ? '<span class="sub">' + esc(row.project_id) + "</span>" : "")
          + "</td>"
          + '<td class="truncate" title="' + esc(row.value) + '">' + esc(row.value) + "</td>"
          + "<td>" + badge(row.source_type) + "</td>"
          + "<td>" + badge(row.validation_status)
          + (row.user_approved ? '<span class="sub">用户确认</span>' : "") + "</td>"
          + '<td class="sub">' + (Number(row.expires_at) > 0
            ? esc(fmtTime(row.expires_at)) : "不过期") + "</td>"
          + '<td><div class="row-actions">'
          + memoryActionButton("edit", row.memory_id, "编辑")
          + (canVerify ? memoryActionButton("verify", row.memory_id, "验证") : "")
          + memoryActionButton("delete", row.memory_id, "删除", true)
          + "</div></td>"
          + "</tr>";
      }).join("");
    $("memory-pager").innerHTML = serverPagerHtml("memory");
  }

  function testSuiteSummary(report) {
    const suites = report.suites || [];
    if (suites.length === 0) return "—";
    return suites.map((suite) => {
      const counts = suite.passed + "/" + suite.total;
      const unavailable = Number(suite.not_available) > 0
        ? " · 不可用 " + suite.not_available : "";
      return suite.name + " " + counts + unavailable;
    }).join("；");
  }

  function testEnvironmentLabel(report) {
    const env = report.environment || {};
    const parts = [env.os, env.arch].filter(Boolean);
    return parts.length ? parts.join(" · ") : "—";
  }

  function renderTests() {
    const payload = state.tests;
    if (!payload) {
      $("test-rows").innerHTML = emptyRow(7, "加载中");
      $("test-pager").innerHTML = "";
      return;
    }
    $("test-directory").textContent = payload.directory || "—";
    $("test-directory").title = payload.directory || "";
    const reports = payload.reports || [];
    const valid = reports.filter((report) => report.valid);
    const latest = valid[0] || null;
    $("test-count").textContent = payload.available
      ? (valid.length === reports.length
        ? String(valid.length) : valid.length + "/" + reports.length)
      : "0";
    $("test-latest-status").textContent = latest
      ? statusLabel(latest.status) : "—";
    $("test-latest-card").className = "card stat tone-"
      + (latest ? (TONE[String(latest.status)] || "info") : "info");
    $("test-latest-time").textContent = latest && latest.created_at
      ? fmtRelative(Date.parse(latest.created_at)) : "—";

    if (!payload.available) {
      $("test-rows").innerHTML = emptyRow(7, payload.message
        ? "加载失败：" + payload.message : "报告目录不可用");
      $("test-pager").innerHTML = pagerHtml("tests", 0, 1, 0);
      return;
    }
    const pageData = paginateItems(reports, "tests", $("test-table-wrap"), 52);
    const rows = pageData.rows;
    $("test-rows").innerHTML = rows.length === 0
      ? emptyRow(7, "暂无测试报告")
      : rows.map((report) => {
        const index = reports.indexOf(report);
        const env = testEnvironmentLabel(report);
        const envTitle = Object.entries(report.environment || {})
          .map(([key, value]) => key + ": " + value).join("\n");
        return '<tr class="clickable" data-test-index="' + index + '">'
          + '<td class="time">' + (report.valid && report.created_at
            ? esc(fmtRelative(Date.parse(report.created_at)))
              + '<span class="sub">' + esc(fmtIso(report.created_at)) + "</span>"
            : "—") + "</td>"
          + "<td>" + (report.valid ? badge(report.status) : badge("invalid")) + "</td>"
          + '<td class="truncate" title="' + esc(testSuiteSummary(report)) + '">'
          + esc(testSuiteSummary(report)) + "</td>"
          + '<td class="truncate" title="' + esc(envTitle) + '">' + esc(env) + "</td>"
          + '<td class="mono">' + esc(report.valid ? fmtBytes(report.bytes) : "—") + "</td>"
          + '<td class="id" title="' + esc(report.file) + '">' + esc(report.file) + "</td>"
          + '<td class="row-open" aria-hidden="true">›</td></tr>';
      }).join("");
    $("test-pager").innerHTML =
      pagerHtml("tests", pageData.page, pageData.pages, pageData.total, "份");
  }

  function openTestReport(index) {
    const report = ((state.tests || {}).reports || [])[index];
    if (!report) return;
    state.drawer = { type: "test", id: report.file };
    openDrawer("测试报告", report.file, null);
    if (!report.valid) {
      $("drawer-body").innerHTML =
        '<div class="empty">报告不可读：' + esc(report.reason || "unknown") + "</div>";
      return;
    }
    const environment = report.environment || {};
    const meta = [
      ["状态", badge(report.status)],
      ["创建", esc(fmtIso(report.created_at))],
      ["文件", esc(report.file)],
      ["大小", esc(fmtBytes(report.bytes))],
    ];
    const envLabels = {
      os: "系统", arch: "架构", host: "主机", compiler: "编译器",
      cmake: "CMake", python: "Python", build: "构建目录", commit: "提交",
    };
    Object.keys(envLabels).forEach((key) => {
      if (environment[key]) {
        meta.push([envLabels[key], esc(environment[key])]);
      }
    });
    let html = '<dl class="kv">' + meta.map(([key, value]) =>
      "<dt>" + esc(key) + "</dt><dd>" + value + "</dd>").join("") + "</dl>";

    const suites = report.suites || [];
    html += "<h3>套件 · " + suites.length + "</h3>";
    if (suites.length === 0) {
      html += '<div class="empty">报告未包含套件结果</div>';
    } else {
      html += '<div class="table-wrap nested"><table>'
        + "<thead><tr><th>套件</th><th>状态</th><th>总数</th><th>通过</th>"
        + "<th>失败</th><th>跳过</th><th>不可用</th></tr></thead><tbody>"
        + suites.map((suite) => "<tr>"
          + "<td>" + esc(suite.name) + "</td>"
          + "<td>" + badge(suite.status) + "</td>"
          + '<td class="mono">' + esc(suite.total) + "</td>"
          + '<td class="mono">' + esc(suite.passed) + "</td>"
          + '<td class="mono">' + esc(suite.failed) + "</td>"
          + '<td class="mono">' + esc(suite.skipped) + "</td>"
          + '<td class="mono">' + esc(suite.not_available) + "</td>"
          + "</tr>").join("")
        + "</tbody></table></div>";
    }

    const commands = report.commands || [];
    html += "<h3>命令 · " + commands.length + "</h3>";
    html += commands.length
      ? '<pre class="payload">' + esc(commands.join("\n")) + "</pre>"
      : '<div class="empty">未记录命令</div>';

    const failures = report.failures || [];
    html += "<h3>失败 · " + failures.length + "</h3>";
    html += failures.length
      ? '<pre class="payload">' + esc(failures.join("\n")) + "</pre>"
      : '<div class="empty">没有失败</div>';
    $("drawer-body").innerHTML = html;
  }

  async function reloadMemory() {
    await loadServerList("memory", {});
  }

  function memoryInputTime(ms) {
    if (!Number(ms)) return "";
    const date = new Date(Number(ms));
    const pad = (value) => String(value).padStart(2, "0");
    return date.getFullYear() + "-" + pad(date.getMonth() + 1) + "-"
      + pad(date.getDate()) + "T" + pad(date.getHours()) + ":"
      + pad(date.getMinutes());
  }

  function openMemoryEditor(record) {
    memoryEditing = record || null;
    $("memory-modal-title").textContent = record ? "编辑记忆" : "新增记忆";
    $("memory-form-kind").value = record ? record.kind : "preference";
    $("memory-form-kind").disabled = Boolean(record);
    $("memory-form-source").value = record ? record.source_type : "user_explicit";
    $("memory-form-key").value = record ? record.key : "";
    $("memory-form-value").value = record ? record.value : "";
    $("memory-form-project").value = record ? (record.project_id || "") : "";
    $("memory-form-tags").value = record && record.tags ? String(record.tags) : "";
    $("memory-form-validation").value =
      record && record.validation_status === "unverified" ? "unverified" : "verified";
    $("memory-form-expires").value =
      record && Number(record.expires_at) > 0 ? memoryInputTime(record.expires_at) : "";
    const status = $("memory-modal-status");
    status.textContent = "";
    status.classList.remove("error");
    $("memory-backdrop").classList.remove("hidden");
    $("memory-modal").classList.remove("hidden");
    $("memory-form-key").focus();
  }

  function closeMemoryEditor() {
    $("memory-backdrop").classList.add("hidden");
    $("memory-modal").classList.add("hidden");
    memoryEditing = null;
  }

  async function saveMemory() {
    const status = $("memory-modal-status");
    const key = $("memory-form-key").value.trim();
    const value = $("memory-form-value").value.trim();
    if (!key || !value) {
      status.classList.add("error");
      status.textContent = "键和值不能为空";
      return;
    }
    const payload = {
      op: memoryEditing ? "revise" : "remember",
      kind: $("memory-form-kind").value,
      key,
      value,
      project_id: $("memory-form-project").value.trim(),
      tags: $("memory-form-tags").value.split(/[,，]/).map((tag) => tag.trim())
        .filter(Boolean),
      source_type: $("memory-form-source").value,
      validation_status: $("memory-form-validation").value,
    };
    if (memoryEditing) payload.memory_id = memoryEditing.memory_id;
    const expires = $("memory-form-expires").value;
    if (expires) {
      const millis = new Date(expires).getTime();
      if (!Number.isFinite(millis) || millis <= Date.now()) {
        status.classList.add("error");
        status.textContent = "过期时间必须晚于现在";
        return;
      }
      payload.expires_at = millis;
    }
    const editing = Boolean(memoryEditing);
    $("memory-modal-save").disabled = true;
    try {
      await postControl("/api/memory/command", payload, 15000);
      closeMemoryEditor();
      await reloadMemory();
      toast(editing ? "已保存新版本" : "已写入记忆");
    } catch (error) {
      status.classList.add("error");
      status.textContent = "保存失败：" + error.message;
    } finally {
      $("memory-modal-save").disabled = false;
      memoryEditing = null;
    }
  }

  async function verifyMemory(id) {
    const record = memoryById(id);
    if (!record) return;
    // Only a task result can supply execution evidence; personal records are
    // verified by the user having clicked this button.
    const hasEvidence = Boolean(record.source_id)
      && (record.kind === "task" || record.kind === "experience");
    try {
      await postControl("/api/memory/command", {
        op: "validate",
        memory_id: id,
        validation_status: "verified",
        has_execution_evidence: hasEvidence,
      }, 15000);
      await reloadMemory();
      toast("已标记为已验证");
    } catch (error) {
      toast("验证失败：" + error.message, true);
    }
  }

  function openMemoryDelete(record) {
    memoryDeleting = record;
    $("memory-delete-text").textContent =
      "删除“" + record.key + "”？该记录会从记忆库移除，操作不可恢复。";
    const status = $("memory-delete-status");
    status.textContent = "";
    status.classList.remove("error");
    $("memory-delete-backdrop").classList.remove("hidden");
    $("memory-delete-modal").classList.remove("hidden");
    $("memory-delete-confirm").focus();
  }

  function closeMemoryDelete() {
    $("memory-delete-backdrop").classList.add("hidden");
    $("memory-delete-modal").classList.add("hidden");
    memoryDeleting = null;
  }

  async function confirmMemoryDelete() {
    if (!memoryDeleting) return;
    const id = memoryDeleting.memory_id;
    const status = $("memory-delete-status");
    $("memory-delete-confirm").disabled = true;
    try {
      await postControl("/api/memory/command",
        { op: "forget", memory_id: id }, 15000);
      closeMemoryDelete();
      await reloadMemory();
      toast("已删除记忆");
    } catch (error) {
      status.classList.add("error");
      status.textContent = "删除失败：" + error.message;
    } finally {
      $("memory-delete-confirm").disabled = false;
    }
  }

  async function exportMemory() {
    try {
      const data = await postControl("/api/memory/command",
        { op: "export", limit: 1000 }, 15000);
      const payloadDoc = {
        version: 1,
        exported_at: new Date().toISOString(),
        items: data.items || [],
      };
      const blob = new Blob([JSON.stringify(payloadDoc, null, 2)],
        { type: "application/json" });
      const url = URL.createObjectURL(blob);
      const link = document.createElement("a");
      link.href = url;
      link.download = "klina-memory-" + new Date().toISOString().slice(0, 10) + ".json";
      link.click();
      URL.revokeObjectURL(url);
      toast("已导出 " + payloadDoc.items.length + " 条记忆");
    } catch (error) {
      toast("导出失败：" + error.message, true);
    }
  }

  // Audit export covers the current filter only, paged through the existing
  // cursor API with a hard row cap. There is no bulk export endpoint, and the
  // console must not add one by reading SQLite directly.
  async function exportAudit() {
    const button = $("audit-export");
    if (button) button.disabled = true;
    try {
      const query = String(state.auditFilter || "").trim();
      const phase = String(state.auditPhase || "");
      const tool = String(state.auditTool || "").trim();
      const task = String(state.auditTask || "").trim();
      const from = state.auditRange
        ? Date.now() - Number(state.auditRange) : 0;
      const rows = [];
      const capRows = 2000;
      let cursor = "";
      let truncated = false;
      for (let page = 0; page < 40; page += 1) {
        const params = new URLSearchParams();
        params.set("limit", "200");
        if (cursor) params.set("cursor", cursor);
        if (query) params.set("q", query);
        if (phase) params.set("phase", phase);
        if (tool) params.set("tool_id", tool);
        if (task) params.set("task_id", task);
        if (from) params.set("from", String(from));
        const payload = await api("/api/audit?" + params.toString());
        const items = Array.isArray(payload.rows) ? payload.rows : [];
        rows.push(...items);
        const pager = payload.page || {};
        cursor = pager.next_cursor || "";
        if (!pager.has_more || !cursor) break;
        if (rows.length >= capRows) {
          truncated = rows.length > capRows || Boolean(pager.has_more);
          rows.length = Math.min(rows.length, capRows);
          break;
        }
      }
      const document = {
        version: 1,
        exported_at: new Date().toISOString(),
        filters: { q: query, phase, tool_id: tool, task_id: task, from },
        count: rows.length,
        truncated,
        rows,
      };
      const blob = new Blob([JSON.stringify(document, null, 2)],
        { type: "application/json" });
      const url = URL.createObjectURL(blob);
      const link = document.createElement("a");
      link.href = url;
      link.download = "klina-audit-" + new Date().toISOString().slice(0, 10) + ".json";
      link.click();
      URL.revokeObjectURL(url);
      toast("已导出 " + document.count + " 条审计记录"
        + (truncated ? "（已达 2000 条上限）" : ""));
    } catch (error) {
      toast("导出失败：" + error.message, true);
    } finally {
      if (button) button.disabled = false;
    }
  }

  async function importMemoryFile(file) {
    let records = [];
    try {
      const parsed = JSON.parse(await file.text());
      records = Array.isArray(parsed) ? parsed
        : (Array.isArray(parsed.items) ? parsed.items
          : (Array.isArray(parsed.records) ? parsed.records : []));
    } catch (_) {
      toast("导入失败：文件不是有效 JSON", true);
      return;
    }
    if (records.length === 0) {
      toast("导入失败：文件里没有记忆记录", true);
      return;
    }
    // The console HTTP layer caps every body at 8 KiB, so a large export is
    // imported as several bounded batches instead of one oversized POST.
    const batches = [];
    let batch = [];
    let bytes = 0;
    let skipped = 0;
    for (const raw of records) {
      // A rejected record is a moderation decision, not knowledge, and an
      // already-expired record would be rejected by the write policy. Neither
      // should abort the rest of the import.
      if (raw.validation_status === "rejected"
        || (Number(raw.expires_at) > 0 && Number(raw.expires_at) <= Date.now())) {
        skipped += 1;
        continue;
      }
      const item = {
        kind: raw.kind,
        key: raw.key,
        value: raw.value,
        project_id: raw.project_id || "",
        tags: Array.isArray(raw.tags) ? raw.tags : [],
        source_type: raw.source_type || "user_explicit",
        source_id: raw.source_id || "",
        validation_status: raw.validation_status || "verified",
      };
      if (Number(raw.expires_at) > 0) item.expires_at = raw.expires_at;
      const size = JSON.stringify(item).length + 2;
      if (batch.length > 0 && bytes + size > 6000) {
        batches.push(batch);
        batch = [];
        bytes = 0;
      }
      batch.push(item);
      bytes += size;
    }
    if (batch.length > 0) batches.push(batch);
    if (batches.length === 0) {
      toast("没有可导入的记录，已跳过 " + skipped + " 条", true);
      return;
    }
    let accepted = 0;
    try {
      for (const chunk of batches) {
        const data = await postControl("/api/memory/command",
          { op: "import", records: chunk }, 20000);
        accepted += Number(data.accepted) || 0;
      }
      await reloadMemory();
      toast("已导入 " + accepted + " 条记忆"
        + (skipped > 0 ? "，跳过 " + skipped + " 条已拒绝/已过期记录" : ""));
    } catch (error) {
      await reloadMemory().catch(() => {});
      toast("导入失败：" + error.message, true);
    }
  }

  // ---------------------------------------------------------------- devices
  // The device page mirrors HA's structure: entities are grouped by the area
  // registry, each card shows domain-coloured state, and a detail sheet offers
  // the large readout + vertical dimmer from HA's more-info popover.
  function deviceDomain(device) {
    if (device.domain) return device.domain;
    return String(device.external_id || device.device_id || "").split(".")[0] || "switch";
  }

  function deviceAreaName(device) {
    return device.area || "未分配区域";
  }

  function deviceIsOnline(device) {
    return Boolean(device.online && device.available !== false && !device.stale);
  }

  // HA reports fan percentages as fractions of percentage_step (33.333...), so
  // clamp and round before anything reaches the DOM or the control API.
  function devicePercent(device) {
    return Math.round(Math.max(0, Math.min(100, Number(device.brightness || 0) || 0)));
  }

  function deviceStep(device) {
    const raw = Number(device.percentage_step);
    if (!isFinite(raw) || raw <= 0) return 1;
    return Math.max(1, Math.min(50, Math.round(raw)));
  }

  function deviceSpeedChoices(device) {
    const caps = device.capabilities || [];
    if (!caps.includes("brightness")) return [];
    const speeds = (device.speed_list || []).filter(Boolean);
    if (speeds.length > 0) {
      return speeds.map((label, index) => ({
        label,
        percent: Math.round(100 * (index + 1) / speeds.length),
      }));
    }
    if (deviceDomain(device) !== "fan") return [];
    const step = Number(device.percentage_step) || 0;
    if (step < 10 || step > 50) return [];
    const count = Math.max(2, Math.min(4, Math.round(100 / step)));
    return ["低速", "中速", "高速", "最高"].slice(0, count).map((label, index) => ({
      label,
      percent: Math.round(100 * (index + 1) / count),
    }));
  }

  function deviceStateText(device) {
    if (!device.has_state) {
      return '<span class="state-chip">状态未知</span>';
    }
    const caps = device.capabilities || [];
    const domain = deviceDomain(device);
    const parts = [];
    if (caps.includes("power")) {
      const on = Boolean(device.power);
      parts.push('<span class="state-chip' + (on ? " is-on" : "") + '">'
        + '<i class="dot' + (on && domain === "fan" ? " tone-accent" : "") + '"></i>'
        + (on ? "已开启" : "已关闭") + "</span>");
    }
    if (caps.includes("brightness")) {
      const value = devicePercent(device);
      parts.push('<span class="state-chip' + (value > 0 ? " is-on" : "") + '">'
        + (domain === "fan" ? "风速" : "亮度") + " <b>" + value + "%</b></span>");
    }
    if (caps.includes("lock")) {
      const locked = Boolean(device.locked);
      parts.push('<span class="state-chip' + (locked ? " is-on" : "") + '">'
        + '<i class="dot"></i>门锁 <b>' + (locked ? "已锁" : "未锁") + "</b></span>");
    }
    if (!deviceIsOnline(device)) {
      parts.push('<span class="state-chip">离线</span>');
    }
    return parts.length ? parts.join("") : '<span class="state-chip">只读</span>';
  }

  function deviceAvatar(domain, on) {
    const symbol = domain === "light" ? "i-bulb"
      : domain === "lock" ? "i-lock"
      : domain === "fan" ? "i-fan"
      : "i-plug";
    return '<span class="device-avatar' + (on ? " on" : "") + '" data-domain="'
      + esc(domain) + '"><svg class="icon" aria-hidden="true"><use href="#'
      + symbol + '"></use></svg></span>';
  }

  function deviceBrightnessControl(device) {
    const caps = device.capabilities || [];
    if (!caps.includes("brightness")) return "";
    const value = devicePercent(device);
    const choices = deviceSpeedChoices(device);
    if (choices.length > 0) {
      const window = Math.max(5, 100 / choices.length / 2);
      return '<div class="speed-row">' + choices.map((choice) => {
        const active = Math.abs(value - choice.percent) <= window;
        return '<button class="btn device-speed' + (active ? " active" : "")
          + '" data-percent="' + choice.percent + '" type="button" aria-pressed="'
          + active + '">' + esc(choice.label) + "</button>";
      }).join("") + "</div>";
    }
    const isFan = deviceDomain(device) === "fan";
    const step = deviceStep(device);
    return '<label class="slider-row">'
      + '<input class="device-brightness" type="range" min="0" max="100" step="' + step
      + '" value="' + value + '" style="--pct:' + value + '%" aria-label="'
      + (isFan ? "风速" : "亮度") + '">'
      + "<output>" + value + "%</output></label>";
  }

  function deviceCardHtml(device) {
    const caps = device.capabilities || [];
    const domain = deviceDomain(device);
    const online = deviceIsOnline(device);
    const on = Boolean(device.power);
    const name = device.name || device.device_id;
    const powerSwitch = caps.includes("power")
      ? '<button class="device-power power-switch" type="button" role="switch"'
        + ' aria-checked="' + on + '" data-on="' + (on ? "0" : "1") + '" title="'
        + (on ? "关闭" : "打开") + '" aria-label="' + (on ? "关闭 " : "打开 ")
        + esc(name) + '"></button>'
      : "";
    const control = deviceBrightnessControl(device);
    const sub = [DOMAIN_LABELS[domain] || domain, deviceAreaName(device)]
      .filter(Boolean).join(" · ");
    return '<article class="device-card' + (on ? " is-on" : "")
      + (online ? "" : " is-offline") + '" data-device="' + esc(device.device_id)
      + '" tabindex="0" role="group" aria-label="' + esc(name) + '">'
      + '<div class="device-head">' + deviceAvatar(domain, on)
      + '<div class="device-title"><h3 title="' + esc(name) + '">' + esc(name) + "</h3>"
      + '<div class="device-sub">' + esc(sub) + "</div></div>"
      + powerSwitch + "</div>"
      + '<div class="device-state">' + deviceStateText(device) + "</div>"
      + '<div class="device-actions">'
      + (control || (powerSwitch ? "" : '<span class="state-chip">只读</span>'))
      + "</div></article>";
  }

  function areaSort(left, right) {
    if (left === "未分配区域") return 1;
    if (right === "未分配区域") return -1;
    return left.localeCompare(right);
  }

  function areaSectionHtml(area, devices) {
    const onCount = devices.filter((device) => Boolean(device.power)).length;
    const offline = devices.filter((device) => !deviceIsOnline(device)).length;
    return '<section class="area-block">'
      + '<header class="area-head">'
      + '<span class="area-icon"><svg class="icon" aria-hidden="true">'
      + '<use href="#i-home"></use></svg></span>'
      + "<h2>" + esc(area) + "</h2>"
      + '<span class="area-count">' + devices.length + " 台</span>"
      + '<span class="area-rule"></span>'
      + (onCount > 0 ? '<span class="area-live"><b>' + onCount + "</b> 开启</span>" : "")
      + (offline > 0 ? '<span class="area-live">' + offline + " 离线</span>" : "")
      + "</header>"
      + '<div class="device-cards">' + devices.map(deviceCardHtml).join("") + "</div>"
      + "</section>";
  }

  function renderAreaFilter(areas, items) {
    const counts = new Map(areas.map((area) => [area, 0]));
    items.forEach((device) => {
      const area = deviceAreaName(device);
      counts.set(area, (counts.get(area) || 0) + 1);
    });
    $("device-area-filter").innerHTML =
      '<button class="chip' + (state.areaFilter ? "" : " active")
        + '" type="button" data-area="">全部 <b>' + items.length + "</b></button>"
      + areas.map((area) =>
        '<button class="chip' + (state.areaFilter === area ? " active" : "")
        + '" type="button" data-area="' + esc(area) + '">' + esc(area)
        + " <b>" + (counts.get(area) || 0) + "</b></button>"
      ).join("");
  }

  function renderDevices() {
    const payload = state.devices || { items: [], available: true };
    const items = payload.items || [];
    const grid = $("device-grid");
    const summary = $("device-summary");
    $("ha-setup-toggle").classList.toggle("hidden", payload.available === false);

    if (!payload.available || items.length === 0) {
      summary.innerHTML = "";
      $("device-area-filter").innerHTML = "";
      grid.classList.add("is-empty");
      grid.innerHTML = '<article class="card device-empty">'
        + '<div class="empty">' + (payload.available ? "暂无设备" : "未连接 Home Assistant") + "</div>"
        + (payload.available ? ""
          : '<button class="btn primary" data-setup-open type="button">连接 Home Assistant</button>')
        + "</article>";
      closeDeviceSheet(false);
      return;
    }
    grid.classList.remove("is-empty");

    const areas = [...new Set(items.map(deviceAreaName))].sort(areaSort);
    if (state.areaFilter && !areas.includes(state.areaFilter)) {
      state.areaFilter = "";
    }
    renderAreaFilter(areas, items);

    const filtered = state.areaFilter
      ? items.filter((device) => deviceAreaName(device) === state.areaFilter)
      : items;
    const online = filtered.filter(deviceIsOnline).length;
    const onCount = filtered.filter((device) => Boolean(device.power)).length;
    summary.innerHTML = [
      summaryTile(areas.length, "区域", ""),
      summaryTile(filtered.length, "设备", ""),
      summaryTile(online, "在线", "on"),
      summaryTile(onCount, "开启", onCount > 0 ? "on" : ""),
    ].join("");

    const grouped = new Map();
    filtered.forEach((device) => {
      const area = deviceAreaName(device);
      if (!grouped.has(area)) grouped.set(area, []);
      grouped.get(area).push(device);
    });

    if (!state.devicePointerDown) {
      const scroll = grid.scrollTop;
      grid.innerHTML = [...grouped.entries()]
        .map(([area, devices]) => areaSectionHtml(area, devices)).join("");
      grid.scrollTop = scroll;
    }
    if (state.deviceDetail) renderDeviceSheet();
  }

  let sheetReturnFocus = null;

  function openDeviceSheet(deviceId) {
    sheetReturnFocus = document.activeElement;
    state.deviceDetail = deviceId;
    $("device-sheet-backdrop").classList.remove("hidden");
    $("device-sheet").classList.remove("hidden");
    renderDeviceSheet();
    const sheet = $("device-sheet");
    if (sheet && !sheet.contains(document.activeElement)) {
      sheet.focus({ preventScroll: true });
    }
  }

  function closeDeviceSheet(restoreFocus) {
    if (!state.deviceDetail) return;
    state.deviceDetail = null;
    $("device-sheet").classList.add("hidden");
    $("device-sheet-backdrop").classList.add("hidden");
    if (restoreFocus && sheetReturnFocus && document.contains(sheetReturnFocus)) {
      sheetReturnFocus.focus({ preventScroll: true });
    }
    sheetReturnFocus = null;
  }

  function renderDeviceSheet() {
    const sheet = $("device-sheet");
    if (!state.deviceDetail) return;
    const items = (state.devices && state.devices.items) || [];
    const device = items.find((item) => item.device_id === state.deviceDetail);
    if (!device) {
      closeDeviceSheet(false);
      return;
    }
    const active = document.activeElement;
    if (state.devicePointerDown
      || (active && active.classList && active.classList.contains("sheet-brightness"))) {
      return;
    }
    const caps = device.capabilities || [];
    const domain = deviceDomain(device);
    const name = device.name || device.device_id;
    const on = Boolean(device.power);
    const online = deviceIsOnline(device);
    const hasBrightness = caps.includes("brightness");
    const value = devicePercent(device);
    const power = caps.includes("power")
      ? '<button class="device-power power-switch" type="button" role="switch"'
        + ' aria-checked="' + on + '" data-on="' + (on ? "0" : "1") + '" title="'
        + (on ? "关闭" : "打开") + '" aria-label="' + (on ? "关闭 " : "打开 ")
        + esc(name) + '"></button>'
      : "";
    let dimmer = "";
    if (hasBrightness) {
      const step = deviceStep(device);
      dimmer = '<div class="sheet-dimmer">'
        + '<div class="dim-track" style="--level:' + value + '%">'
        + '<div class="dim-fill"></div>'
        + '<input class="sheet-brightness" type="range" min="0" max="100" step="'
        + step + '" value="' + value + '" aria-label="' + (domain === "fan" ? "风速" : "亮度")
        + '"></div>'
        + '<div class="dim-read"><strong id="sheet-dim-value">' + value
        + '<span>%</span></strong><em>' + (domain === "fan" ? "风速" : "亮度") + "</em></div>"
        + "</div>"
        + '<div class="sheet-quick">' + [25, 50, 75, 100].map((percent) =>
          '<button class="btn sheet-preset" data-percent="' + percent
          + '" type="button">' + percent + "%</button>"
        ).join("") + "</div>";
    }
    const meta = [
      ["区域", deviceAreaName(device)],
      ["类型", DOMAIN_LABELS[domain] || domain],
      ["状态", online ? "在线" : "离线"],
      ["实体 ID", device.external_id || device.device_id],
    ];
    sheet.dataset.device = device.device_id;
    sheet.innerHTML = '<div class="sheet-head">' + deviceAvatar(domain, on)
      + '<div class="sheet-title"><h2 id="device-sheet-title">' + esc(name) + "</h2>"
      + '<div class="sheet-sub">' + esc([deviceAreaName(device), DOMAIN_LABELS[domain] || domain].join(" · "))
      + "</div></div>"
      + '<button class="sheet-close" data-sheet-close type="button" aria-label="关闭">×</button>'
      + "</div>"
      + '<div class="sheet-body">'
      + (power ? '<div class="sheet-power"><b>' + (on ? "已开启" : "已关闭")
        + "</b><span>电源</span>" + power + "</div>" : "")
      + dimmer
      + '<dl class="sheet-meta">' + meta.map(([key, text]) =>
        "<dt>" + key + '</dt><dd' + (key === "实体 ID" ? ' class="mono"' : "")
        + ' title="' + esc(text) + '">' + esc(text) + "</dd>"
      ).join("") + "</dl>"
      + "</div>";
  }

  function entityStateText(entity) {
    const names = {
      on: "开", off: "关", locked: "已锁", unlocked: "未锁",
      unavailable: "不可用", unknown: "未知", home: "在家", not_home: "离家",
    };
    const base = names[entity.state] || entity.state || "—";
    return entity.unit ? base + " " + entity.unit : base;
  }

  function renderEntities() {
    const payload = state.entities || { items: [], available: true };
    const items = payload.items || [];
    if (!payload.available) {
      $("entity-rows").innerHTML = emptyRow(7, "未连接 Home Assistant");
      $("entities-pager").innerHTML = "";
      return;
    }
    const filter = state.entityFilter.toLowerCase();
    const filtered = items.filter((entity) => {
      if (state.onlyControllable && !entity.controllable) return false;
      if (!filter) return true;
      return [entity.area, entity.domain, entity.name, entity.state,
        entity.entity_id, entity.device_class].join(" ").toLowerCase().includes(filter);
    });
    const ordered = filtered.slice().sort((a, b) => {
      const areaA = String(a.area || "").trim();
      const areaB = String(b.area || "").trim();
      if ((areaA !== "") !== (areaB !== "")) return areaA ? -1 : 1;
      if (areaA !== areaB) return areaA.localeCompare(areaB, "zh-Hans-CN");
      return String(a.name || a.entity_id)
        .localeCompare(String(b.name || b.entity_id), "zh-Hans-CN");
    });
    const pageData = paginateItems(ordered, "entities", $("entity-table-wrap"), 42);
    const rows = pageData.rows;
    $("entity-rows").innerHTML = rows.length === 0
      ? emptyRow(7, items.length ? "没有匹配的实体" : "暂无实体")
      : rows.map((entity) =>
        "<tr>"
        + '<td class="nowrap">' + esc(entity.area || "—") + "</td>"
        + "<td>" + badge(entity.domain || "unknown", "domain") + "</td>"
        + "<td>" + esc(entity.name || entity.entity_id) + "</td>"
        + '<td class="nowrap">' + esc(entityStateText(entity)) + "</td>"
        + '<td class="sub">' + esc(entity.device_class || "—") + "</td>"
        + "<td>" + (entity.controllable
          ? '<span class="badge"><i class="badge-dot tone-good"></i>可控</span>'
          : '<span class="sub">只读</span>') + "</td>"
        + '<td class="id" title="' + esc(entity.entity_id) + '">' + esc(entity.entity_id) + "</td>"
        + "</tr>"
      ).join("");
    $("entities-pager").innerHTML = pagerHtml("entities", pageData.page, pageData.pages,
      pageData.total, "个");
  }

  async function loadDevices(refresh) {
    const data = await api("/api/devices" + (refresh ? "?refresh=1" : ""));
    state.devices = data;
    renderDevices();
    return data;
  }

  async function loadEntities(refresh, force, seq) {
    if (!force && state.entities && Date.now() - state.entitiesAt < 8000) {
      renderEntities();
      return;
    }
    const data = await api("/api/ha/entities" + (refresh ? "?refresh=1" : ""));
    if (seq !== undefined && seq !== state.loadSeq) return;
    state.entities = data;
    state.entitiesAt = Date.now();
    renderEntities();
  }

  let setupReturnFocus = null;
  function showSetup(show) {
    if (!show) {
      closeSetup();
      return;
    }
    setupReturnFocus = document.activeElement;
    $("setup-backdrop").classList.remove("hidden");
    $("setup-modal").classList.remove("hidden");
    $("ha-setup-status").textContent = "";
    $("ha-setup-status").classList.remove("error");
    $("ha-url").focus();
  }

  function closeSetup() {
    if ($("setup-modal").classList.contains("hidden")) return;
    $("setup-backdrop").classList.add("hidden");
    $("setup-modal").classList.add("hidden");
    const target = setupReturnFocus;
    setupReturnFocus = null;
    const fallback = target && document.contains(target)
      ? target
      : document.querySelector("#device-grid [data-setup-open]")
        || document.getElementById("ha-setup-toggle");
    if (fallback && document.contains(fallback) && typeof fallback.focus === "function") {
      fallback.focus();
    }
  }

  function renderTabError(tab, error) {
    const message = error.message;
    if (tab === "tasks" || tab === "audit" || tab === "commands"
      || tab === "sessions" || tab === "memory" || tab === "visual") {
      const list = state.lists[tab];
      list.loaded = true;
      list.available = false;
      list.rows = [];
      list.error = message;
      if (RERENDER[tab]) RERENDER[tab]();
    } else if (tab === "health" || tab === "agents" || tab === "knowledge"
      || tab === "display" || tab === "prompts" || tab === "metrics"
      || tab === "assets" || tab === "storage") {
      const holder = $(tab + "-notice");
      if (holder) {
        holder.innerHTML = '<div class="notice error">加载失败：' + esc(message) + "</div>";
      }
    } else if (tab === "tests") {
      state.tests = {
        available: false, directory: "", reason: "request_failed",
        count: 0, reports: [], message,
      };
      renderTests();
    } else if (tab === "devices") {
      state.devices = { available: false, items: [], message };
      renderDevices();
    } else if (tab === "entities") {
      state.entities = { available: false, items: [], message };
      renderEntities();
    } else if (tab === "settings") {
      const status = $("assistant-status");
      status.classList.add("error");
      status.textContent = message;
    }
  }

  function friendlyError(tab, error) {
    if ((tab === "devices" || tab === "entities")
      && (error.code === "Unavailable" || /not configured|Home Assistant/i.test(error.message))) {
      return "未连接 Home Assistant";
    }
    return error.message;
  }

  async function refreshHeaderOverview() {
    try {
      applyOverviewMeta(await api("/api/overview"));
    } catch (_) {
      /* tab content carries the error */
    }
  }

  const ASSISTANT_MODES = {
    local_model: {
      label: "本地模型",
      base: "http://127.0.0.1:11434/v1",
      model: "qwen2.5:7b",
    },
    remote_model: {
      label: "远程模型",
      base: "https://api.deepseek.com/anthropic",
      model: "deepseek-chat",
    },
    external_agent: {
      label: "外部 Agent",
      base: "http://127.0.0.1:8788/v1/agent",
      model: "",
    },
  };
  const ASSISTANT_DEFAULT_ENDPOINT = "http://127.0.0.1:8788/v1/agent";
  let assistantEditing = null;
  let assistantDeleting = null;
  let assistantHasBrainKey = false;
  let assistantHasExecutorKey = false;
  let assistantReturnFocus = null;

  function setAssistantPill(text, tone) {
    const pill = $("assistant-pill");
    const dot = pill.querySelector(".status-dot");
    dot.className = "status-dot" + (tone ? " " + tone : "");
    pill.lastElementChild.textContent = text;
  }

  function assistantBook() {
    return state.assistantSettings || { profiles: [], selected: "" };
  }

  function assistantProfileById(id) {
    return (assistantBook().profiles || []).find((p) => p.id === id) || null;
  }

  function assistantSelected() {
    return assistantProfileById(assistantBook().selected);
  }

  function updateAssistantPill() {
    const selected = assistantSelected();
    if (!selected) {
      setAssistantPill("缺少助手服务", "bad");
      return;
    }
    setAssistantPill(selected.configured ? "已配置" : "缺少助手服务",
      selected.configured ? "on" : "bad");
  }

  function assistantCardHtml(profile) {
    const selected = profile.id === assistantBook().selected;
    const conf = ASSISTANT_MODES[profile.mode] || ASSISTANT_MODES.remote_model;
    const brain = profile.mode === "external_agent"
      ? "外部 Agent"
      : conf.label + (profile.model ? " · " + profile.model : "");
    const executor = profile.executor === "claude_code"
      ? "Claude Code · 本机全权" : "内置 · 仅设备";
    const pill = selected
      ? '<span class="pill"><span class="status-dot on"></span><span>使用中</span></span>'
      : (profile.configured ? ""
        : '<span class="pill"><span class="status-dot bad"></span><span>待配置</span></span>');
    const keyRow = profile.needs_key
      ? '<div class="row"><span>密钥</span><b>'
        + (profile.has_key ? "已保存"
          : (profile.credential_lost ? "已丢失，请重新填写" : "未保存"))
        + "</b></div>"
      : "";
    return '<article class="profile-card' + (selected ? " selected" : "")
      + '" data-id="' + esc(profile.id) + '" tabindex="0">'
      + '<div class="profile-card-head"><h3>' + esc(profile.name) + "</h3>"
      + pill + "</div>"
      + '<div class="profile-meta">'
      + '<div class="row"><span>大脑</span><b title="' + esc(brain) + '">'
      + esc(brain) + "</b></div>"
      + '<div class="row"><span>执行器</span><b>' + esc(executor) + "</b></div>"
      + keyRow + "</div>"
      + '<div class="profile-actions">'
      + '<button class="btn small" type="button" data-action="edit" data-id="'
      + esc(profile.id) + '">编辑</button>'
      + (selected ? ""
        : '<button class="btn small" type="button" data-action="select" data-id="'
          + esc(profile.id) + '">选用</button>')
      + '<button class="btn small" type="button" data-action="delete" data-id="'
      + esc(profile.id) + '">删除</button>'
      + "</div></article>";
  }

  function renderAssistantProfiles() {
    const box = $("assistant-profiles");
    const profiles = assistantBook().profiles || [];
    box.innerHTML = profiles.map(assistantCardHtml).join("")
      + '<button class="profile-add" type="button" data-action="create">'
      + '<span class="plus">+</span><span>新建助手</span></button>';
    updateAssistantPill();
    syncAppearanceForm();
    syncExperienceForm();
  }

  // Voice and accents describe this desktop, not a brain, so they are shown
  // separately from the profile cards.
  function syncAppearanceForm() {
    const appearance = (state.assistantSettings
      && state.assistantSettings.appearance) || {};
    const voice = $("appearance-voice");
    // The panel refreshes every 2.5 s. While the user is on any control in
    // this card, leave the local choice alone instead of snapping back to the
    // value the server still has.
    const editing = voice.closest(".card").contains(document.activeElement);
    if (!editing) {
      const id = appearance.voice || "zf_001";
      if (!Array.from(voice.options).some((option) => option.value === id)) {
        const option = document.createElement("option");
        option.value = id;
        option.textContent = id;
        voice.appendChild(option);
      }
      voice.value = id;
      $("appearance-subtitles").checked = appearance.subtitles === true;
      const effects = appearance.effects || {};
      $("appearance-core-glow").checked = effects.core_glow !== false;
      $("appearance-highlight-core").checked = effects.highlight_core === true;
      $("appearance-horizontal-streak").checked = effects.horizontal_streak === true;
      $("appearance-vertical-pillar").checked = effects.vertical_pillar === true;
      $("appearance-energy-rays").checked = effects.energy_rays === true;
      $("appearance-highlight-brightness").value =
        Math.round((effects.highlight_brightness ?? 1) * 100);
      $("appearance-highlight-size").value =
        Math.round((effects.highlight_size ?? 1) * 100);
    }
    syncHighlightTuning();
  }

  // The two sliders belong to the highlight core; keep them in step with the
  // checkbox and show their percentage as they move.
  function syncHighlightTuning() {
    const enabled = $("appearance-highlight-core").checked;
    const box = $("appearance-highlight-tuning");
    box.classList.toggle("disabled", !enabled);
    for (const [id, valueId] of [
      ["appearance-highlight-brightness", "appearance-highlight-brightness-value"],
      ["appearance-highlight-size", "appearance-highlight-size-value"],
    ]) {
      $(id).disabled = !enabled;
      $(valueId).textContent = $(id).value + "%";
    }
  }

  function bindHighlightTuning() {
    $("appearance-highlight-core").addEventListener("change", syncHighlightTuning);
    for (const id of ["appearance-highlight-brightness",
                      "appearance-highlight-size"]) {
      $(id).addEventListener("input", syncHighlightTuning);
    }
  }

  let appearanceSaveTimer = 0;
  let appearanceSaving = false;
  let appearancePending = false;

  // Appearance has no save button: every change is persisted as it happens.
  // Sliders are coalesced, everything else saves immediately. A save that
  // arrives while another is in flight re-runs once when it finishes.
  async function saveAppearance() {
    if (appearanceSaving) {
      appearancePending = true;
      return;
    }
    appearanceSaving = true;
    try {
      const data = await postControl("/api/assistant/settings", {
        action: "appearance",
        voice: $("appearance-voice").value,
        subtitles: $("appearance-subtitles").checked,
        effects: {
          core_glow: $("appearance-core-glow").checked,
          highlight_core: $("appearance-highlight-core").checked,
          highlight_brightness: Number($("appearance-highlight-brightness").value) / 100,
          highlight_size: Number($("appearance-highlight-size").value) / 100,
          horizontal_streak: $("appearance-horizontal-streak").checked,
          vertical_pillar: $("appearance-vertical-pillar").checked,
          energy_rays: $("appearance-energy-rays").checked,
        },
      }, 12000);
      state.assistantSettings = data;
      renderAssistantProfiles();
      toast("外观已保存");
    } catch (error) {
      toast(error.message, true);
    } finally {
      appearanceSaving = false;
      if (appearancePending) {
        appearancePending = false;
        saveAppearance();
      }
    }
  }

  function scheduleAppearanceSave(delay) {
    clearTimeout(appearanceSaveTimer);
    appearanceSaveTimer = setTimeout(saveAppearance, delay);
  }

  function bindAppearanceAutoSave() {
    for (const id of ["appearance-voice", "appearance-subtitles",
                      "appearance-core-glow", "appearance-highlight-core",
                      "appearance-horizontal-streak",
                      "appearance-vertical-pillar",
                      "appearance-energy-rays"]) {
      $(id).addEventListener("change", () => saveAppearance());
    }
    for (const id of ["appearance-highlight-brightness",
                      "appearance-highlight-size"]) {
      $(id).addEventListener("input", () => scheduleAppearanceSave(450));
    }
  }

  // 回答结束后 is desktop policy, shared through the same settings book as
  // appearance. The desktop echoes the revision it has actually applied, so
  // the console can tell "已生效" from "saved, applies on next connection"
  // instead of assuming a window is open.
  function syncExperienceForm(force) {
    const experience = (state.assistantSettings
      && state.assistantSettings.experience) || {};
    const exploration = experience.exploration || {};
    const mode = experience.post_answer_mode === "exploration"
      ? "exploration" : "standard";
    const card = $("experience-card");
    if (force || !card.contains(document.activeElement)) {
      $("post-answer-standard").checked = mode === "standard";
      $("post-answer-exploration").checked = mode === "exploration";
      $("post-answer-collision").checked =
        exploration.collision_enabled !== false;
      $("post-answer-invert-y").checked = exploration.invert_y === true;
    }
    $("exploration-tuning").classList.toggle("disabled", mode !== "exploration");

    const applied = experience.applied || {};
    const pill = $("experience-pill");
    const dot = pill.querySelector(".status-dot");
    const status = $("experience-status");
    if (applied.desktop_connected && applied.applied) {
      dot.className = "status-dot on";
      pill.lastElementChild.textContent = "已生效";
      status.textContent = "";
    } else if (!applied.desktop_connected) {
      dot.className = "status-dot";
      pill.lastElementChild.textContent = "等待桌面端";
      status.textContent = "设置已保存，桌面端下次连接时生效。";
    } else {
      dot.className = "status-dot off";
      pill.lastElementChild.textContent = "应用中";
      status.textContent = "已发送到桌面端，正在应用。";
    }
  }

  let experienceSaving = false;

  async function saveExperience() {
    if (experienceSaving) return;
    experienceSaving = true;
    const mode = $("post-answer-exploration").checked
      ? "exploration" : "standard";
    try {
      const data = await postControl("/api/assistant/settings", {
        action: "experience",
        post_answer_mode: mode,
        exploration: {
          enabled: mode === "exploration",
          collision_enabled: $("post-answer-collision").checked,
          invert_y: $("post-answer-invert-y").checked,
        },
      }, 12000);
      state.assistantSettings = data;
      renderAssistantProfiles();
      toast(mode === "exploration" ? "已切换为自由探索模式" : "已切换为标准待机模式");
    } catch (error) {
      toast(error.message, true);
      // Snap the radios back to what the server still has.
      syncExperienceForm(true);
    } finally {
      experienceSaving = false;
    }
  }

  function bindExperienceSettings() {
    for (const id of ["post-answer-standard", "post-answer-exploration",
                      "post-answer-collision", "post-answer-invert-y"]) {
      $(id).addEventListener("change", () => saveExperience());
    }
  }

  function syncAssistantEditor() {
    const mode = $("assistant-mode").value;
    const claude = $("assistant-executor").value === "claude_code";
    const conf = ASSISTANT_MODES[mode] || ASSISTANT_MODES.remote_model;
    $("assistant-model").disabled = mode === "external_agent";
    $("assistant-model").placeholder = conf.model;
    $("assistant-base-url").placeholder = conf.base;
    $("assistant-key-field").classList.toggle("hidden",
      mode !== "remote_model");
    $("assistant-key").disabled = mode !== "remote_model";
    $("assistant-key").placeholder = assistantHasBrainKey
      ? "已保存，留空不修改" : "sk-...";
    $("assistant-executor-endpoint-field").classList.toggle("hidden", !claude);
    $("assistant-executor-key-field").classList.toggle("hidden", !claude);
    $("assistant-executor-endpoint").placeholder = ASSISTANT_DEFAULT_ENDPOINT;
    $("assistant-executor-key").placeholder = assistantHasExecutorKey
      ? "已保存，留空不修改" : "可选";
    $("assistant-clear-executor-key-row").classList.toggle("hidden",
      !claude || !assistantHasExecutorKey);
    $("assistant-executor-hint").textContent = claude
      ? "Claude Code 以完全权限运行在这台 Mac 上：可执行系统命令、读写文件、"
        + "安装与调度定时任务；设备写入仍经过 Klina 的策略、写门与审计。"
      : "内置执行器只能控制已接入的智能设备，不能执行系统命令或定时任务。"
        + "需要操作系统能力请选择 Claude Code。";
  }

  function openAssistantEditor(profile) {
    assistantEditing = profile;
    assistantReturnFocus = document.activeElement;
    const mode = profile && ASSISTANT_MODES[profile.mode]
      ? profile.mode : "remote_model";
    const conf = ASSISTANT_MODES[mode];
    assistantHasBrainKey = Boolean(profile && profile.has_key);
    assistantHasExecutorKey = Boolean(profile && profile.has_executor_key);
    const legacy = $("assistant-mode")
      .querySelector('option[value="external_agent"]');
    if (legacy) legacy.remove();
    if (mode === "external_agent") {
      const option = document.createElement("option");
      option.value = "external_agent";
      option.textContent = "外部 Agent";
      $("assistant-mode").appendChild(option);
    }
    $("assistant-modal-title").textContent =
      profile ? "编辑助手" : "新建助手";
    $("assistant-name").value = profile ? profile.name : "";
    $("assistant-mode").value = mode;
    $("assistant-executor").value =
      profile && profile.executor === "claude_code" ? "claude_code" : "builtin";
    $("assistant-base-url").value =
      (profile && profile.base_url) || conf.base;
    $("assistant-model").value = (profile && profile.model) || conf.model;
    $("assistant-key").value = "";
    $("assistant-executor-endpoint").value =
      (profile && profile.executor_endpoint) || ASSISTANT_DEFAULT_ENDPOINT;
    $("assistant-executor-key").value = "";
    $("assistant-clear-executor-key").checked = false;
    const status = $("assistant-modal-status");
    status.textContent = "";
    status.classList.remove("error");
    syncAssistantEditor();
    $("assistant-backdrop").classList.remove("hidden");
    $("assistant-modal").classList.remove("hidden");
    $("assistant-name").focus();
  }

  function closeAssistantEditor() {
    $("assistant-backdrop").classList.add("hidden");
    $("assistant-modal").classList.add("hidden");
    $("assistant-key").value = "";
    $("assistant-executor-key").value = "";
    assistantEditing = null;
    if (assistantReturnFocus && document.contains(assistantReturnFocus)) {
      assistantReturnFocus.focus();
    }
  }

  async function selectAssistantProfile(id) {
    if (!id) return;
    try {
      const data = await postControl(
        "/api/assistant/settings", { action: "select", id }, 12000);
      state.assistantSettings = data;
      renderAssistantProfiles();
      toast("已切换助手");
    } catch (error) {
      toast("切换失败：" + error.message, true);
    }
  }

  async function testAssistant(id) {
    // A connectivity test is a real paid model turn; never start a second
    // one while a user command is still running.
    if (state.commandBusy) return;
    const profile = assistantProfileById(id) || assistantSelected();
    if (!profile) return;
    const conf = ASSISTANT_MODES[profile.mode] || ASSISTANT_MODES.remote_model;
    const label = (profile.mode === "external_agent"
      ? "外部 Agent"
      : conf.label + (profile.model ? " " + profile.model : ""))
      + (profile.executor === "claude_code" ? " · Claude Code" : "");
    try {
      const data = await runCommand(
        "你好，请用一句话介绍你自己。", "settings", label);
      const ok = Boolean(data) && data.phase !== "failed" && data.ok !== false;
      setAssistantPill(ok ? "已连通" : "服务不可用", ok ? "on" : "bad");
    } catch (_) {
      setAssistantPill("服务不可用", "bad");
    }
  }

  async function saveAssistantProfile(testAfter) {
    const name = $("assistant-name").value.trim();
    const status = $("assistant-modal-status");
    if (!name) {
      status.classList.add("error");
      status.textContent = "请填写名称";
      $("assistant-name").focus();
      return false;
    }
    const mode = $("assistant-mode").value;
    const executor = $("assistant-executor").value;
    const claude = executor === "claude_code";
    const payload = {
      action: "save",
      name,
      mode,
      base_url: $("assistant-base-url").value.trim(),
      model: $("assistant-model").value.trim(),
      executor,
      permission: "full",
    };
    if (assistantEditing) payload.id = assistantEditing.id;
    if (mode === "remote_model") {
      const key = $("assistant-key").value.trim();
      if (key) payload.api_key = key;
    } else if (assistantHasBrainKey) {
      // The key field is hidden outside the remote model; do not leave a
      // secret attached to a brain that can no longer use it.
      payload.clear_key = true;
    }
    if (claude) {
      payload.executor_endpoint =
        $("assistant-executor-endpoint").value.trim();
      const executorKey = $("assistant-executor-key").value.trim();
      if (executorKey) payload.executor_key = executorKey;
      if ($("assistant-clear-executor-key").checked) {
        payload.clear_executor_key = true;
      }
    } else if (assistantHasExecutorKey) {
      payload.clear_executor_key = true;
    }
    const editingId = assistantEditing ? assistantEditing.id : "";
    const button = $("assistant-save");
    const test = $("assistant-test");
    button.disabled = true;
    test.disabled = true;
    status.classList.remove("error");
    status.textContent = "正在保存…";
    try {
      let data = await postControl(
        "/api/assistant/settings", payload, 12000);
      const targetId = editingId || data.selected;
      // A plain save keeps the current selection; "保存并测试" must switch to
      // the edited card first, because the daemon reads the selected profile.
      if (testAfter && targetId && data.selected !== targetId) {
        data = await postControl(
          "/api/assistant/settings", { action: "select", id: targetId }, 12000);
      }
      state.assistantSettings = data;
      closeAssistantEditor();
      renderAssistantProfiles();
      toast("助手已保存");
      if (testAfter) {
        await testAssistant(targetId);
      }
      return true;
    } catch (error) {
      status.classList.add("error");
      status.textContent = error.message;
      return false;
    } finally {
      button.disabled = false;
      test.disabled = false;
    }
  }

  function openAssistantDelete(profile) {
    assistantDeleting = profile;
    assistantReturnFocus = document.activeElement;
    $("assistant-delete-text").textContent =
      "删除「" + profile.name + "」？";
    const status = $("assistant-delete-status");
    status.textContent = "";
    status.classList.remove("error");
    $("assistant-delete-backdrop").classList.remove("hidden");
    $("assistant-delete-modal").classList.remove("hidden");
    $("assistant-delete-confirm").focus();
  }

  function closeAssistantDelete() {
    $("assistant-delete-backdrop").classList.add("hidden");
    $("assistant-delete-modal").classList.add("hidden");
    assistantDeleting = null;
    if (assistantReturnFocus && document.contains(assistantReturnFocus)) {
      assistantReturnFocus.focus();
    }
  }

  async function confirmAssistantDelete() {
    if (!assistantDeleting) return;
    const button = $("assistant-delete-confirm");
    const status = $("assistant-delete-status");
    const id = assistantDeleting.id;
    button.disabled = true;
    status.classList.remove("error");
    status.textContent = "正在删除…";
    try {
      const data = await postControl(
        "/api/assistant/settings", { action: "delete", id }, 12000);
      state.assistantSettings = data;
      closeAssistantDelete();
      renderAssistantProfiles();
      toast("助手已删除");
    } catch (error) {
      status.classList.add("error");
      status.textContent = error.message;
    } finally {
      button.disabled = false;
    }
  }

  async function loadAssistantSettings(force) {
    if (state.assistantSettings && !force) return;
    const data = await api("/api/assistant/settings");
    state.assistantSettings = data;
    renderAssistantProfiles();
  }

  function sleep(ms) {
    return new Promise((resolve) => setTimeout(resolve, ms));
  }

  async function submitTurn(utterance) {
    const accepted = await postControl(
      "/api/assistant/turn", { utterance }, 15000);
    if (!accepted.job_id) throw new Error("控制台没有返回任务编号");
    if (accepted.deduplicated) {
      // The same question is already running: wait on that job instead of
      // paying for a second identical model turn.
      showBanner("相同问题正在处理中，已连接到当前任务…", "ok");
    }
    const deadline = Date.now() + 340000;
    while (Date.now() < deadline) {
      await sleep(400);
      const data = await api("/api/assistant/turn?job_id="
        + encodeURIComponent(accepted.job_id), 10000);
      if (data.state !== "done") continue;
      if (!data.ok) {
        const message = data.error && data.error.message
          ? data.error.message
          : "缺少助手服务";
        const error = new Error(message);
        error.code = data.error ? data.error.code : "";
        throw error;
      }
      return data;
    }
    throw new Error("助手响应超时");
  }

  async function runCommand(utterance, target, label) {
    const isTest = target === "settings";
    const log = $("assistant-log");
    const send = $("command-send");
    const test = $("assistant-test");
    const heading = label ? label + " · " + utterance : utterance;
    state.commandBusy = true;
    state.controlBusy = true;
    send.disabled = true;
    test.disabled = true;
    if (isTest) {
      log.textContent = heading + "\n\n处理中…";
    } else {
      // A model or visual turn can take minutes. Without this the command
      // bar simply looks dead until the reply arrives.
      showBanner("已提交，正在思考…", "ok");
    }
    try {
      const data = await submitTurn(utterance);
      const reply = data.reply
        || (data.phase === "completed" ? "已执行。" : "");
      if (data.phase === "failed") {
        const message = data.error || "操作失败";
        if (isTest) log.textContent = heading + "\n\n" + message;
        else {
          toast("指令失败", true);
        }
      } else {
        if (isTest) {
          log.textContent = heading + "\n\n" + reply
            + "\n\n任务 " + shortId(data.task_id) + " · " + data.phase;
        } else {
          toast("指令已执行");
        }
      }
      await refreshHeaderOverview();
      return data;
    } catch (error) {
      if (isTest) {
        log.textContent = heading + "\n\n" + error.message;
      } else {
        toast(error.message, true);
      }
      throw error;
    } finally {
      state.commandBusy = false;
      state.controlBusy = false;
      send.disabled = false;
      test.disabled = false;
      if (!isTest) showBanner("");
    }
  }

  async function loadTab(tab, manual) {
    const seq = ++state.loadSeq;
    try {
      if (tab === "overview") {
        const [data, health] = await Promise.all([
          api("/api/overview"),
          api("/api/health").catch(() => null),
        ]);
        if (seq !== state.loadSeq || state.tab !== tab) return;
        renderOverview(data);
        renderRuntimeHealth(health);
        await loadRecent(seq);
        await loadOverviewAgents(seq);
      } else if (tab === "devices") {
        await loadDevices(false);
      } else if (tab === "entities") {
        await loadEntities(false, Boolean(manual), seq);
      } else if (tab === "tasks" || tab === "audit" || tab === "commands"
        || tab === "sessions" || tab === "memory") {
        const list = state.lists[tab];
        await loadServerList(tab, { reset: !list.loaded });
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "health") {
        await loadHealth();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "agents") {
        await loadAgents();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "visual") {
        await loadServerList("visual", { reset: !state.lists.visual.loaded });
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "knowledge") {
        await loadKnowledge();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "display") {
        await loadDisplay();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "prompts") {
        await loadPrompts();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "metrics") {
        await loadMetrics();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "assets") {
        await loadAssets();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "storage") {
        await loadStorage();
        if (seq !== state.loadSeq || state.tab !== tab) return;
      } else if (tab === "tests") {
        const data = await api("/api/tests");
        if (seq !== state.loadSeq || state.tab !== tab) return;
        state.tests = data;
        renderTests();
      } else if (tab === "settings") {
        await loadAssistantSettings(Boolean(manual));
      }
      if (seq !== state.loadSeq || state.tab !== tab) return;
      if (tab !== "overview") {
        await refreshHeaderOverview();
        if (seq !== state.loadSeq || state.tab !== tab) return;
        showBanner("");
      }
      state.lastRefresh = Date.now();
      updateRefreshPill();
    } catch (error) {
      if (seq !== state.loadSeq || state.tab !== tab) return;
      const friendly = friendlyError(tab, error);
      showBanner(friendly === "未连接 Home Assistant" ? "" : "加载失败：" + friendly);
      renderTabError(tab, error);
      state.lastRefresh = Date.now();
      updateRefreshPill();
    }
  }

  function updateRefreshPill() {
    if (!state.autoRefresh) {
      $("refresh-pill").textContent = "自动刷新暂停";
      return;
    }
    $("refresh-pill").textContent = state.lastRefresh
      ? "更新于 " + new Date(state.lastRefresh)
          .toLocaleTimeString("zh-CN", { hour12: false })
      : "";
  }

  function refreshIntervalFor(tab) {
    return Object.prototype.hasOwnProperty.call(REFRESH_POLICY_MS, tab)
      ? REFRESH_POLICY_MS[tab] : 0;
  }

  let autoTimer = null;
  function setAutoRefresh(on) {
    state.autoRefresh = Boolean(on);
    const button = $("auto-refresh");
    button.classList.toggle("paused", !state.autoRefresh);
    button.setAttribute("aria-checked", String(state.autoRefresh));
    $("auto-label").textContent = state.autoRefresh ? "自动刷新" : "自动刷新暂停";
    if (autoTimer) { clearInterval(autoTimer); autoTimer = null; }
    if (state.autoRefresh) {
      // One ticker checks the active page's own cadence; it never refreshes a
      // page whose interval is 0, and it stays idle while a control/preview is
      // open or an earlier request is still running.
      autoTimer = setInterval(() => {
        if (document.hidden || state.refreshing || state.controlBusy) return;
        if (document.body.classList.contains("drawer-open")
            || document.body.classList.contains("nav-open")) return;
        const interval = refreshIntervalFor(state.tab);
        if (interval <= 0) return;
        if (Date.now() - state.lastRefresh < interval) return;
        refreshCurrent(false);
      }, REFRESH_TICK_MS);
    }
    updateRefreshPill();
  }

  async function refreshCurrent(manual) {
    if (state.refreshing) return;
    state.refreshing = true;
    const button = $("refresh");
    if (manual) button.disabled = true;
    try {
      await loadTab(state.tab, manual);
    } finally {
      state.refreshing = false;
      button.disabled = false;
    }
  }

  function pageFromHash() {
    const fromHash = (location.hash || "").replace("#", "");
    return Object.prototype.hasOwnProperty.call(PAGE_META, fromHash) ? fromHash : "overview";
  }

  function selectTab(tab, updateHash) {
    const valid = Object.prototype.hasOwnProperty.call(PAGE_META, tab) ? tab : "overview";
    state.tab = valid;
    if (updateHash !== false) {
      try { history.pushState({ tab: valid }, "", "#" + valid); } catch (_) { /* ignore */ }
    }
    document.querySelectorAll(".nav-item").forEach((button) => {
      button.classList.toggle("active", button.dataset.tab === valid);
    });
    document.querySelectorAll(".pane").forEach((pane) => {
      pane.classList.toggle("active", pane.id === "pane-" + valid);
    });
    $("page-title").textContent = PAGE_META[valid];
    if (navIsOverlay()) setNavOpen(false);
    closeDrawer();
    closeSetup();
    if (valid !== "devices") closeDeviceSheet(false);
    showBanner("");
    if (valid !== "overview") refreshHeaderOverview();
    loadTab(valid, false);
  }

  let lastFocus = null;
  function openDrawer(title, sub, copyId, mode) {
    lastFocus = document.activeElement;
    $("drawer-title").textContent = title;
    $("drawer-sub").textContent = sub || "";
    $("drawer-copy").classList.toggle("hidden", !copyId);
    $("drawer").classList.toggle("wide", mode === "wide");
    $("drawer").classList.toggle("compact", mode === "compact");
    $("drawer-body").innerHTML = '<div class="empty">加载中</div>';
    $("drawer").classList.remove("hidden");
    $("drawer-backdrop").classList.remove("hidden");
    document.body.classList.add("drawer-open");
    $("drawer-close").focus();
  }

  function closeDrawer() {
    if ($("drawer").classList.contains("hidden")) return;
    state.drawer = null;
    $("drawer").classList.add("hidden");
    $("drawer").classList.remove("wide", "compact");
    $("drawer-backdrop").classList.add("hidden");
    document.body.classList.remove("drawer-open");
    if (lastFocus && typeof lastFocus.focus === "function") lastFocus.focus();
    lastFocus = null;
  }

  async function copyText(text) {
    if (!text) return;
    try {
      if (navigator.clipboard && window.isSecureContext) {
        await navigator.clipboard.writeText(text);
      } else {
        const area = document.createElement("textarea");
        area.value = text;
        area.style.position = "fixed";
        area.style.opacity = "0";
        document.body.appendChild(area);
        area.select();
        document.execCommand("copy");
        area.remove();
      }
      toast("已复制");
    } catch (_) {
      toast("复制失败", true);
    }
  }

  const TERMINAL_TASK_STATES = new Set([
    "completed", "failed", "cancelled",
  ]);

  async function fetchTaskEvents(taskId, cursor) {
    const params = new URLSearchParams();
    params.set("limit", "100");
    if (cursor) params.set("cursor", cursor);
    return api("/api/tasks/" + encodeURIComponent(taskId) + "/events?"
      + params.toString(), 15000);
  }

  async function openTask(taskId) {
    const fromTasks = (state.lists.tasks.rows || []).find((row) => row.task_id === taskId);
    const fromRecent = ((state.recentTasks || {}).items || []).find((row) => row.task_id === taskId);
    const task = fromTasks || fromRecent;
    const drawer = {
      type: "task", id: taskId, task,
      events: { rows: [], cursor: "", next: "", hasMore: false, available: true, partial: false },
      toolCalls: { rows: [], available: false, derivedFrom: "" },
    };
    state.drawer = drawer;
    openDrawer("任务详情", taskId, taskId);
    let payload;
    try {
      const results = await Promise.all([
        fetchTaskEvents(taskId, ""),
        api("/api/tasks/" + encodeURIComponent(taskId) + "/tool-calls?limit=50")
          .catch(() => null),
      ]);
      payload = results[0];
      const tools = results[1];
      if (tools && Array.isArray(tools.items)) {
        drawer.toolCalls.rows = tools.items;
        drawer.toolCalls.available = tools.available !== false;
        drawer.toolCalls.derivedFrom = tools.derived_from || "";
      }
    } catch (error) {
      if (state.drawer === drawer) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：' + esc(error.message) + "</div>";
      }
      return;
    }
    if (state.drawer !== drawer) return;
    drawer.events.rows = payload.events || [];
    drawer.events.available = payload.available !== false;
    drawer.events.partial = Boolean(payload.partial_history);
    const page = payload.page || {};
    drawer.events.hasMore = Boolean(page.has_more);
    drawer.events.next = page.next_cursor || "";
    renderTaskDrawer();
  }

  function renderTaskDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "task") return;
    const task = drawer.task;
    let html = "";
    if (task) {
      const rows = [
        ["状态", badge(task.status)],
        ["请求", esc(task.request_text)],
        ["Agent", esc(task.agent_id || "—")],
        ["尝试次数", esc(task.attempts)],
        ["创建", esc(fmtTime(task.created_at))],
        ["更新", esc(fmtTime(task.updated_at))],
      ];
      if (task.selection) rows.push(["选择理由", esc(task.selection)]);
      if (task.reply) rows.push(["回复", esc(task.reply)]);
      const errorMessage = String(task.error_message || "").trim();
      const errorCode = String(task.error_code || "").trim();
      const hasError = errorMessage.length > 0
        || (errorCode.length > 0 && !/^(unknown|none)$/i.test(errorCode));
      if (hasError) {
        rows.push(["错误", esc([errorCode, errorMessage].filter(Boolean).join(" · "))]);
      }
      html = '<h3>概要</h3><dl class="kv">'
        + rows.map((row) => "<dt>" + row[0] + "</dt><dd>" + row[1] + "</dd>").join("")
        + "</dl>";
      if (!TERMINAL_TASK_STATES.has(String(task.status))) {
        html += '<div class="toolbar" style="padding:8px 0">'
          + '<button class="btn danger" type="button" data-task-cancel="'
          + esc(drawer.id) + '">取消任务</button>'
          + '<span class="pager-total">只请求取消；最终状态以任务表重新读取为准，'
          + "不提供 Bridge 回执或信号细节。</span></div>";
      }
      if (String(task.status) === "recovery_required") {
        // The daemon only recovers unfinished tasks at startup. Per-task
        // recovery needs a new typed IPC command, so the affordance is shown
        // disabled with the real reason instead of a button that would fail.
        html += noticeBox("warn",
          "该任务在进程中断后需要恢复。任务与事件仍保留，但当前 Daemon 没有按任务恢复命令，"
          + "恢复只能在下次启动时按既定策略处理。")
          + '<div class="toolbar" style="padding:0 0 8px">'
          + '<button class="btn" type="button" disabled'
          + ' title="恢复需要新的 Daemon 命令，当前协议未实现">'
          + "恢复任务（协议未实现）</button>"
          + '<span class="pager-total">不提供重试或伪造完成；状态以任务表为准。</span>'
          + "</div>";
      }
      if (task.session_id) {
        html += '<div class="toolbar" style="padding:0 0 6px">'
          + '<button class="btn small" type="button" data-open-session="'
          + esc(task.session_id) + '">查看会话</button></div>';
      }
    }
    const tools = drawer.toolCalls;
    if (tools.available && tools.rows.length > 0) {
      html += "<h3>工具调用 · " + tools.rows.length + "</h3>";
      if (tools.derivedFrom) {
        html += '<div class="notice">来源：' + esc(tools.derivedFrom) + "</div>";
      }
      html += '<div class="table-wrap nested"><table>'
        + '<colgroup><col style="width:150px"><col style="width:80px"><col style="width:90px"><col></colgroup>'
        + '<thead><tr><th>工具</th><th class="nowrap">结果</th><th class="nowrap">耗时</th><th>调用 ID</th></tr></thead><tbody>'
        + tools.rows.map((call) =>
          '<tr><td class="tool" title="' + esc(call.tool_id) + '">'
          + esc(call.tool_id) + "</td><td>" + badge(call.outcome)
          + '</td><td class="mono">' + (call.duration_ms === null
            || call.duration_ms === undefined ? "—" : esc(call.duration_ms) + " ms")
          + '</td><td class="id" title="' + esc(call.tool_call_id) + '">'
          + esc(shortId(call.tool_call_id)) + "</td></tr>").join("")
        + "</tbody></table></div>";
    }
    const events = drawer.events;
    if (!events.available) {
      html += '<h3>事件</h3><div class="empty">事件表不可用</div>';
    } else if (events.rows.length === 0) {
      html += '<h3>事件</h3><div class="empty">暂无事件</div>';
    } else {
      html += "<h3>事件 · " + events.rows.length + (events.hasMore ? "+" : "") + "</h3>";
      html += '<div class="timeline">';
      html += events.rows.map((event) =>
        '<div class="event"><div class="event-head">' + badge(event.kind)
        + '<span class="time">#' + esc(event.sequence) + " · " + esc(fmtTime(event.created_at))
        + "</span></div>" + payloadBlock(event.payload_json) + "</div>").join("");
      html += "</div>";
      if (events.hasMore) {
        html += '<div class="toolbar" style="padding:8px 0">'
          + '<button class="btn small" type="button" data-drawer-more="events">加载更多事件</button></div>';
      }
    }
    $("drawer-body").innerHTML = html;
  }

  async function loadMoreTaskEvents() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "task" || !drawer.events.hasMore) return;
    const button = $("drawer-body").querySelector('[data-drawer-more="events"]');
    if (button) button.disabled = true;
    try {
      const payload = await fetchTaskEvents(drawer.id, drawer.events.next);
      if (state.drawer !== drawer) return;
      drawer.events.rows = drawer.events.rows.concat(payload.events || []);
      const page = payload.page || {};
      drawer.events.hasMore = Boolean(page.has_more);
      drawer.events.next = page.next_cursor || "";
      renderTaskDrawer();
    } catch (error) {
      toast("加载事件失败：" + error.message, true);
      if (button) button.disabled = false;
    }
  }

  function confirmAction(title, text, label, onConfirm) {
    $("confirm-title").textContent = title;
    $("confirm-text").textContent = text;
    $("confirm-ok").textContent = label || "确认";
    $("confirm-ok").classList.toggle("danger", true);
    $("confirm-backdrop").classList.remove("hidden");
    $("confirm-modal").classList.remove("hidden");
    confirmCallback = onConfirm;
    $("confirm-ok").focus();
  }

  let confirmCallback = null;
  function closeConfirm() {
    confirmCallback = null;
    $("confirm-backdrop").classList.add("hidden");
    $("confirm-modal").classList.add("hidden");
  }

  async function cancelTask(taskId) {
    try {
      const result = await postControl(
        "/api/tasks/" + encodeURIComponent(taskId) + "/cancel", {}, 20000);
      toast("已请求取消：" + fmtTime(result.requested_at_ms));
      await loadServerList("tasks", {});
      if (state.drawer && state.drawer.type === "task"
        && state.drawer.id === taskId) {
        const fresh = await api("/api/tasks?limit=5&q="
          + encodeURIComponent(taskId)).catch(() => null);
        const match = fresh && Array.isArray(fresh.items)
          ? fresh.items.find((item) => item.task_id === taskId) : null;
        if (match) state.drawer.task = match;
        renderTaskDrawer();
      }
      refreshHeaderOverview();
    } catch (error) {
      toast("取消失败：" + error.message, true);
    }
  }

  async function openCommand(commandId) {
    state.drawer = { type: "command", id: commandId };
    openDrawer("命令详情", commandId, commandId);
    let data;
    try {
      data = await api("/api/commands/" + encodeURIComponent(commandId));
    } catch (error) {
      if (state.drawer && state.drawer.id === commandId) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：' + esc(error.message) + "</div>";
      }
      return;
    }
    if (!state.drawer || state.drawer.id !== commandId) return;
    const command = data.command || {};
    const rows = [
      ["工具", esc(command.tool_id)],
      ["状态", badge(command.state)],
      ["尝试次数", esc(command.attempt_count)],
      ["Schema", esc(command.schema_version)],
      ["任务 ID", '<span class="mono">' + esc(command.task_id) + "</span>"],
      ["会话 ID", '<span class="mono">' + esc(command.session_id) + "</span>"],
      ["幂等键", '<span class="mono">' + esc(command.idempotency_key) + "</span>"],
      ["指纹", '<span class="mono">' + esc(command.request_fingerprint) + "</span>"],
      ["创建", esc(fmtTime(command.created_at))],
      ["更新", esc(fmtTime(command.updated_at))],
    ];
    if (command.last_message) rows.push(["最后消息", esc(command.last_message)]);
    if (command.last_detail) rows.push(["最后详情", esc(command.last_detail)]);
    let html = '<h3>概要</h3><dl class="kv">'
      + rows.map((row) => "<dt>" + row[0] + "</dt><dd>" + row[1] + "</dd>").join("") + "</dl>";
    html += "<h3>规范化参数</h3>" + payloadBlock(command.arguments_json);
    const attempts = data.attempts || [];
    if (attempts.length) {
      html += '<h3>尝试 · ' + attempts.length + '</h3><div class="table-wrap nested"><table>'
        + '<thead><tr><th class="nowrap">#</th><th class="nowrap">状态</th>'
        + '<th class="nowrap">证据</th><th>消息</th></tr></thead><tbody>';
      html += attempts.map((attempt) =>
        '<tr><td class="mono">' + esc(attempt.attempt_no) + "</td><td>" + badge(attempt.state) + "</td>"
        + '<td class="sub">' + (attempt.entered_sending ? "entered_sending " : "")
        + (attempt.bytes_written ? "bytes_written " : "")
        + (attempt.provably_unsent ? "provably_unsent " : "")
        + (attempt.verified ? "verified" : "") + "</td>"
        + "<td>" + esc(attempt.message || "—")
        + (attempt.detail ? '<div class="sub">' + esc(attempt.detail) + "</div>" : "") + "</td></tr>").join("");
      html += "</tbody></table></div>";
    }
    const audits = data.audit || [];
    if (audits.length) {
      html += "<h3>审计</h3>";
      html += audits.map((row) =>
        '<div class="message ' + (row.phase === "prepared" ? "user" : "assistant") + '">'
        + '<div class="message-head">' + badge(row.phase, "phase")
        + '<span class="mono">' + esc(row.tool_id) + "</span>"
        + "<span>" + esc(fmtTime(row.created_at)) + "</span></div>"
        + '<div class="text">' + esc(row.summary) + (row.detail ? "\n" + esc(row.detail) : "") + "</div></div>").join("");
    }
    $("drawer-body").innerHTML = html;
  }

  async function fetchSessionMessages(sessionId, cursor) {
    const params = new URLSearchParams();
    params.set("limit", "100");
    if (cursor) params.set("cursor", cursor);
    return api("/api/sessions/" + encodeURIComponent(sessionId)
      + "/messages?" + params.toString(), 15000);
  }

  async function openSession(sessionId) {
    const session = (state.lists.sessions.rows || []).find((row) => row.session_id === sessionId);
    const drawer = {
      type: "session", id: sessionId, session,
      messages: { rows: [], next: "", hasMore: false, available: true, partial: false },
    };
    state.drawer = drawer;
    openDrawer("会话详情", (session && session.title ? session.title + " · " : "") + sessionId, sessionId, "wide");
    let data;
    try {
      data = await fetchSessionMessages(sessionId, "");
    } catch (error) {
      if (state.drawer === drawer) {
        $("drawer-body").innerHTML = '<div class="empty">加载失败：' + esc(error.message) + "</div>";
      }
      return;
    }
    if (state.drawer !== drawer) return;
    drawer.messages.rows = data.messages || [];
    drawer.messages.available = data.available !== false;
    drawer.messages.partial = Boolean(data.partial_history);
    const page = data.page || {};
    drawer.messages.hasMore = Boolean(page.has_more);
    drawer.messages.next = page.next_cursor || "";
    renderSessionDrawer();
  }

  function renderSessionDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "session") return;
    const session = drawer.session;
    let html = "";
    if (session) {
      html += '<dl class="kv"><dt>会话 ID</dt><dd class="mono">' + esc(session.session_id) + "</dd>"
        + "<dt>消息数</dt><dd>" + esc(session.message_count) + "</dd>"
        + "<dt>创建</dt><dd>" + esc(fmtTime(session.created_at)) + "</dd>"
        + "<dt>更新</dt><dd>" + esc(fmtTime(session.updated_at)) + "</dd></dl>"
        + '<div class="assistant-actions">'
        + '<input class="input" id="session-title-input" maxlength="120"'
        + ' value="' + esc(session.title || "") + '" aria-label="会话标题">'
        + '<button class="btn primary" id="session-title-save" type="button">保存标题</button>'
        + '<span class="pager-total" id="session-title-state"></span></div>'
        + '<div class="notice">会话归档与标签尚未纳入数据模型（sessions 表无对应字段），'
        + "本页只提供标题编辑。</div>";
    }
    const messages = drawer.messages.rows;
    if (!drawer.messages.available) {
      html += '<h3>消息</h3><div class="empty">消息表不可用</div>';
    } else if (messages.length === 0) {
      html += '<h3>消息</h3><div class="empty">暂无消息</div>';
    } else {
      html += "<h3>消息 · " + messages.length + (drawer.messages.hasMore ? "+" : "") + "</h3>";
      html += messages.map((message) =>
        '<div class="message ' + esc(message.role) + '">'
        + '<div class="message-head">' + badge(message.role, "role")
        + '<span class="mono">' + esc(shortId(message.turn_id)) + "</span>"
        + "<span>" + esc(fmtTime(message.created_at)) + "</span></div>"
        + '<div class="text">' + esc(message.text) + "</div></div>").join("");
      if (drawer.messages.hasMore) {
        html += '<div class="toolbar" style="padding:8px 0">'
          + '<button class="btn small" type="button" data-drawer-more="messages">加载更多消息</button></div>';
      }
    }
    $("drawer-body").innerHTML = html;
  }

  async function renameSessionFromDrawer() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "session" || !drawer.session) return;
    const input = $("session-title-input");
    const stateLabel = $("session-title-state");
    const title = (input.value || "").trim();
    if (!title) {
      toast("会话标题不能为空", true);
      return;
    }
    const button = $("session-title-save");
    button.disabled = true;
    stateLabel.textContent = "保存中…";
    try {
      await postControl("/api/sessions/" + encodeURIComponent(drawer.id)
        + "/title", { title });
      drawer.session.title = title;
      const rows = state.lists.sessions.rows || [];
      const row = rows.find((entry) => entry.session_id === drawer.id);
      if (row) row.title = title;
      renderSessions();
      $("drawer-sub").textContent = title + " · " + drawer.id;
      stateLabel.textContent = "已保存";
      toast("会话标题已更新");
    } catch (error) {
      stateLabel.textContent = "保存失败";
      toast(error.message, true);
    } finally {
      button.disabled = false;
    }
  }

  async function loadMoreSessionMessages() {
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "session" || !drawer.messages.hasMore) return;
    const button = $("drawer-body").querySelector('[data-drawer-more="messages"]');
    if (button) button.disabled = true;
    try {
      const data = await fetchSessionMessages(drawer.id, drawer.messages.next);
      if (state.drawer !== drawer) return;
      drawer.messages.rows = drawer.messages.rows.concat(data.messages || []);
      const page = data.page || {};
      drawer.messages.hasMore = Boolean(page.has_more);
      drawer.messages.next = page.next_cursor || "";
      renderSessionDrawer();
    } catch (error) {
      toast("加载消息失败：" + error.message, true);
      if (button) button.disabled = false;
    }
  }

  const RERENDER = {
    tasks: renderTasks,
    audit: renderAudit,
    commands: renderCommands,
    sessions: renderSessions,
    memory: renderMemory,
    visual: renderVisual,
    prompts: renderPrompts,
    metrics: renderMetrics,
    knowledge: renderKnowledge,
    health: renderHealth,
    agents: renderAgents,
    display: renderDisplay,
    assets: renderAssets,
    storage: renderStorage,
    tests: renderTests,
    entities: renderEntities,
    devices: renderDevices,
  };

  // ------------------------------------------------------------------ wiring
  document.querySelectorAll(".nav-item").forEach((button) => {
    button.addEventListener("click", () => selectTab(button.dataset.tab));
  });

  $("refresh").addEventListener("click", () => refreshCurrent(true));
  $("auto-refresh").addEventListener("click", () => setAutoRefresh(!state.autoRefresh));
  $("banner-close").addEventListener("click", () => {
    dismissedBanner = $("banner-text").textContent;
    $("banner").classList.add("hidden");
  });

  $("command-form").addEventListener("submit", async (event) => {
    event.preventDefault();
    const input = $("command-input");
    const utterance = input.value.trim();
    if (!utterance || state.commandBusy) return;
    try {
      await runCommand(utterance);
      input.value = "";
    } catch (_) {
      /* the toast carries the failure and the text stays for retry */
    }
  });

  $("assistant-mode").addEventListener("change", () => {
    const mode = $("assistant-mode").value;
    const conf = ASSISTANT_MODES[mode] || ASSISTANT_MODES.remote_model;
    $("assistant-base-url").value = conf.base;
    $("assistant-model").value = conf.model;
    if (mode !== "remote_model"
      && $("assistant-executor").value === "claude_code") {
      $("assistant-executor").value = "builtin";
    }
    syncAssistantEditor();
  });
  $("assistant-executor").addEventListener("change", () => {
    if ($("assistant-executor").value === "claude_code"
      && $("assistant-mode").value !== "remote_model") {
      $("assistant-mode").value = "remote_model";
      $("assistant-base-url").value = ASSISTANT_MODES.remote_model.base;
      $("assistant-model").value = ASSISTANT_MODES.remote_model.model;
    }
    syncAssistantEditor();
  });
  $("assistant-clear-executor-key").addEventListener("change", () => {
    if ($("assistant-clear-executor-key").checked) {
      $("assistant-executor-key").value = "";
    }
  });
  $("assistant-save").addEventListener("click", () => {
    if (!state.commandBusy) saveAssistantProfile(false);
  });
  $("assistant-test").addEventListener("click", () => {
    if (!state.commandBusy) saveAssistantProfile(true);
  });
  bindHighlightTuning();
  bindAppearanceAutoSave();
  bindExperienceSettings();
  $("assistant-cancel").addEventListener("click", closeAssistantEditor);
  $("assistant-modal-close").addEventListener("click", closeAssistantEditor);
  $("assistant-backdrop").addEventListener("click", closeAssistantEditor);
  $("assistant-delete-cancel").addEventListener("click", closeAssistantDelete);
  $("assistant-delete-close").addEventListener("click", closeAssistantDelete);
  $("assistant-delete-backdrop")
    .addEventListener("click", closeAssistantDelete);
  $("assistant-delete-confirm")
    .addEventListener("click", confirmAssistantDelete);

  $("assistant-profiles").addEventListener("click", (event) => {
    if (event.target.closest(".profile-add")) {
      openAssistantEditor(null);
      return;
    }
    const button = event.target.closest("button[data-action]");
    if (button) {
      const id = button.dataset.id;
      const action = button.dataset.action;
      if (action === "edit") {
        const profile = assistantProfileById(id);
        if (profile) openAssistantEditor(profile);
      } else if (action === "select") {
        selectAssistantProfile(id);
      } else if (action === "delete") {
        const profile = assistantProfileById(id);
        if (profile) openAssistantDelete(profile);
      }
      return;
    }
    const card = event.target.closest(".profile-card");
    if (card && !card.classList.contains("selected")) {
      selectAssistantProfile(card.dataset.id);
    }
  });
  $("assistant-profiles").addEventListener("keydown", (event) => {
    if (event.key !== "Enter" && event.key !== " ") return;
    const card = event.target.closest(".profile-card");
    if (!card) return;
    event.preventDefault();
    if (!card.classList.contains("selected")) {
      selectAssistantProfile(card.dataset.id);
    }
  });

  function bindServerSearch(inputId, stateKey, listKey) {
    const input = $(inputId);
    let timer = null;
    input.addEventListener("input", () => {
      state[stateKey] = input.value;
      clearTimeout(timer);
      timer = setTimeout(() => loadServerList(listKey, { reset: true }), 280);
    });
  }

  bindServerSearch("task-search", "taskFilter", "tasks");
  bindServerSearch("command-search", "commandFilter", "commands");
  bindServerSearch("session-search", "sessionFilter", "sessions");
  bindServerSearch("memory-search", "memoryFilter", "memory");
  bindServerSearch("visual-search", "visualFilter", "visual");
  $("memory-new").addEventListener("click", () => openMemoryEditor(null));
  $("memory-export").addEventListener("click", exportMemory);
  if ($("audit-export")) {
    $("audit-export").addEventListener("click", exportAudit);
  }
  $("memory-import").addEventListener("click", () => $("memory-import-file").click());
  $("memory-import-file").addEventListener("change", (event) => {
    const file = event.target.files && event.target.files[0];
    event.target.value = "";
    if (file) importMemoryFile(file);
  });
  $("memory-purge").addEventListener("click", async () => {
    try {
      const data = await postControl("/api/memory/command",
        { op: "purge_expired" }, 15000);
      await reloadMemory();
      toast("已清理 " + (Number(data.removed) || 0) + " 条过期记忆");
    } catch (error) {
      toast("清理失败：" + error.message, true);
    }
  });
  $("memory-rows").addEventListener("click", (event) => {
    const button = event.target.closest("button[data-memory-action]");
    if (!button) return;
    const record = memoryById(button.dataset.memoryId);
    if (!record) return;
    const action = button.dataset.memoryAction;
    if (action === "edit") openMemoryEditor(record);
    else if (action === "verify") verifyMemory(record.memory_id);
    else if (action === "delete") openMemoryDelete(record);
  });
  $("memory-modal-close").addEventListener("click", closeMemoryEditor);
  $("memory-modal-cancel").addEventListener("click", closeMemoryEditor);
  $("memory-backdrop").addEventListener("click", closeMemoryEditor);
  $("memory-modal-save").addEventListener("click", saveMemory);
  $("memory-delete-close").addEventListener("click", closeMemoryDelete);
  $("memory-delete-cancel").addEventListener("click", closeMemoryDelete);
  $("memory-delete-backdrop").addEventListener("click", closeMemoryDelete);
  $("memory-delete-confirm").addEventListener("click", confirmMemoryDelete);
  bindServerSearch("audit-search", "auditFilter", "audit");
  // The advanced audit filters shipped after the first post-rewrite build;
  // guard them so an older cached index can never abort initialization.
  if ($("audit-tool")) bindServerSearch("audit-tool", "auditTool", "audit");
  if ($("audit-task")) bindServerSearch("audit-task", "auditTask", "audit");
  if ($("audit-range")) {
    $("audit-range").addEventListener("change", (event) => {
      state.auditRange = event.target.value;
      loadServerList("audit", { reset: true });
    });
  }
  $("audit-phase").addEventListener("click", (event) => {
    const button = event.target.closest("button[data-phase]");
    if (!button) return;
    state.auditPhase = button.dataset.phase;
    document.querySelectorAll("#audit-phase button").forEach((item) => {
      item.classList.toggle("active", item === button);
    });
    loadServerList("audit", { reset: true });
  });

  // M9b filters and explicit actions.
  $("visual-kind").addEventListener("change", (event) => {
    state.visualKind = event.target.value;
    loadServerList("visual", { reset: true });
  });
  $("visual-lifecycle").addEventListener("change", (event) => {
    state.visualLifecycle = event.target.value || "active";
    loadServerList("visual", { reset: true });
  });
  $("visual-reindex").addEventListener("click", () => {
    confirmAction("重建视觉索引",
      "将通过类型化 Daemon IPC 请求 bridge 的固定 reindex 操作，由 visual_library.py 单事务重建索引。重建期间列表可能显示旧索引。",
      "重建", reindexVisualProjects);
  });
  $("knowledge-search").addEventListener("input", (event) => {
    state.knowledgeFilter = event.target.value;
    renderKnowledge();
  });
  $("knowledge-type").addEventListener("change", (event) => {
    state.knowledgeType = event.target.value;
    renderKnowledge();
  });
  $("agents-refresh").addEventListener("click", async () => {
    const button = $("agents-refresh");
    button.disabled = true;
    try {
      await loadAgents();
    } catch (error) {
      toast("刷新失败：" + error.message, true);
    } finally {
      button.disabled = false;
    }
  });
  $("storage-refresh").addEventListener("click", async () => {
    const button = $("storage-refresh");
    button.disabled = true;
    try {
      await loadStorage();
    } catch (error) {
      toast("刷新失败：" + error.message, true);
    } finally {
      button.disabled = false;
    }
  });
  $("storage-check").addEventListener("click", runStorageCheck);

  $("confirm-ok").addEventListener("click", async () => {
    const callback = confirmCallback;
    closeConfirm();
    if (callback) await callback();
  });
  $("confirm-cancel").addEventListener("click", closeConfirm);
  $("confirm-close").addEventListener("click", closeConfirm);
  $("confirm-backdrop").addEventListener("click", closeConfirm);

  $("visual-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-visual]");
    if (row) openVisualProject(row.dataset.visual);
  });
  $("knowledge-cards").addEventListener("click", (event) => {
    const card = event.target.closest("[data-knowledge]");
    if (card) openKnowledgeCard(card.dataset.knowledge);
  });
  $("knowledge-archived").addEventListener("click", (event) => {
    const restore = event.target.closest("[data-knowledge-restore]");
    if (restore) restoreKnowledgeCard(restore.dataset.knowledgeRestore);
  });
  $("knowledge-new").addEventListener("click", () => openKnowledgeEditor(""));
  $("drawer-body").addEventListener("click", (event) => {
    const edit = event.target.closest("[data-knowledge-edit]");
    if (edit) {
      openKnowledgeEditor(edit.dataset.knowledgeEdit);
      return;
    }
    const archive = event.target.closest("[data-knowledge-archive]");
    if (archive) {
      archiveKnowledgeCard(archive.dataset.knowledgeArchive);
      return;
    }
    const version = event.target.closest("[data-knowledge-version]");
    if (version) {
      restoreKnowledgeVersion(version.dataset.knowledgeVersion,
        version.dataset.revision);
      return;
    }
    if (event.target.closest("#session-title-save")) {
      renameSessionFromDrawer();
    }
  });
  $("asset-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-package]");
    if (row) openAssetPackage(row.dataset.package);
  });
  $("third-party-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-third]");
    if (row) openThirdPartyAsset(Number(row.dataset.third));
  });

  $("drawer-body").addEventListener("click", (event) => {
    const cancel = event.target.closest("[data-task-cancel]");
    if (cancel) {
      const taskId = cancel.dataset.taskCancel;
      confirmAction("取消任务",
        "将经 Daemon CancelTask 请求取消该任务；bridge 回执和信号升级详情当前没有结构化持久化。最终状态以任务列表为准。",
        "取消任务", () => cancelTask(taskId));
      return;
    }
    const more = event.target.closest("[data-drawer-more]");
    if (more) {
      if (more.dataset.drawerMore === "events") loadMoreTaskEvents();
      else if (more.dataset.drawerMore === "messages") loadMoreSessionMessages();
      return;
    }
    const session = event.target.closest("[data-open-session]");
    if (session) {
      openSession(session.dataset.openSession);
      return;
    }
    const file = event.target.closest("[data-visual-file]");
    if (file) {
      loadVisualFile(file.dataset.visualFile);
      return;
    }
    const assetFile = event.target.closest("[data-asset-file]");
    if (assetFile) {
      loadAssetFile(assetFile.dataset.assetFile);
      return;
    }
    const linkedVisual = event.target.closest("[data-open-visual]");
    if (linkedVisual) {
      openVisualProject(linkedVisual.dataset.openVisual);
      return;
    }
    const lifecycle = event.target.closest("[data-visual-lifecycle]");
    if (lifecycle) {
      const action = lifecycle.dataset.visualLifecycle;
      const messages = {
        archive: "将该项目标记为已归档，默认列表不再显示。作品文件仍保留在产物目录，重建索引不会清除状态。",
        restore: "将该项目恢复为活跃项目。",
        trash: "将该项目移入回收站。作品文件仍保留，Console 没有永久删除入口。",
        restore_from_trash: "将该项目从回收站还原到移入前的状态（活跃或已归档）。",
      };
      const labels = {
        archive: "归档", restore: "恢复", trash: "移入回收站",
        restore_from_trash: "还原",
      };
      confirmAction("更改生命周期", messages[action] || "更改该项目的生命周期状态。",
        labels[action] || "继续", () => visualLifecycleAction(action, lifecycle));
      return;
    }
    const derive = event.target.closest("[data-visual-derive]");
    if (derive) {
      confirmAction("创建派生任务",
        "将通过 POST /api/assistant/turn 创建一个正常大脑回合，可能产生模型费用；新作品由 Agent 走正常 display_publish 路径发布。",
        "创建", () => deriveVisualProject(derive));
    }
  });

  $("drawer-body").addEventListener("input", (event) => {
    if (event.target.id === "visual-file-filter") {
      const drawer = state.drawer;
      if (!drawer || drawer.type !== "visual") return;
      const tree = $("visual-file-tree");
      if (!tree) return;
      const filter = event.target.value.trim().toLowerCase();
      tree.innerHTML = renderVisualFileTree(buildAssetTree(drawer.files), filter)
        || '<div class="empty-inline">没有匹配的文件</div>';
      return;
    }
    if (event.target.id !== "asset-file-filter") return;
    const drawer = state.drawer;
    if (!drawer || drawer.type !== "asset" || !drawer.detail) return;
    drawer.filter = event.target.value.trim().toLowerCase();
    const tree = $("asset-file-tree");
    if (!tree) return;
    const files = Array.isArray(drawer.detail.files) ? drawer.detail.files : [];
    const filtered = renderAssetTree(buildAssetTree(files), drawer.filter);
    tree.innerHTML = filtered || '<div class="empty-inline">没有匹配的文件</div>';
  });

  document.addEventListener("click", (event) => {
    const pagerButton = event.target.closest("[data-server-pager]");
    if (pagerButton) {
      serverPage(pagerButton.dataset.serverPager,
        Number(pagerButton.dataset.dir) || 0);
    }
  });
  document.addEventListener("change", (event) => {
    const select = event.target.closest("select[data-limit]");
    if (!select) return;
    state.listLimit = Number(select.value) || 25;
    loadServerList(select.dataset.limit, { reset: true });
  });

  $("entity-search").addEventListener("input", (event) => {
    state.entityFilter = event.target.value;
    resetPage("entities");
    renderEntities();
  });
  $("only-controllable").addEventListener("change", (event) => {
    state.onlyControllable = event.target.checked;
    resetPage("entities");
    renderEntities();
  });

  $("ha-setup-toggle").addEventListener("click", () => showSetup(true));
  $("entity-setup").addEventListener("click", () => showSetup(true));
  $("setup-close").addEventListener("click", closeSetup);
  $("setup-backdrop").addEventListener("click", closeSetup);
  $("ha-connect").addEventListener("click", async () => {
    const url = $("ha-url").value.trim();
    const token = $("ha-token").value.trim();
    const status = $("ha-setup-status");
    const button = $("ha-connect");
    status.classList.remove("error");
    if (!url || !token) {
      status.textContent = "请填写 HA 地址和长期访问令牌。";
      status.classList.add("error");
      return;
    }
    button.disabled = true;
    state.controlBusy = true;
    status.textContent = "正在保存凭据并重启守护进程…";
    try {
      const result = await postControl("/api/home/setup", { url, token }, 30000);
      $("ha-token").value = "";
      status.textContent = "";
      closeSetup();
      toast("已连接 " + result.url + "：设备 " + result.devices + "，实体 " + result.entities);
      state.entities = null;
      state.entitiesAt = 0;
      if (state.tab === "devices") await loadDevices(true);
      if (state.tab === "entities") await loadEntities(true, true);
      await refreshHeaderOverview();
    } catch (error) {
      status.textContent = "连接失败：" + error.message;
      status.classList.add("error");
    } finally {
      button.disabled = false;
      state.controlBusy = false;
    }
  });

  $("devices-refresh").addEventListener("click", async () => {
    const button = $("devices-refresh");
    button.disabled = true;
    state.controlBusy = true;
    try {
      await loadDevices(true);
      toast("已从 Home Assistant 刷新");
    } catch (error) {
      toast("刷新失败：" + friendlyError("devices", error), true);
    } finally {
      button.disabled = false;
      state.controlBusy = false;
    }
  });

  function deviceIdOf(element) {
    const card = element.closest("[data-device]");
    return card ? card.dataset.device : "";
  }

  async function applyDeviceBrightness(deviceId, percent, control) {
    if (!deviceId) return;
    const brightness = Math.round(Math.max(0, Math.min(100, Number(percent) || 0)));
    if (control) control.disabled = true;
    state.controlBusy = true;
    try {
      const result = await postControl("/api/devices/brightness", {
        device_id: deviceId,
        brightness,
      });
      toast(result.message || "已调整");
      await loadDevices(false);
    } catch (error) {
      toast("操作失败：" + friendlyError("devices", error), true);
    } finally {
      if (control) control.disabled = false;
      state.controlBusy = false;
    }
  }

  async function applyDevicePower(button) {
    const deviceId = deviceIdOf(button);
    if (!deviceId) return;
    const on = button.dataset.on === "1";
    button.disabled = true;
    state.controlBusy = true;
    try {
      const result = await postControl("/api/devices/power", {
        device_id: deviceId,
        on,
      });
      toast(result.message || (on ? "已打开" : "已关闭"));
      await loadDevices(false);
    } catch (error) {
      toast("操作失败：" + friendlyError("devices", error), true);
    } finally {
      button.disabled = false;
      state.controlBusy = false;
    }
  }

  function onDeviceInput(event) {
    const slider = event.target.closest(
      "input.device-brightness, input.sheet-brightness");
    if (!slider) return;
    state.controlBusy = true;
    const value = Math.round(Number(slider.value) || 0);
    slider.style.setProperty("--pct", value + "%");
    const output = slider.parentElement.querySelector("output");
    if (output) output.textContent = value + "%";
    const track = slider.closest(".dim-track");
    if (track) {
      track.style.setProperty("--level", value + "%");
      const read = $("sheet-dim-value");
      if (read) read.innerHTML = value + "<span>%</span>";
    }
  }

  async function onDeviceChange(event) {
    const slider = event.target.closest(
      "input.device-brightness, input.sheet-brightness");
    if (!slider) return;
    await applyDeviceBrightness(
      deviceIdOf(slider), Math.round(Number(slider.value) || 0), slider);
  }

  async function onDeviceClick(event) {
    if (event.target.closest("[data-sheet-close]")) {
      closeDeviceSheet(true);
      return;
    }
    const speed = event.target.closest("button.device-speed, button.sheet-preset");
    if (speed) {
      await applyDeviceBrightness(
        deviceIdOf(speed), Number(speed.dataset.percent), speed);
      return;
    }
    const power = event.target.closest("button.device-power");
    if (power) {
      await applyDevicePower(power);
      return;
    }
    if (event.target.closest("button, input, label, select, a")) return;
    const card = event.target.closest(".device-card[data-device]");
    if (card) openDeviceSheet(card.dataset.device);
  }

  ["device-grid", "device-sheet"].forEach((id) => {
    const container = $(id);
    container.addEventListener("input", onDeviceInput);
    container.addEventListener("change", onDeviceChange);
    container.addEventListener("click", onDeviceClick);
    container.addEventListener("pointerdown", (event) => {
      if (event.target.closest("input[type=range]")) state.devicePointerDown = true;
    });
    container.addEventListener("keydown", (event) => {
      if (event.key !== "Enter" && event.key !== " ") return;
      if (event.target.closest("button, input, label, select, a")) return;
      const card = event.target.closest(".device-card[data-device]");
      if (!card) return;
      event.preventDefault();
      openDeviceSheet(card.dataset.device);
    });
  });

  window.addEventListener("pointerup", () => {
    if (state.devicePointerDown) state.devicePointerDown = false;
  });

  $("device-area-filter").addEventListener("click", (event) => {
    const chip = event.target.closest("button[data-area]");
    if (!chip) return;
    state.areaFilter = chip.dataset.area || "";
    renderDevices();
  });

  $("device-sheet-backdrop").addEventListener("click", () => closeDeviceSheet(true));
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape" && state.deviceDetail) {
      event.preventDefault();
      closeDeviceSheet(true);
    }
  });

  document.addEventListener("click", (event) => {
    if (event.target.closest("[data-setup-open]")) {
      showSetup(true);
      return;
    }
    const pagerButton = event.target.closest("[data-pager]");
    if (pagerButton) {
      const key = pagerButton.dataset.pager;
      const direction = Number(pagerButton.dataset.dir) || 0;
      state.pages[key] = Math.max(0, (state.pages[key] || 0) + direction);
      if (RERENDER[key]) RERENDER[key]();
      return;
    }
    const go = event.target.closest("[data-goto]");
    if (go) selectTab(go.dataset.goto);
  });

  // KPI tiles are <article role="button">, so Enter/Space must be handled by
  // hand; native <button> elements already dispatch click.
  document.addEventListener("keydown", (event) => {
    if (event.key !== "Enter" && event.key !== " ") return;
    const target = event.target.closest('[role="button"][data-goto]');
    if (!target) return;
    event.preventDefault();
    selectTab(target.dataset.goto);
  });

  $("task-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-task]");
    if (row) openTask(row.dataset.task);
  });
  $("audit-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-task]");
    if (row) openTask(row.dataset.task);
  });
  $("command-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-command]");
    if (row) openCommand(row.dataset.command);
  });
  $("session-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-session]");
    if (row) openSession(row.dataset.session);
  });
  $("test-rows").addEventListener("click", (event) => {
    const row = event.target.closest("tr[data-test-index]");
    if (row) openTestReport(Number(row.dataset.testIndex));
  });
  $("recent-tasks").addEventListener("click", (event) => {
    const item = event.target.closest("[data-task]");
    if (item) openTask(item.dataset.task);
  });

  $("drawer-close").addEventListener("click", closeDrawer);
  $("drawer-backdrop").addEventListener("click", closeDrawer);
  $("drawer-copy").addEventListener("click", () => {
    if (state.drawer) copyText(state.drawer.id);
  });

  $("drawer").addEventListener("keydown", (event) => {
    if (event.key !== "Tab") return;
    const nodes = Array.from($("drawer").querySelectorAll(
      'button:not([disabled]), [href], input, select, textarea, [tabindex]:not([tabindex="-1"])'
    )).filter((element) => element.offsetParent !== null);
    if (nodes.length === 0) return;
    const first = nodes[0];
    const last = nodes[nodes.length - 1];
    if (event.shiftKey && document.activeElement === first) {
      event.preventDefault();
      last.focus();
    } else if (!event.shiftKey && document.activeElement === last) {
      event.preventDefault();
      first.focus();
    }
  });

  const SEARCH_BY_TAB = {
    entities: "entity-search",
    tasks: "task-search",
    audit: "audit-search",
    commands: "command-search",
    sessions: "session-search",
    memory: "memory-search",
  };
  document.addEventListener("keydown", (event) => {
    if (event.key === "Escape") {
      if (document.body.classList.contains("nav-open")) {
        setNavOpen(false);
        return;
      }
      if (!$("confirm-modal").classList.contains("hidden")) {
        closeConfirm();
      } else if (!$("assistant-modal").classList.contains("hidden")) {
        closeAssistantEditor();
      } else if (!$("assistant-delete-modal").classList.contains("hidden")) {
        closeAssistantDelete();
      } else if (!$("memory-modal").classList.contains("hidden")) {
        closeMemoryEditor();
      } else if (!$("memory-delete-modal").classList.contains("hidden")) {
        closeMemoryDelete();
      } else if (!$("setup-modal").classList.contains("hidden")) {
        closeSetup();
      } else {
        closeDrawer();
      }
      return;
    }
    const target = event.target;
    const tag = (target && target.tagName ? target.tagName : "").toLowerCase();
    const typing = tag === "input" || tag === "textarea" || tag === "select"
      || (target && target.isContentEditable);
    if (typing || !$("drawer").classList.contains("hidden")
      || !$("setup-modal").classList.contains("hidden")
      || !$("assistant-modal").classList.contains("hidden")
      || !$("assistant-delete-modal").classList.contains("hidden")
      || !$("memory-modal").classList.contains("hidden")
      || !$("memory-delete-modal").classList.contains("hidden")) return;
    if (event.key === "/") {
      const id = SEARCH_BY_TAB[state.tab];
      if (id) {
        event.preventDefault();
        $(id).focus();
      }
    } else if ((event.key === "r" || event.key === "R")
      && !event.metaKey && !event.ctrlKey && !event.altKey) {
      event.preventDefault();
      refreshCurrent(true);
    }
  });

  let resizeTimer = null;
  window.addEventListener("resize", () => {
    clearTimeout(resizeTimer);
    resizeTimer = setTimeout(() => {
      if (!navIsOverlay()) setNavOpen(false);
      if (RERENDER[state.tab]) RERENDER[state.tab]();
      if (state.tab === "overview" && state.recentTasks) renderRecentTasks();
    }, 140);
  });

  $("nav-toggle").addEventListener("click", () => {
    setNavOpen(!$("sidebar").classList.contains("open"));
  });
  $("nav-backdrop").addEventListener("click", () => setNavOpen(false));
  navLabels().forEach((label) => {
    label.addEventListener("click", () => toggleNavGroup(label));
  });
  const sidebarCollapseButton = $("sidebar-collapse");
  if (sidebarCollapseButton) {
    sidebarCollapseButton.addEventListener("click", () => {
      setSidebarCollapsed(
        !document.querySelector(".app").classList.contains("sidebar-collapsed"),
        true);
    });
    let sidebarWasCollapsed = false;
    try {
      sidebarWasCollapsed = localStorage.getItem(SIDEBAR_COLLAPSE_KEY) === "1";
    } catch (_) { /* storage can be unavailable */ }
    setSidebarCollapsed(sidebarWasCollapsed, false);
  }

  window.addEventListener("popstate", () => selectTab(pageFromHash(), false));
  document.addEventListener("visibilitychange", () => {
    if (!document.hidden && state.autoRefresh) refreshCurrent(false);
  });

  applyNavGroups();
  const initial = pageFromHash();
  try {
    history.replaceState({ tab: initial }, "", "#" + initial);
  } catch (_) { /* ignore */ }
  selectTab(initial, false);
  setAutoRefresh(true);
})();
