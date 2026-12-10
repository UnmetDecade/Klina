#!/usr/bin/env bash
# Klina 完整启动：守护进程 + 桌面端 + 本地网页控制台，三者共用同一个运行时目录。
# 用法：tools/run_all.sh            （Ctrl-C 一并退出三者）
#       KLINA_RUNTIME_DIR=~/klina-run tools/run_all.sh
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
# 默认与程序自身的默认运行时目录一致（macOS 持久目录），这样大脑配置、
# 数据库和控制台设置不会随 /tmp 清理而丢失。
RUNTIME_DIR=${KLINA_RUNTIME_DIR:-$HOME/Library/Application Support/Klina/run}
BUILD_DIR=${KLINA_BUILD_DIR:-$ROOT/build-super}
LOG_DIR=$RUNTIME_DIR/logs

DAEMON=$BUILD_DIR/modules/daemon/klina_daemon_host
ASSISTANT=$BUILD_DIR/assistant/klina_assistant
CONSOLE=$BUILD_DIR/modules/console/klina_console_host

for bin in "$DAEMON" "$ASSISTANT" "$CONSOLE"; do
  if [ ! -x "$bin" ]; then
    echo "缺少可执行文件：$bin" >&2
    echo "先构建：cmake --build $BUILD_DIR -j" >&2
    exit 1
  fi
done

mkdir -p "$RUNTIME_DIR" "$LOG_DIR"
chmod 700 "$RUNTIME_DIR"

pids=()
cleanup() {
  trap - INT TERM EXIT
  for pid in "${pids[@]}"; do
    kill "$pid" 2>/dev/null || true
  done
  wait 2>/dev/null || true
}
trap cleanup INT TERM EXIT

echo "运行时目录：$RUNTIME_DIR"
echo "日志目录：  $LOG_DIR"

# 1) 守护进程：唯一工具执行路径，桌面端与控制台都依赖它
KLINA_RUNTIME_DIR=$RUNTIME_DIR "$DAEMON" >"$LOG_DIR/daemon.log" 2>&1 &
pids+=($!)
daemon_pid=${pids[0]}

ready=0
for _ in $(seq 1 200); do
  if ! kill -0 "$daemon_pid" 2>/dev/null; then
    echo "守护进程启动失败，见 $LOG_DIR/daemon.log" >&2
    exit 1
  fi
  if [ -S "$RUNTIME_DIR/daemon.sock" ] && [ -f "$RUNTIME_DIR/daemon.token" ]; then
    ready=1
    break
  fi
  sleep 0.1
done
if [ "$ready" -ne 1 ]; then
  echo "守护进程 20s 内未就绪，见 $LOG_DIR/daemon.log" >&2
  exit 1
fi
echo "守护进程就绪（pid ${daemon_pid}）"

# 1.5) 大脑走 Claude Code 执行器时，等桥接开始监听再放桌面端和控制台进来，
# 避免启动瞬间的回合撞上还没监听的桥接。
ASSISTANT_JSON=$RUNTIME_DIR/assistant.json
if [ -f "$ASSISTANT_JSON" ] && grep -q '"executor"[[:space:]]*:[[:space:]]*"claude_code"' "$ASSISTANT_JSON"; then
  bridge_ready=0
  for _ in $(seq 1 200); do
    if curl -fsS -o /dev/null --max-time 1 http://127.0.0.1:8788/health 2>/dev/null; then
      bridge_ready=1
      break
    fi
    sleep 0.1
  done
  if [ "$bridge_ready" -eq 1 ]; then
    echo "大脑桥接就绪：http://127.0.0.1:8788"
  else
    echo "警告：桥接 20s 内未就绪，桌面端仍会启动，见 $LOG_DIR/daemon.log" >&2
  fi
  if [ -n "${KLINA_BUDGET_TOTAL_USD:-}" ]; then
    echo "付费预算上限：\$${KLINA_BUDGET_TOTAL_USD}（账本 $RUNTIME_DIR/klina-budget-ledger.json）"
  else
    echo "付费调用：不限额（未设置 KLINA_BUDGET_TOTAL_USD，仍记账但不封顶）"
  fi
fi

# 2) 桌面端：强制走守护进程后端，不回退进程内演示
KLINA_RUNTIME_DIR=$RUNTIME_DIR KLINA_BACKEND=daemon \
  "$ASSISTANT" >"$LOG_DIR/assistant.log" 2>&1 &
pids+=($!)
echo "桌面端启动（pid ${pids[1]}）"

# 3) 网页控制台
KLINA_RUNTIME_DIR=$RUNTIME_DIR \
  "$CONSOLE" >"$LOG_DIR/console.log" 2>&1 &
pids+=($!)
echo "控制台启动（pid ${pids[2]}）：http://127.0.0.1:8787/"

wait
