#!/usr/bin/env bash
# Cross-build the Windows ASI + dinput8 proxy with llvm-mingw.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
cd "$ROOT"

if [[ -z "${LLVM_MINGW:-}" ]]; then
    for cand in \
        "$HOME/.local/share/llvm-mingw/bin" \
        "$ROOT/tools/toolchain/llvm-mingw-"*/bin \
        /tmp/sr/toolchain/llvm-mingw-*/bin; do
        if [[ -x "$cand/x86_64-w64-mingw32-clang++" ]]; then
            LLVM_MINGW="$cand"
            break
        fi
    done
fi
if [[ -z "${LLVM_MINGW}" || ! -x "${LLVM_MINGW}/x86_64-w64-mingw32-clang++" ]]; then
    echo "llvm-mingw not found. Set LLVM_MINGW=/path/to/llvm-mingw/bin" >&2
    exit 1
fi

CXX="${LLVM_MINGW}/x86_64-w64-mingw32-clang++"
CXXFLAGS=(
    -std=c++20 -O2 -DNDEBUG
    -DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_CRT_SECURE_NO_WARNINGS
    -I"$ROOT/src" -I"$ROOT/third_party" -I"$ROOT/third_party/imgui"
    -I"$ROOT/third_party/imgui/backends"
)
IMGUI=(
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_dx11.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
)
LIBS=(
    -ld3d11 -ldxgi -ld3dcompiler -ldwmapi
    -luser32 -lgdi32 -lbcrypt -lole32 -loleaut32 -luuid
    -lwinhttp -lshlwapi -limm32 -lversion
)

mkdir -p dist

echo "== VXNQRQoL.asi"
"$CXX" "${CXXFLAGS[@]}" -shared -o dist/VXNQRQoL.asi \
    src/common.cpp src/text.cpp src/game.cpp src/data.cpp src/logistics.cpp \
    src/road_graph.cpp src/progression.cpp src/ui.cpp src/overlay.cpp src/mod.cpp \
    "${IMGUI[@]}" "${LIBS[@]}" \
    -static-libgcc -static-libstdc++

echo "== dinput8.dll"
"$CXX" "${CXXFLAGS[@]}" -shared -o dist/dinput8.dll \
    src/dinput8_proxy.cpp dinput8.def \
    -luser32 -lole32 -loleaut32 -luuid \
    -static-libgcc -static-libstdc++

ls -l dist
