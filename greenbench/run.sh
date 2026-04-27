#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
RUN_DIR="$ROOT_DIR/.run"
DAEMON_PID_FILE="$RUN_DIR/daemon.pid"
DAEMON_LOG_FILE="$RUN_DIR/daemon.log"

mkdir -p "$RUN_DIR"

start_daemon() {
  local interval="${INTERVAL_S:-1}"
  local top="${TOP_N:-15}"
  local country="${COUNTRY:-FR}"
  local fallback_power_w="${FALLBACK_POWER_W:-35}"
  local fallback_peak_power_w="${FALLBACK_PEAK_POWER_W:-95}"
  local reset_on_start="${RESET_SESSION_ON_START:-0}"

  if [[ -f "$DAEMON_PID_FILE" ]]; then
    local old_pid
    old_pid="$(cat "$DAEMON_PID_FILE" || true)"
    if [[ -n "${old_pid}" ]] && kill -0 "$old_pid" 2>/dev/null; then
      echo "[run] daemon already running with PID $old_pid"
      return 0
    fi
  fi

  echo "[run] starting daemon (interval=${interval}s top=${top} country=${country} fallback=${fallback_power_w}W peak=${fallback_peak_power_w}W reset=${reset_on_start})"

  local clear_flag=""
  if [[ "$reset_on_start" == "1" ]]; then
    clear_flag="--clear-output"
  fi

  "$ROOT_DIR/build/greenbench-daemon" \
    --continuous \
    --interval "$interval" \
    --top "$top" \
    --country "$country" \
    --fallback-power-w "$fallback_power_w" \
    --fallback-peak-power-w "$fallback_peak_power_w" \
    $clear_flag \
    --out-total "$ROOT_DIR/data/samples.jsonl" \
    --out-proc "$ROOT_DIR/data/process_samples.jsonl" \
    --out-rollup "$ROOT_DIR/data/rollup.json" \
    >>"$DAEMON_LOG_FILE" 2>&1 &

  echo $! > "$DAEMON_PID_FILE"
  echo "[run] daemon PID $(cat "$DAEMON_PID_FILE")"
}

stop_daemon() {
  if [[ ! -f "$DAEMON_PID_FILE" ]]; then
    echo "[run] daemon not running (no pid file)"
    return 0
  fi

  local pid
  pid="$(cat "$DAEMON_PID_FILE" || true)"
  if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
    echo "[run] stopping daemon PID $pid"
    kill "$pid"
  else
    echo "[run] daemon pid file present but process not running"
  fi

  rm -f "$DAEMON_PID_FILE"
}

run_api() {
  cd "$ROOT_DIR"
  source "$ROOT_DIR/.venv/bin/activate"
  echo "[run] starting API on http://127.0.0.1:8080"
  exec uvicorn api.app:app --host 127.0.0.1 --port 8080 --reload
}

run_gui() {
  cd "$ROOT_DIR"
  echo "[run] starting GTK GUI"
  exec python3 gui/app.py
}

run_benchmark() {
  local workload="${WORKLOAD:-mixed}"
  local duration="${BENCH_DURATION_S:-8}"
  local threads="${BENCH_THREADS:-0}"
  local country="${COUNTRY:-FR}"
  local label="${BENCH_LABEL:-local-run}"
  local output="${BENCH_OUTPUT:-$ROOT_DIR/data/benchmarks/sources/manual-${workload}.json}"

  mkdir -p "$(dirname "$output")"

  echo "[run] benchmark workload=${workload} duration=${duration}s threads=${threads}"
  if [[ "$threads" == "0" ]]; then
    exec "$ROOT_DIR/build/greenbench-benchmark" \
      --workload "$workload" \
      --duration-s "$duration" \
      --country "$country" \
      --label "$label" \
      --output "$output"
  else
    exec "$ROOT_DIR/build/greenbench-benchmark" \
      --workload "$workload" \
      --duration-s "$duration" \
      --threads "$threads" \
      --country "$country" \
      --label "$label" \
      --output "$output"
  fi
}

status() {
  if [[ -f "$DAEMON_PID_FILE" ]]; then
    local pid
    pid="$(cat "$DAEMON_PID_FILE" || true)"
    if [[ -n "$pid" ]] && kill -0 "$pid" 2>/dev/null; then
      echo "[run] daemon running PID $pid"
    else
      echo "[run] daemon pid file exists but process is not running"
    fi
  else
    echo "[run] daemon not running"
  fi

  if [[ -f "$ROOT_DIR/data/rollup.json" ]]; then
    echo "[run] rollup file: $ROOT_DIR/data/rollup.json"
  fi
}

co2_status() {
  "$ROOT_DIR/co2_status.sh"
}

case "${1:-all}" in
  daemon)
    start_daemon
    ;;
  api)
    run_api
    ;;
  all)
    start_daemon
    run_api
    ;;
  stop-daemon)
    stop_daemon
    ;;
  status)
    status
    ;;
  co2)
    co2_status
    ;;
  gui)
    run_gui
    ;;
  benchmark)
    run_benchmark
    ;;
  *)
    echo "Usage: ./run.sh [daemon|api|all|gui|benchmark|stop-daemon|status|co2]"
    exit 1
    ;;
esac
