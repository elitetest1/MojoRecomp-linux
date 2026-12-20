from __future__ import annotations

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
XENON_WORK = ROOT / "thirdparty" / "work" / "XenonRecomp"
if sys.platform == "win32":
    RECOMP_NAME = "XenonRecomp.exe"
    BUILD_ROOT = ROOT / "thirdparty" / "build"
elif sys.platform.startswith("linux"):
    RECOMP_NAME = "XenonRecomp"
    BUILD_ROOT = ROOT / "thirdparty" / "build" / "Linux"
else:
    raise RuntimeError("The maintained XenonRecomp toolchain supports Windows and Linux hosts only")
RECOMP = (
    BUILD_ROOT / "XenonRecomp" / "XenonRecomp" / RECOMP_NAME
)
CONFIG = ROOT / "config" / "CrashOfTheTitans.toml"
CONTEXT = XENON_WORK / "XenonUtils" / "ppc_context.h"
RECOMPILER_SOURCE = XENON_WORK / "XenonRecomp" / "recompiler.cpp"
GENERATED = ROOT / "ppc"

parser = argparse.ArgumentParser(description="Recompile the Crash of the Titans game image")
parser.add_argument(
    "--xex",
    type=Path,
    help="path to a locally owned default.xex (defaults to the configured path)",
)
args = parser.parse_args()


def require(path: Path, label: str) -> None:
    if not path.exists():
        raise RuntimeError(f"{label} is missing: {path}")


for path, label in (
    (RECOMP, "XenonRecomp"),
    (CONFIG, "config"),
    (CONTEXT, "PPC context header"),
    (RECOMPILER_SOURCE, "XenonRecomp source"),
):
    require(path, label)

recompiler_text = RECOMPILER_SOURCE.read_text(encoding="utf-8")
for marker in (
    "switch ({}.u32)",
    "PPC_INST_DCBST",
    "PPC_INST_FRSQRTE",
    "PPC_INST_LVXL128",
    "PPC_INST_STVLXL128",
    "PPC_INST_VANDC",
    "Context-safe register localization",
    "PPC_CONFIG_PRESERVE_LOCAL_CONTEXT_STORAGE",
):
    if marker not in recompiler_text:
        patch_hint = (
            "Run tools/apply-xenon-patches.bat first."
            if sys.platform == "win32"
            else "Run tools/setup-linux.sh first."
        )
        raise RuntimeError(
            f"MojoRecomp Xenon runtime patch is incomplete ({marker} missing). "
            f"{patch_hint}"
        )

GENERATED.mkdir(parents=True, exist_ok=True)
recompile_config = CONFIG
if args.xex is not None:
    xex_path = args.xex.resolve()
    if not xex_path.is_file():
        raise RuntimeError("The supplied XEX file does not exist or is not a file")

    config_text = CONFIG.read_text(encoding="utf-8")
    config_values = {
        "file_path": os.path.relpath(xex_path, CONFIG.parent),
        "out_directory_path": os.path.relpath(GENERATED.resolve(), CONFIG.parent),
        "switch_table_file_path": "CrashOfTheTitans_switch_tables.toml",
    }
    for key, value in config_values.items():
        config_text, count = re.subn(
            rf"^{key}\s*=\s*.*$",
            f"{key} = {json.dumps(value)}",
            config_text,
            count=1,
            flags=re.MULTILINE,
        )
        if count != 1:
            raise RuntimeError(f"Could not override {key} in the maintained COT config")

    with tempfile.NamedTemporaryFile(
        mode="w",
        encoding="utf-8",
        newline="",
        prefix=".CrashOfTheTitans.",
        suffix=".toml",
        dir=CONFIG.parent,
        delete=False,
    ) as temporary_config_file:
        recompile_config = Path(temporary_config_file.name)
        temporary_config_file.write(config_text)

    try:
        subprocess.run([str(RECOMP), str(recompile_config), str(CONTEXT)], cwd=ROOT, check=True)
    finally:
        recompile_config.unlink(missing_ok=True)
else:
    subprocess.run([str(RECOMP), str(recompile_config), str(CONTEXT)], cwd=ROOT, check=True)

generated_context = GENERATED / "ppc_context.h"
require(generated_context, "generated PPC context")
context_text = generated_context.read_text(encoding="utf-8")

mmio_pattern = re.compile(
    r"#ifndef PPC_MM_STORE_U32\s*\r?\n"
    r"#define PPC_MM_STORE_U32\(x, y\)\s+PPC_STORE_U32\(x, y\)\r?\n"
    r"#endif",
    re.MULTILINE | re.DOTALL,
)
mmio_replacement = """extern "C" void MojoRecompMmioStoreU32(uint8_t* base, uint32_t address, uint32_t value);

#ifndef PPC_MM_STORE_U32
#define PPC_MM_STORE_U32(x, y)  MojoRecompMmioStoreU32(base, uint32_t(x), uint32_t(y))
#endif"""
context_text, count = mmio_pattern.subn(mmio_replacement, context_text, count=1)
if count != 1:
    raise RuntimeError("Could not install MojoRecomp MMIO U32 hook in generated ppc_context.h")

call_pattern = re.compile(
    r"#ifndef PPC_CALL_INDIRECT_FUNC\s*\r?\n"
    r"#define PPC_CALL_INDIRECT_FUNC\(x\) \(PPC_LOOKUP_FUNC\(base, x\)\)\(ctx, base\)\r?\n"
    r"#endif",
    re.MULTILINE | re.DOTALL,
)
call_replacement = """extern "C" void MojoRecompTraceIndirectCall(uint32_t target, uint32_t lr, uint32_t object);

#ifndef PPC_CALL_INDIRECT_FUNC
#define PPC_CALL_INDIRECT_FUNC(x) (MojoRecompTraceIndirectCall(uint32_t(x), uint32_t(ctx.lr), ctx.r3.u32), (PPC_LOOKUP_FUNC(base, x))(ctx, base))
#endif"""
context_text, count = call_pattern.subn(call_replacement, context_text, count=1)
if count != 1:
    raise RuntimeError("Could not install MojoRecomp indirect-call crash breadcrumb in generated ppc_context.h")

generated_context.write_text(context_text, encoding="utf-8", newline="")
files = [path for path in GENERATED.iterdir() if path.is_file()]
total_bytes = sum(path.stat().st_size for path in files)
print(f"Generated {len(files)} files ({total_bytes} bytes) in ppc\\")
