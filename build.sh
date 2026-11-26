#!/usr/bin/env bash
set -euo pipefail

docker compose run --rm --build builder

echo "==> Build complete! Both files are in ./dist/:"
echo "    dist/obs-placebo-shader.dll"
echo "    dist/libplacebo_tonemap.effect"
