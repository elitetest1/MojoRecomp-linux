#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
THIRD_PARTY="$ROOT/thirdparty"
WORK="$THIRD_PARTY/work"
BUILD="$THIRD_PARTY/build/Linux"

require_command() {
    if ! command -v "$1" >/dev/null 2>&1; then
        printf 'ERROR: required command is missing: %s\n' "$1" >&2
        exit 1
    fi
}

require_submodule() {
    local directory="$1"
    local expected_commit="$2"
    local name="$3"
    local actual_commit
    local changes

    if [[ ! -f "$directory/.git" && ! -d "$directory/.git" ]]; then
        printf 'ERROR: %s submodule is missing. Initialize recursive submodules first.\n' "$name" >&2
        exit 1
    fi
    actual_commit="$(git -C "$directory" rev-parse HEAD)"
    if [[ "$actual_commit" != "$expected_commit" ]]; then
        printf 'ERROR: %s is at %s, expected %s.\n' "$name" "$actual_commit" "$expected_commit" >&2
        exit 1
    fi
    changes="$(git -C "$directory" status --porcelain)"
    if [[ -n "$changes" ]]; then
        printf 'ERROR: %s submodule has local changes. Keep upstream submodules pristine.\n' "$name" >&2
        exit 1
    fi
}

prepare_work_copy() {
    local source="$1"
    local destination="$2"
    local name="$3"

    if [[ -d "$destination" ]]; then
        return
    fi
    mkdir -p "$destination"
    rsync -a --exclude=.git "$source/" "$destination/"
    printf 'Prepared %s patch work tree.\n' "$name"
}

for command_name in cc c++ clang clang++ cmake git ninja perl python3 rg rsync; do
    require_command "$command_name"
done

require_submodule "$THIRD_PARTY/XenonRecomp" \
    ddd128bcca99fe8bfbb99bea583c972351fa6ace XenonRecomp
require_submodule "$THIRD_PARTY/XenosRecomp" \
    990d03b28a27b50277ee5d8d942e1c5f873869d1 XenosRecomp

mkdir -p "$WORK" "$BUILD"
prepare_work_copy "$THIRD_PARTY/XenonRecomp" "$WORK/XenonRecomp" XenonRecomp
prepare_work_copy "$THIRD_PARTY/XenosRecomp" "$WORK/XenosRecomp" XenosRecomp

if ! rg -q 'PPC_CONFIG_PRESERVE_LOCAL_CONTEXT_STORAGE' \
    "$WORK/XenonRecomp/XenonUtils/ppc_context.h"; then
    perl -pi -e 's/[ \t]+$//' "$WORK/XenonRecomp/XenonRecomp/recompiler.cpp"
    git -C "$WORK/XenonRecomp" apply --check \
        "$ROOT/patches/xenonrecomp-mojorecomp-runtime.patch"
    git -C "$WORK/XenonRecomp" apply \
        "$ROOT/patches/xenonrecomp-mojorecomp-runtime.patch"
fi

if ! rg -q 'InternalFields' "$WORK/XenonRecomp/XenonUtils/xbox.h"; then
    git -C "$WORK/XenonRecomp" apply --unidiff-zero --check \
        "$ROOT/patches/xenonrecomp-mojorecomp-linux.patch"
    git -C "$WORK/XenonRecomp" apply --unidiff-zero \
        "$ROOT/patches/xenonrecomp-mojorecomp-linux.patch"
fi

if ! rg -q 'MOJORECOMP_XENOS_BOOL_EXEC' \
    "$WORK/XenosRecomp/XenosRecomp/shader_recompiler.cpp"; then
    git -C "$WORK/XenosRecomp" apply --check \
        "$ROOT/patches/xenosrecomp-mojorecomp-runtime.patch"
    git -C "$WORK/XenosRecomp" apply \
        "$ROOT/patches/xenosrecomp-mojorecomp-runtime.patch"
fi

cmake -S "$WORK/XenonRecomp" -B "$BUILD/XenonRecomp" \
    -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build "$BUILD/XenonRecomp" --target XenonRecomp --parallel

cmake -S "$ROOT/tools/ffmpeg-rexglue" -B "$BUILD/FFmpeg" \
    -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang \
    -DFFMPEG_ROOT="$THIRD_PARTY/FFmpeg"
cmake --build "$BUILD/FFmpeg" --target libavcodec --parallel

printf 'Linux recompiler and XMA decoder toolchains are ready. Use python3 tools/recompile.py after configuring the local game input.\n'
