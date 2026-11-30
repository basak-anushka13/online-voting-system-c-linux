#!/usr/bin/env bash
set -euo pipefail

if ! command -v clang-format >/dev/null 2>&1; then
    echo "clang-format is required. Install it with:"
    echo "  sudo apt update && sudo apt install -y clang-format"
    exit 1
fi

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT"

clang-format -i \
    src/client.c \
    src/server.c \
    src/web_server.c \
    src/tls_gateway.c \
    include/voting_common.h

echo "Formatted C source files using .clang-format."
