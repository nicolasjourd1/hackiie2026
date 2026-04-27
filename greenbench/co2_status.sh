#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
ROLLUP_PATH="${ROLLUP_PATH:-$ROOT_DIR/data/rollup.json}"

python3 - "$ROLLUP_PATH" <<'PY'
import json
import sys
from datetime import datetime, timezone
from pathlib import Path


def format_hms(seconds: float) -> str:
    total = max(0, int(seconds))
    h = total // 3600
    m = (total % 3600) // 60
    s = total % 60
    return f"{h}h{m:02d}m{s:02d}s"


rollup_path = Path(sys.argv[1])

if not rollup_path.exists():
    print("n/a")
    sys.exit(0)

try:
    data = json.loads(rollup_path.read_text(encoding="utf-8"))
except Exception:
    print("err")
    sys.exit(0)

rate = float(data.get("current_g_per_s", 0.0))
avg = float(data.get("avg_g_per_s", 0.0))
total = float(data.get("total_co2_g", 0.0))
uptime = float(data.get("uptime_s", 0.0))
last_ts = str(data.get("last_ts", "") or "")
interval_s = int(data.get("interval_s", 1) or 1)

data_age_s = -1.0
if last_ts:
    try:
        last_dt = datetime.strptime(last_ts, "%Y-%m-%dT%H:%M:%SZ").replace(tzinfo=timezone.utc)
        data_age_s = (datetime.now(timezone.utc) - last_dt).total_seconds()
    except ValueError:
        data_age_s = -1.0

stale_after_s = max(3 * interval_s, 5)
is_stale = data_age_s < 0 or data_age_s > stale_after_s
stale_prefix = "[stale] " if is_stale else ""

text = f"{stale_prefix}{rate:.4f}g/s (session: {total:.2f}g en {format_hms(uptime)})"
print(text)
PY
