#!/usr/bin/env bash
# 构建 ControlCenter.exe（32 位，静态链接，无需 VS）
# 依赖：zig（x86_64-windows 版即可，交叉编译 32 位目标）
set -e
ZIG="${ZIG:-/f/Ai/_tmp/zig/zig-windows-x86_64-0.13.0/zig.exe}"
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
mkdir -p dist .zig-cache
ZIG_GLOBAL_CACHE_DIR="${ZIG_GLOBAL_CACHE_DIR:-/f/Ai/_tmp/zig-global-cache}" \
ZIG_LOCAL_CACHE_DIR="$ROOT/.zig-cache" \
"$ZIG" c++ -target x86-windows-gnu -O2 -s -static -municode -I src \
    -o dist/ControlCenter.exe \
    src/control_center.cpp src/ec.cpp \
    -luser32 -lgdi32 -lshell32 -ladvapi32 -lole32
cp -f ControlCenter.exe.manifest dist/ControlCenter.exe.manifest
echo "built: $(ls -la dist/ControlCenter.exe)"
