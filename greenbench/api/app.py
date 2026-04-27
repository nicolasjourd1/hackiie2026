from __future__ import annotations

import asyncio
from datetime import datetime, timezone
import json
import subprocess
import time
from pathlib import Path
from typing import Any

from fastapi import FastAPI, HTTPException, Query
from fastapi.middleware.cors import CORSMiddleware
from fastapi.responses import FileResponse, StreamingResponse
from fastapi.staticfiles import StaticFiles

ROOT = Path(__file__).resolve().parents[1]
CLI_PATH = ROOT / "build" / "greenbench-cli"
BENCHMARK_PATH = ROOT / "build" / "greenbench-benchmark"
DEFAULT_TOTAL_INPUT = ROOT / "data" / "samples.jsonl"
DEFAULT_PROC_INPUT = ROOT / "data" / "process_samples.jsonl"
DEFAULT_ROLLUP_INPUT = ROOT / "data" / "rollup.json"
DEFAULT_BENCHMARK_SOURCES = ROOT / "data" / "benchmarks" / "sources"
STATIC_DIR = ROOT / "api" / "static"
INDEX_PATH = STATIC_DIR / "index.html"
API_START_MONOTONIC = time.monotonic()

app = FastAPI(title="Greenbench API", version="0.1.0")

app.add_middleware(
    CORSMiddleware,
    allow_origins=["*"],
    allow_credentials=True,
    allow_methods=["*"],
    allow_headers=["*"],
)

app.mount("/static", StaticFiles(directory=str(STATIC_DIR)), name="static")

def run_bin_json(bin_path: Path, args: list[str], cwd: Path = ROOT) -> dict[str, Any]:
    if not bin_path.exists():
        raise HTTPException(
            status_code=500,
            detail=f"binary not found at {bin_path}. Build C++ first.",
        )

    try:
        proc = subprocess.run(
            [str(bin_path), *args],
            cwd=str(cwd),
            check=False,
            capture_output=True,
            text=True,
        )
    except Exception as exc:
        raise HTTPException(status_code=500, detail=f"Failed to execute binary: {exc}") from exc

    if proc.returncode != 0:
        raise HTTPException(
            status_code=400,
            detail={
                "message": "binary returned non-zero status",
                "code": proc.returncode,
                "stderr": proc.stderr.strip(),
                "stdout": proc.stdout.strip(),
            },
        )

    stdout = proc.stdout.strip()
    if not stdout:
        raise HTTPException(status_code=500, detail="binary returned empty output")

    try:
        return json.loads(stdout)
    except json.JSONDecodeError as exc:
        raise HTTPException(
            status_code=500,
            detail={
                "message": "binary output is not valid JSON",
                "stdout": stdout[:1000],
                "error": str(exc),
            },
        ) from exc


def run_cli_json(args: list[str]) -> dict[str, Any]:
    return run_bin_json(CLI_PATH, args)


def parse_benchmark_file(path: Path) -> dict[str, Any]:
    raw = json.loads(path.read_text(encoding="utf-8"))
    kind = str(raw.get("kind", "benchmark_result"))
    config = raw.get("config", {})
    hw = raw.get("hardware", {})
    result = raw.get("result", {})
    if kind == "benchmark_machine_report":
        workloads = raw.get("workloads", [])
        return {
            "file": str(path.relative_to(ROOT)),
            "kind": kind,
            "created_at": raw.get("created_at", ""),
            "label": raw.get("label", path.stem),
            "workload": "all",
            "workloads_count": int(result.get("workloads_count", len(workloads)) or len(workloads)),
            "threads": int(config.get("threads", 0) or 0),
            "duration_s": float(config.get("duration_s", 0.0) or 0.0),
            "energy_kwh": float(result.get("energy_kwh", 0.0) or 0.0),
            "co2_g": float(result.get("co2_g", 0.0) or 0.0),
            "efficiency_score": float(result.get("efficiency_score", 0.0) or 0.0),
            "normalized_score": float(result.get("normalized_score", 0.0) or 0.0),
            "avg_power_w": 0.0,
            "avg_cpu_busy_ratio": 0.0,
            "cpu_model": str(hw.get("cpu_model", "unknown")),
            "logical_cores": int(hw.get("logical_cores", 0) or 0),
            "memory_gib": float(hw.get("memory_gib", 0.0) or 0.0),
            "hostname": str(hw.get("hostname", "unknown")),
            "config_signature": (
                f"{hw.get('cpu_model', 'unknown')}|"
                f"{int(hw.get('logical_cores', 0) or 0)}|"
                f"{float(hw.get('memory_gib', 0.0) or 0.0):.2f}"
            ),
        }

    return {
        "file": str(path.relative_to(ROOT)),
        "kind": kind,
        "created_at": raw.get("created_at", ""),
        "label": raw.get("label", path.stem),
        "workload": config.get("workload", "unknown"),
        "threads": int(config.get("threads", 0) or 0),
        "duration_s": float(result.get("duration_s", config.get("duration_s", 0.0)) or 0.0),
        "energy_kwh": float(result.get("energy_kwh", 0.0) or 0.0),
        "co2_g": float(result.get("co2_g", 0.0) or 0.0),
        "efficiency_score": float(result.get("efficiency_score", 0.0) or 0.0),
        "normalized_score": float(result.get("normalized_score", 0.0) or 0.0),
        "avg_power_w": float(result.get("avg_power_w", 0.0) or 0.0),
        "avg_cpu_busy_ratio": float(result.get("avg_cpu_busy_ratio", 0.0) or 0.0),
        "cpu_model": str(hw.get("cpu_model", "unknown")),
        "logical_cores": int(hw.get("logical_cores", 0) or 0),
        "memory_gib": float(hw.get("memory_gib", 0.0) or 0.0),
        "hostname": str(hw.get("hostname", "unknown")),
        "config_signature": (
            f"{hw.get('cpu_model', 'unknown')}|"
            f"{int(hw.get('logical_cores', 0) or 0)}|"
            f"{float(hw.get('memory_gib', 0.0) or 0.0):.2f}"
        ),
    }


def load_benchmark_entries(sources_dir: Path) -> list[dict[str, Any]]:
    if not sources_dir.exists():
        return []

    entries: list[dict[str, Any]] = []
    for file_path in sorted(sources_dir.glob("*.json")):
        try:
            entries.append(parse_benchmark_file(file_path))
        except Exception:
            continue

    return entries


def format_duration_hms(seconds: float) -> str:
    total = max(0, int(seconds))
    hours = total // 3600
    minutes = (total % 3600) // 60
    secs = total % 60
    return f"{hours}h{minutes:02d}m{secs:02d}s"


def parse_iso8601_utc(ts: str) -> datetime | None:
    if not ts:
        return None
    try:
        return datetime.strptime(ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
    except ValueError:
        return None


def build_current_text(current_g_per_s: float, total_co2_g: float, measurement_uptime_s: float, is_stale: bool) -> str:
    stale_prefix = "[stale] " if is_stale else ""
    return (
        f"{stale_prefix}{current_g_per_s:.4f}g/s "
        f"(session: {total_co2_g:.2f}g en {format_duration_hms(measurement_uptime_s)})"
    )


def read_rollup(path: Path) -> dict[str, Any]:
    if not path.exists():
        raise HTTPException(status_code=404, detail=f"rollup file not found at {path}")

    try:
        return json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        raise HTTPException(status_code=500, detail=f"cannot read rollup json: {exc}") from exc

@app.get("/health")
def health() -> dict[str, str]:
    return {"status": "ok"}


@app.get("/")
def root() -> FileResponse:
    if not INDEX_PATH.exists():
        raise HTTPException(status_code=500, detail=f"Missing UI file at {INDEX_PATH}")
    return FileResponse(str(INDEX_PATH))

@app.get("/api/stats/total")
def stats_total(
    input_path: str = Query(str(DEFAULT_TOTAL_INPUT)),
    window_s: int = Query(0, ge=0),
    sort: str = Query("co2", pattern="^(energy|co2)$"),
    top_total: int = Query(10, ge=1, le=200),
) -> dict[str, Any]:
    args = [
        "--stats",
        "--input",
        input_path,
        "--window-s",
        str(window_s),
        "--sort",
        sort,
        "--format",
        "json",
        "--top-total",
        str(top_total),
    ]
    return run_cli_json(args)

@app.get("/api/stats/proc")
def stats_proc(
    input_proc: str = Query(str(DEFAULT_PROC_INPUT)),
    window_s: int = Query(0, ge=0),
    group_by: str = Query("process", pattern="^(process|pid)$"),
    sort: str = Query("co2", pattern="^(energy|co2|cpu)$"),
    top: int = Query(10, ge=1, le=200),
    min_cpu_share: float = Query(0.0, ge=0.0, le=1.0),
    min_kwh: float = Query(0.0, ge=0.0),
    include_categories: str = Query(""),
    exclude_categories: str = Query(""),
    exclude_system: bool = Query(False),
    min_samples: int = Query(1, ge=1),
) -> dict[str, Any]:
    args = [
        "--stats-proc",
        "--input-proc",
        input_proc,
        "--window-s",
        str(window_s),
        "--group-by",
        group_by,
        "--sort",
        sort,
        "--top",
        str(top),
        "--format",
        "json",
        "--min-cpu-share",
        str(min_cpu_share),
        "--min-kwh",
        str(min_kwh),
        "--min-samples",
        str(min_samples),
    ]

    if include_categories.strip():
        args.extend(["--include-categories", include_categories.strip()])

    if exclude_categories.strip():
        args.extend(["--exclude-categories", exclude_categories.strip()])

    if exclude_system:
        args.append("--exclude-system")

    return run_cli_json(args)

@app.get("/api/stats/live")
def stats_live(
    window_s: int = Query(30, ge=5, le=600),
    top: int = Query(10, ge=1, le=100),
    sort: str = Query("co2", pattern="^(energy|co2|cpu)$"),
) -> dict[str, Any]:
    total = run_cli_json(
        [
            "--stats",
            "--input",
            str(DEFAULT_TOTAL_INPUT),
            "--window-s",
            str(window_s),
            "--sort",
            "co2",
            "--format",
            "json",
            "--top-total",
            "10",
        ]
    )

    proc = run_cli_json(
        [
            "--stats-proc",
            "--input-proc",
            str(DEFAULT_PROC_INPUT),
            "--window-s",
            str(window_s),
            "--group-by",
            "process",
            "--sort",
            sort,
            "--top",
            str(top),
            "--format",
            "json",
            "--exclude-system",
            "--min-samples",
            "1",
        ]
    )

    return {
        "kind": "live_stats",
        "window_s": window_s,
        "total": total,
        "proc": proc,
    }


@app.get("/api/stats/current")
def stats_current(
    rollup_path: str = Query(str(DEFAULT_ROLLUP_INPUT)),
    stale_after_s: int = Query(0, ge=0, le=3600),
) -> dict[str, Any]:
    rollup = read_rollup(Path(rollup_path))

    current_g_per_s = float(rollup.get("current_g_per_s", 0.0))
    avg_g_per_s = float(rollup.get("avg_g_per_s", 0.0))
    total_co2_g = float(rollup.get("total_co2_g", 0.0))
    measurement_uptime_s = float(rollup.get("uptime_s", 0.0))
    last_ts = str(rollup.get("last_ts", "") or "")
    interval_s = int(rollup.get("interval_s", 1) or 1)

    last_dt = parse_iso8601_utc(last_ts)
    now_dt = datetime.now(timezone.utc)
    data_age_s = (now_dt - last_dt).total_seconds() if last_dt is not None else -1.0

    effective_stale_after_s = stale_after_s if stale_after_s > 0 else max(3 * interval_s, 5)
    data_is_stale = data_age_s < 0 or data_age_s > float(effective_stale_after_s)
    api_uptime_s = max(0.0, time.monotonic() - API_START_MONOTONIC)

    return {
        "kind": "current_co2",
        "start_ts": rollup.get("start_ts"),
        "last_ts": last_ts,
        "interval_s": interval_s,
        "measurement_uptime_s": measurement_uptime_s,
        "measurement_uptime_hms": format_duration_hms(measurement_uptime_s),
        "api_uptime_s": api_uptime_s,
        "api_uptime_hms": format_duration_hms(api_uptime_s),
        "data_age_s": data_age_s,
        "data_is_stale": data_is_stale,
        "stale_after_s": effective_stale_after_s,
        "current_g_per_s": current_g_per_s,
        "avg_g_per_s": avg_g_per_s,
        "total_co2_g": total_co2_g,
        # Backward-compatible aliases.
        "uptime_s": measurement_uptime_s,
        "uptime_hms": format_duration_hms(measurement_uptime_s),
        "text": build_current_text(
            current_g_per_s,
            total_co2_g,
            measurement_uptime_s,
            data_is_stale,
        ),
    }


@app.get("/api/stats/stream")
async def stats_stream(
    window_s: int = Query(30, ge=5, le=600),
    top: int = Query(10, ge=1, le=100),
    sort: str = Query("co2", pattern="^(energy|co2|cpu)$"),
    interval_s: int = Query(3, ge=1, le=60),
):
    async def event_generator():
        while True:
            try:
                payload = stats_live(window_s=window_s, top=top, sort=sort)
                event = {
                    "type": "stats",
                    "payload": payload,
                }
            except HTTPException as exc:
                event = {
                    "type": "error",
                    "status_code": exc.status_code,
                    "detail": exc.detail,
                }

            yield f"data: {json.dumps(event, ensure_ascii=True)}\n\n"
            await asyncio.sleep(interval_s)

    return StreamingResponse(
        event_generator(),
        media_type="text/event-stream",
        headers={
            "Cache-Control": "no-cache",
            "Connection": "keep-alive",
            "X-Accel-Buffering": "no",
        },
    )


@app.post("/api/benchmarks/run")
def benchmark_run(
    workload: str = Query("mixed", pattern="^(prime|matrix|sort|mixed|all)$"),
    label: str = Query("local-run", min_length=1, max_length=80),
    duration_s: int = Query(8, ge=1, le=120),
    threads: int = Query(0, ge=0, le=256),
    sample_interval_ms: int = Query(500, ge=100, le=5000),
    country: str = Query("FR", min_length=2, max_length=8),
    fallback_power_w: float = Query(35.0, gt=0.0),
    fallback_peak_power_w: float = Query(120.0, gt=0.0),
    prime_limit: int = Query(25000, ge=1000, le=200000),
    matrix_size: int = Query(96, ge=16, le=512),
    sort_size: int = Query(120000, ge=5000, le=2000000),
) -> dict[str, Any]:
    if fallback_peak_power_w < fallback_power_w:
        raise HTTPException(
            status_code=400,
            detail="fallback_peak_power_w must be >= fallback_power_w",
        )

    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    safe_label = "".join(c for c in label if c.isalnum() or c in ("-", "_"))[:60] or "run"
    output_rel = Path("data") / "benchmarks" / "sources" / f"{stamp}-{safe_label}-{workload}.json"
    output_abs = ROOT / output_rel
    output_abs.parent.mkdir(parents=True, exist_ok=True)

    args = [
        "--workload",
        workload,
        "--label",
        label,
        "--duration-s",
        str(duration_s),
        "--sample-interval-ms",
        str(sample_interval_ms),
        "--country",
        country,
        "--fallback-power-w",
        str(fallback_power_w),
        "--fallback-peak-power-w",
        str(fallback_peak_power_w),
        "--prime-limit",
        str(prime_limit),
        "--matrix-size",
        str(matrix_size),
        "--sort-size",
        str(sort_size),
        "--output",
        str(output_abs),
    ]

    if threads > 0:
        args.extend(["--threads", str(threads)])

    run_info = run_bin_json(BENCHMARK_PATH, args)
    parsed = parse_benchmark_file(output_abs)
    return {
        "kind": "benchmark_run",
        "run": run_info,
        "result": parsed,
    }


@app.get("/api/benchmarks/files")
def benchmark_files(
    source_dir: str = Query(str(DEFAULT_BENCHMARK_SOURCES)),
) -> dict[str, Any]:
    src = Path(source_dir)
    entries = load_benchmark_entries(src)
    return {
        "kind": "benchmark_files",
        "count": len(entries),
        "source_dir": str(src),
        "entries": entries,
    }


@app.get("/api/benchmarks/leaderboard")
def benchmark_leaderboard(
    source_dir: str = Query(str(DEFAULT_BENCHMARK_SOURCES)),
    workload: str = Query("all", pattern="^(all|prime|matrix|sort|mixed)$"),
    by_config: bool = Query(True),
    top: int = Query(20, ge=1, le=200),
) -> dict[str, Any]:
    src = Path(source_dir)
    entries = load_benchmark_entries(src)

    if workload == "all":
        entries = [e for e in entries if e.get("workload") == "all"]
    else:
        entries = [e for e in entries if e.get("workload") == workload]

    if by_config and entries:
        grouped: dict[str, dict[str, Any]] = {}
        for row in entries:
            key = str(row.get("config_signature", "unknown"))
            created = str(row.get("created_at", ""))
            previous = grouped.get(key)
            if previous is None or created > str(previous.get("created_at", "")):
                grouped[key] = row
        entries = list(grouped.values())

    def metric(entry: dict[str, Any]) -> float:
        v = float(entry.get("efficiency_score", 0.0) or 0.0)
        if v <= 0.0:
            return 0.0
        return v

    metrics = [metric(e) for e in entries]
    min_m = min(metrics) if metrics else 0.0
    max_m = max(metrics) if metrics else 0.0

    ranked_input: list[dict[str, Any]] = []
    for e in entries:
        base = metric(e)
        if max_m > min_m:
            normalized_rank_score = 100.0 * (base - min_m) / (max_m - min_m)
        elif max_m > 0.0:
            normalized_rank_score = 100.0
        else:
            normalized_rank_score = 0.0
        ranked_input.append({**e, "normalized_rank_score": normalized_rank_score})

    ranked_input.sort(
        key=lambda e: (
            -float(e.get("normalized_rank_score", 0.0)),
            float(e.get("co2_g", 0.0)),
            float(e.get("energy_kwh", 0.0)),
        )
    )

    ranked: list[dict[str, Any]] = []
    for idx, row in enumerate(ranked_input[:top], start=1):
        ranked.append({"rank": idx, **row})

    return {
        "kind": "benchmark_leaderboard",
        "source_dir": str(src),
        "workload": workload,
        "by_config": by_config,
        "count": len(ranked),
        "rows": ranked,
    }