#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")" && pwd)"
cd "$ROOT_DIR"

echo "[setup] configuring C++ build"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j

echo "[setup] preparing python virtualenv"
python -m venv .venv
source .venv/bin/activate
pip install -r api/requirements.txt

echo "[setup] done"
echo "[setup] next: ./run.sh all"
