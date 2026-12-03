#!/usr/bin/env node
// Repeatable browser harness for the Console UI (M10.1).
//
// It drives the already-served Console page through the Chrome DevTools
// Protocol, checks for clipped tables / horizontal overflow / inaccessible
// navigation at the required viewports, and writes screenshots for review.
//
// No npm dependencies: Node 22+ provides fetch and WebSocket. If no Chrome is
// listening on the debug port, the harness starts a headless one and stops it
// on exit.
//
// Usage:
//   node tools/console/ui_harness.mjs [--base http://127.0.0.1:8787]
//     [--out /tmp/klina-console-ui] [--chrome <path>] [--port 9222]
//     [--tabs overview,visual,tasks] [--keep-open]

import { spawn } from "node:child_process";
import fs from "node:fs";
import os from "node:os";
import path from "node:path";

const args = process.argv.slice(2);
function arg(name, fallback) {
  const index = args.indexOf(name);
  return index >= 0 && args[index + 1] ? args[index + 1] : fallback;
}
const base = arg("--base", "http://127.0.0.1:8787").replace(/\/$/, "");
const outDir = arg("--out", path.join(os.tmpdir(), "klina-console-ui"));
const chromePath = arg("--chrome",
  "/Applications/Google Chrome.app/Contents/MacOS/Google Chrome");
const debugPort = Number(arg("--port", "9222"));
const keepOpen = args.includes("--keep-open");

const ALL_TABS = [
  "overview", "devices", "entities", "tasks", "audit", "commands",
  "health", "agents", "sessions", "memory", "visual", "knowledge",
  "display", "metrics", "assets", "storage", "tests", "settings",
];
const tabs = arg("--tabs", ALL_TABS.join(",")).split(",")
  .map((value) => value.trim()).filter(Boolean);
const viewports = [
  { width: 1280, height: 720, label: "1280x720" },
  { width: 1440, height: 900, label: "1440x900" },
  { width: 1920, height: 1080, label: "1920x1080" },
  { width: 2560, height: 1440, label: "2560x1440" },
  { width: 980, height: 720, label: "980x720" },
  { width: 760, height: 900, label: "760x900" },
];

fs.mkdirSync(outDir, { recursive: true });

async function debugJson(pathname, options) {
  const response = await fetch(`http://127.0.0.1:${debugPort}${pathname}`,
    options);
  if (!response.ok) throw new Error(`${pathname}: HTTP ${response.status}`);
  return response.json();
}

let spawnedChrome = null;
let profileDir = null;

async function ensureChrome() {
  try {
    await debugJson("/json/version");
    return;
  } catch (_) {
    if (!fs.existsSync(chromePath)) {
      throw new Error(`Chrome not found at ${chromePath}`);
    }
  }
  profileDir = fs.mkdtempSync(path.join(os.tmpdir(), "klina-ui-chrome-"));
  spawnedChrome = spawn(chromePath, [
    "--headless=new",
    `--remote-debugging-port=${debugPort}`,
    `--user-data-dir=${profileDir}`,
    "--no-first-run",
    "--disable-gpu",
    "--hide-scrollbars",
    "about:blank",
  ], { stdio: "ignore" });
  const deadline = Date.now() + 15000;
  while (Date.now() < deadline) {
    try {
      await debugJson("/json/version");
      return;
    } catch (_) {
      await new Promise((resolve) => setTimeout(resolve, 200));
    }
  }
  throw new Error("Chrome did not open the debug port");
}

function stopChrome() {
  if (spawnedChrome && !keepOpen) {
    try { spawnedChrome.kill("SIGTERM"); } catch (_) { /* already gone */ }
    spawnedChrome = null;
  }
  if (profileDir && !keepOpen) {
    try { fs.rmSync(profileDir, { recursive: true, force: true }); }
    catch (_) { /* best effort */ }
    profileDir = null;
  }
}

class Cdp {
  constructor(wsUrl) {
    this.ws = new WebSocket(wsUrl);
    this.nextId = 1;
    this.pending = new Map();
    this.ready = new Promise((resolve, reject) => {
      this.ws.onopen = resolve;
      this.ws.onerror = reject;
    });
    this.ws.onmessage = (event) => {
      const message = JSON.parse(event.data);
      if (message.id && this.pending.has(message.id)) {
        const { resolve, reject } = this.pending.get(message.id);
        this.pending.delete(message.id);
        if (message.error) reject(new Error(message.error.message));
        else resolve(message.result);
      }
    };
  }

  async send(method, params = {}) {
    await this.ready;
    const id = this.nextId++;
    return new Promise((resolve, reject) => {
      this.pending.set(id, { resolve, reject });
      this.ws.send(JSON.stringify({ id, method, params }));
    });
  }

  close() {
    try { this.ws.close(); } catch (_) { /* already closed */ }
  }
}

const diagnosticsExpression = `(() => {
  const rect = (element) => {
    if (!element) return null;
    const box = element.getBoundingClientRect();
    return { x: box.x, y: box.y, width: box.width, height: box.height,
             bottom: box.bottom, right: box.right };
  };
  const overflowY = (element) => element
    ? getComputedStyle(element).overflowY : "";
  const pane = document.querySelector(".pane.active");
  const tables = [...(pane ? pane.querySelectorAll(".table-wrap") : [])]
    .map((wrap) => ({
      overflowY: overflowY(wrap),
      clientHeight: wrap.clientHeight,
      scrollHeight: wrap.scrollHeight,
      clipped: wrap.scrollHeight > wrap.clientHeight + 1
        && overflowY(wrap) === "hidden",
    }));
  const sidebar = document.getElementById("sidebar");
  const nav = document.querySelector("#sidebar .nav");
  const footer = document.querySelector(".sidebar-foot");
  return {
    innerWidth, innerHeight,
    dpr: devicePixelRatio,
    docScrollWidth: document.documentElement.scrollWidth,
    docScrollHeight: document.documentElement.scrollHeight,
    pane: rect(pane),
    main: rect(document.getElementById("main")),
    sidebar: rect(sidebar),
    sidebarOpen: Boolean(sidebar && sidebar.classList.contains("open")),
    nav: nav ? {
      overflowY: overflowY(nav),
      clientHeight: nav.clientHeight,
      scrollHeight: nav.scrollHeight,
    } : null,
    footer: rect(footer),
    tables,
    navItems: [...document.querySelectorAll(".nav-item")].map((item) => ({
      tab: item.dataset.tab,
      hidden: item.classList.contains("collapsed")
        || item.offsetParent === null,
    })),
  };
})()`;

async function evaluate(cdp, expression) {
  const result = await cdp.send("Runtime.evaluate", {
    expression, returnByValue: true, awaitPromise: true,
  });
  if (result.exceptionDetails) {
    throw new Error(result.exceptionDetails.text
      || "Runtime.evaluate failed");
  }
  return result.result.value;
}

async function waitForLoad(cdp) {
  const deadline = Date.now() + 8000;
  while (Date.now() < deadline) {
    const state = await evaluate(cdp, "document.readyState");
    if (state === "complete") break;
    await new Promise((resolve) => setTimeout(resolve, 50));
  }
  // Let the first data render settle; the page reports errors through the
  // banner rather than throwing, so this is a short fixed allowance.
  await new Promise((resolve) => setTimeout(resolve, 450));
}

async function screenshot(cdp, file) {
  const result = await cdp.send("Page.captureScreenshot", {
    format: "png", captureBeyondViewport: false,
  });
  fs.writeFileSync(file, Buffer.from(result.data, "base64"));
}

async function run() {
  await ensureChrome();
  const target = await debugJson(
    `/json/new?${encodeURIComponent(base + "/#overview")}`,
    { method: "PUT" });
  const cdp = new Cdp(target.webSocketDebuggerUrl);
  await cdp.send("Page.enable");
  await cdp.send("Runtime.enable");

  const failures = [];
  let checks = 0;
  try {
    for (const viewport of viewports) {
      await cdp.send("Emulation.setDeviceMetricsOverride", {
        width: viewport.width, height: viewport.height,
        deviceScaleFactor: 1, mobile: false,
      });
      for (const tab of tabs) {
        const url = `${base}/#${tab}`;
        await cdp.send("Page.navigate", { url });
        await waitForLoad(cdp);
        const shot = ["1280x720", "1440x900", "980x720", "760x900"]
          .includes(viewport.label)
          && ["overview", "visual", "tasks", "sessions"].includes(tab);
        if (shot) {
          await screenshot(cdp, path.join(outDir,
            `${viewport.label}-${tab}.png`));
        }
        const info = await evaluate(cdp, diagnosticsExpression);
        checks += 1;
        const prefix = `${viewport.label} ${tab}`;
        if (viewport.width >= 980
          && info.docScrollWidth > info.innerWidth + 1) {
          failures.push(`${prefix}: horizontal overflow `
            + `(${info.docScrollWidth} > ${info.innerWidth})`);
        }
        for (const [index, table] of info.tables.entries()) {
          if (table.clipped) {
            failures.push(`${prefix}: table ${index} clipped `
              + `(${table.scrollHeight} > ${table.clientHeight})`);
          }
        }
        if (viewport.width >= 980 && info.nav
          && info.nav.scrollHeight > info.nav.clientHeight + 1
          && info.nav.overflowY !== "auto"
          && info.nav.overflowY !== "scroll") {
          failures.push(`${prefix}: nav overflows without a scroll container`);
        }
        if (viewport.width >= 980 && info.footer
          && info.footer.bottom > info.innerHeight + 1) {
          failures.push(`${prefix}: sidebar footer below the viewport`);
        }
        if (viewport.width <= 980) {
          if (info.sidebarOpen) {
            failures.push(`${prefix}: mobile sidebar is open on load`);
          }
          const opened = await evaluate(cdp, `(async () => {
            document.getElementById("nav-toggle").click();
            await new Promise((resolve) => setTimeout(resolve, 300));
            const box = document.getElementById("sidebar")
              .getBoundingClientRect();
            return { left: box.left, right: box.right,
                     open: document.body.classList.contains("nav-open") };
          })()`);
          if (!opened.open || opened.left < -1
            || opened.right > info.innerWidth + 1) {
            failures.push(`${prefix}: mobile navigation did not open ` +
              JSON.stringify(opened));
          }
          await evaluate(cdp,
            `document.dispatchEvent(new KeyboardEvent("keydown",
              { key: "Escape", bubbles: true }))`);
        }
      }
    }
  } finally {
    cdp.close();
    try {
      await fetch(`http://127.0.0.1:${debugPort}/json/close/${target.id}`);
    } catch (_) { /* target may already be closed */ }
    stopChrome();
  }

  const summary = {
    base, out: outDir, checks,
    viewports: viewports.length, tabs: tabs.length,
    failures: failures.length,
  };
  console.log(JSON.stringify(summary, null, 2));
  if (failures.length > 0) {
    for (const failure of failures.slice(0, 40)) console.log("FAIL " + failure);
    process.exitCode = 1;
  }
}

run().catch((error) => {
  stopChrome();
  console.error(error.stack || error.message);
  process.exitCode = 2;
});
