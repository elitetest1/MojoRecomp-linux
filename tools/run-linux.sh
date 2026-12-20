#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd -P)"
THIRD_PARTY="$ROOT/thirdparty"
BUILD="$THIRD_PARTY/build/Linux"
GAME_ROOT="${1:-$ROOT/game}"

usage() {
    printf 'Usage: %s [EXTRACTED_GAME_DIRECTORY]\n' "$0"
    printf 'The directory must contain default.xex and the extracted game files.\n'
    printf 'When omitted, the script uses %s/game.\n' "$ROOT"
}

if [[ "${1:-}" == "--help" || "${1:-}" == "-h" ]]; then
    usage
    exit 0
fi
if [[ "$#" -gt 1 ]]; then
    usage >&2
    exit 2
fi

if [[ "$(uname -s)" != "Linux" || "$(uname -m)" != "x86_64" ]]; then
    printf 'ERROR: the Linux runtime currently requires an x86-64 Linux host.\n' >&2
    exit 1
fi

for command_name in cmake clang clang++ ninja python3 sha256sum; do
    if ! command -v "$command_name" >/dev/null 2>&1; then
        printf 'ERROR: required command is missing: %s\n' "$command_name" >&2
        printf 'Install the Linux development dependencies listed in README.md.\n' >&2
        exit 1
    fi
done

if [[ ! -d "$GAME_ROOT" ]]; then
    printf 'ERROR: game directory does not exist: %s\n' "$GAME_ROOT" >&2
    usage >&2
    exit 1
fi
GAME_ROOT="$(cd -- "$GAME_ROOT" && pwd -P)"
XEX_PATH="$GAME_ROOT/default.xex"
if [[ ! -f "$XEX_PATH" ]]; then
    printf 'ERROR: default.xex was not found in the game directory: %s\n' "$GAME_ROOT" >&2
    printf 'Select the extracted Crash of the Titans directory that contains default.xex.\n' >&2
    exit 1
fi

XENON_RECOMP="$BUILD/XenonRecomp/XenonRecomp/XenonRecomp"
FFMPEG_RUNTIME="$BUILD/FFmpeg/libmojorecomp-ffmpeg.so"
if [[ ! -x "$XENON_RECOMP" || ! -f "$FFMPEG_RUNTIME" ]]; then
    printf 'Preparing the Linux recompiler and XMA decoder. The first build can take several minutes.\n'
    "$ROOT/tools/setup-linux.sh"
fi

PPC_MAPPING="$ROOT/ppc/ppc_func_mapping.cpp"
PPC_MARKER="$ROOT/ppc/.linux-source-xex.sha256"
XEX_HASH="$(sha256sum "$XEX_PATH")"
XEX_HASH="${XEX_HASH%% *}"
PREVIOUS_XEX_HASH=""
if [[ -f "$PPC_MARKER" ]]; then
    IFS= read -r PREVIOUS_XEX_HASH < "$PPC_MARKER" || true
fi
if [[ ! -f "$PPC_MAPPING" || "$XEX_HASH" != "$PREVIOUS_XEX_HASH" ]]; then
    printf 'Recompiling the local game executable.\n'
    python3 "$ROOT/tools/recompile.py" --xex "$XEX_PATH"
    printf '%s\n' "$XEX_HASH" > "$PPC_MARKER"
fi

RUNTIME_BUILD="$BUILD/MojoRecompRuntime"
RUNTIME="$RUNTIME_BUILD/cot-runtime"
cmake -S "$ROOT/runtime" -B "$RUNTIME_BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_C_COMPILER=clang \
    -DCMAKE_CXX_COMPILER=clang++
cmake --build "$RUNTIME_BUILD" --target MojoRecompLinuxRuntime --parallel

export MOJORECOMP_VULKAN_PRESENT="${MOJORECOMP_VULKAN_PRESENT:-1}"
exec "$RUNTIME" --cpu --game-root "$GAME_ROOT"
