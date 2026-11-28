"""Standalone source-SDK simple32 demonstration; no compiler/Wasm package build."""
from pathlib import Path
import os
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXAMPLE = ROOT / "examples/third-party/simple32-engine"


def tool(env, candidates):
    value = os.environ.get(env)
    if value:
        return value
    for candidate in candidates:
        found = shutil.which(candidate)
        if found:
            return found
        if Path(candidate).is_file():
            return candidate
    raise AssertionError(f"required tool {env} missing; tried {candidates}")


class ThirdPartyEngineTests(unittest.TestCase):
    def test_native_and_wasi(self):
        env = os.environ.copy()
        # D:\miniconda3 Python can be invoked directly without activating conda.
        bins = [Path(os.sys.executable).parent / "Library/bin",
                Path(r"D:\miniconda3\Library\bin"), Path(r"D:\msys64\ucrt64\bin")]
        env["PATH"] = os.pathsep.join(str(p) for p in bins if p.is_dir()) + os.pathsep + env.get("PATH", "")
        native = tool("CC", ["gcc", r"D:\msys64\ucrt64\bin\gcc.exe"])
        sdk = Path(os.environ.get("WASI_SDK_PATH", r"D:\wasi-sdk-34.0-x86_64-windows"))
        wasi = tool("WASI_CC", [str(sdk / "bin/clang.exe"), str(sdk / "bin/clang")])
        runtime = tool("WASMTIME", ["wasmtime", r"C:\Program Files\Wasmtime\bin\wasmtime.exe"])
        with tempfile.TemporaryDirectory(prefix="xh-simple32-") as tmp:
            sdk_headers = Path(tmp) / "sdk"
            sdk_headers.mkdir()
            for header in ("xh_engine.h", "xh_engine_ir.h"):
                shutil.copyfile(ROOT / "include" / header, sdk_headers / header)
            for kind, compiler in (("native", native), ("wasi", wasi)):
                with self.subTest(kind=kind):
                    output = Path(tmp) / ("simple32.wasm" if kind == "wasi" else "simple32.exe")
                    command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror",
                               "-I", str(sdk_headers),
                               str(EXAMPLE / "simple32_engine.c"), str(EXAMPLE / "demo.c"),
                               str(ROOT / "src/engine/engine_host.c"),
                               str(ROOT / "src/engine/neutral_ir.c"), "-o", str(output)]
                    if kind == "wasi":
                        # Explicit frames and staged objects are deliberately bounded but large.
                        command += ["-Wl,-z,stack-size=4194304"]
                    compiled = subprocess.run(command, env=env, capture_output=True, text=True)
                    self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
                    run = subprocess.run([runtime, str(output)] if kind == "wasi" else [str(output)],
                                         env=env, capture_output=True, text=True)
                    self.assertEqual(run.returncode, 0, run.stdout + run.stderr)
                    self.assertIn("result=42 base=93 fast=78", run.stdout)
                    self.assertIn("cross-object relocation=42", run.stdout)
                    self.assertIn("local collision=42", run.stdout)
                    self.assertIn("missing export unresolved", run.stdout)
                    self.assertIn("weak precedence and atomic link failure OK", run.stdout)
                    self.assertIn("CPU preflight OK", run.stdout)
                    self.assertIn("allocation cleanup OK", run.stdout)
                    print(f"{kind}: {run.stdout.strip()}")


if __name__ == "__main__":
    unittest.main()
