# GreenBench Local API

## Setup

```bash
cd /path/to/repo/greenbench
python -m venv .venv
source .venv/bin/activate
pip install -r api/requirements.txt
```

## Build CLI once

```bash
cd //path/to/repo/greenbench
cmake -S . -B build
cmake --build build -j
```

## Run API server

```bash
cd //path/to/repo/greenbench
source .venv/bin/activate
uvicorn api.app:app --host 127.0.0.1 --port 8080 --reload
```

## Endpoints

- `GET /health`
- `GET /api/stats/total`
- `GET /api/stats/proc`
- `GET /api/stats/live`
- `GET /api/stats/stream` (SSE)
- `POST /api/benchmarks/run`
- `GET /api/benchmarks/files`
- `GET /api/benchmarks/leaderboard`
- `GET /` (small web dashboard)