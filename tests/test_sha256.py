"""Compile the actual incremental C99 SHA-256 on native GCC and WASI.

All generated files stay in build/sha256-proof. No project application rebuild,
network, optional Python package, or complete-file read is needed by the C code.
HOST_CC, WASI_SDK_PATH and WASMTIME override local tool locations. Missing tools
are reported as unittest skips, never successful execution of that target.
"""
from pathlib import Path
import hashlib
import os
import random
import shutil
import struct
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / "build" / "sha256-proof"
HARNESS = r'''
#include "xh_sha256.h"
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif
static int read_u32(uint32_t *out) {
    unsigned char b[4];
    size_t n = fread(b, 1, 4, stdin);
    if (!n && feof(stdin)) return 0;
    if (n != 4) return -1;
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return 1;
}
static int contract_checks(void) {
    XhSha256 a, b;
    unsigned char zeros[64] = {0}, da[32], db[32], all[32];
    char text[67];
    unsigned i;
    xh_sha256_init(&a);
    a.bytes = UINT64_MAX - 63;
    xh_sha256_update(&a, zeros, 64);
    if (a.bytes != 0 || a.used != 0) return 10;
    /* Length encoding retains only the low 64 bits of the bit count. */
    xh_sha256_init(&a);
    xh_sha256_update(&a, "abc", 3);
    b = a;
    b.bytes += UINT64_C(1) << 61;
    xh_sha256_final(&a, da);
    xh_sha256_final(&b, db);
    if (memcmp(da, db, 32)) return 11;
    xh_sha256_init(&a);
    if (a.bytes || a.used || a.state[0] != UINT32_C(0x6a09e667)) return 12;
    for (i = 0; i < 32; ++i) all[i] = (unsigned char)(i * 8 + 7);
    memset(text, '!', sizeof text);
    xh_sha256_hex(all, text + 1);
    if (text[0] != '!' || text[66] != '!' || text[65] != 0) return 13;
    if (strcmp(text + 1, "070f171f272f373f474f575f676f777f878f979fa7afb7bfc7cfd7dfe7eff7ff"))
        return 14;
    return 0;
}
int main(void) {
    XhSha256 ctx;
    unsigned char buffer[4096];
    struct { unsigned char before, digest[32], after; } result;
    char text[65];
    uint32_t len, seed;
    int rc;
#ifdef _WIN32
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) return 15;
#endif
    rc = contract_checks();
    if (rc) return rc;
    while ((rc = read_u32(&len)) == 1) {
        if (read_u32(&seed) != 1) return 20;
        xh_sha256_init(&ctx);
        xh_sha256_update(&ctx, NULL, 0);
        while (len) {
            size_t n = len < sizeof buffer ? (size_t)len : sizeof buffer;
            size_t at = 0;
            if (fread(buffer, 1, n, stdin) != n) return 21;
            while (at < n) {
                size_t part = n - at;
                if (seed == 1) part = 1;
                else if (seed) {
                    seed = seed * UINT32_C(1664525) + UINT32_C(1013904223);
                    part = (size_t)(seed % 127) + 1;
                    if (part > n - at) part = n - at;
                }
                xh_sha256_update(&ctx, buffer + at, part);
                xh_sha256_update(&ctx, NULL, 0);
                at += part;
            }
            len -= (uint32_t)n;
        }
        result.before = 0xa5; result.after = 0x5a;
        xh_sha256_final(&ctx, result.digest);
        if (result.before != 0xa5 || result.after != 0x5a) return 22;
        xh_sha256_hex(result.digest, text);
        puts(text);
    }
    return rc == 0 && !ferror(stdin) ? 0 : 23;
}
'''


def existing_tool(override, candidates):
    if override:
        return shutil.which(override) or (override if Path(override).is_file() else None)
    for candidate in candidates:
        found = shutil.which(candidate)
        if found:
            return found
        if Path(candidate).is_file():
            return str(candidate)
    return None


def tool_env():
    env = os.environ.copy()
    py = Path(sys.executable).parent
    paths = [str(py), str(py / "Library" / "bin"),
             r"D:\miniconda3\Library\bin", r"D:\msys64\ucrt64\bin"]
    env["PATH"] = os.pathsep.join(paths + [env.get("PATH", "")])
    return env


def vectors():
    known = [
        (b"", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"),
        (b"abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"),
        (b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
         "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"),
        (b"abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
         b"hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu",
         "cf5b16a778af8380036ce59e7b0492370b249b11e8f07a51afac45037afee9d1"),
        (b"a" * 1000000,
         "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0"),
    ]
    cases = []
    for data, expected in known:
        assert hashlib.sha256(data).hexdigest() == expected
        for seed in ([0, 2, 0xdeadbeef] if len(data) > 100000 else [0, 1, 2, 0xdeadbeef]):
            cases.append((data, seed, expected))
    rng = random.Random(0x256)
    for n in [1, 2, 54, 55, 56, 57, 62, 63, 64, 65, 66,
              119, 120, 127, 128, 129, 255, 256, 4095, 4096, 4097]:
        data = bytes(rng.randrange(256) for _ in range(n))
        for seed in [0, 1, 0x12345678, 0xffffffff]:
            cases.append((data, seed, hashlib.sha256(data).hexdigest()))
    for _ in range(100):
        data = bytes(rng.randrange(256) for _ in range(rng.randrange(16385)))
        cases.append((data, rng.randrange(2, 2**32), hashlib.sha256(data).hexdigest()))
    return cases


class Sha256(unittest.TestCase):
    def compile_and_compare(self, target, cc, runner):
        OUT.mkdir(parents=True, exist_ok=True)
        source = OUT / (target + "_harness.c")
        source.write_text(HARNESS, encoding="utf-8")
        binary = OUT / (target + (".wasm" if target == "wasi" else ".exe"))
        command = [cc, "-std=c99", "-O2", "-Wall", "-Wextra", "-Werror", "-pedantic"]
        if target == "wasi":
            command.append("--target=wasm32-wasip1")
        command += ["-I", str(ROOT / "include"), str(source),
                    str(ROOT / "src" / "make" / "sha256.c"), "-o", str(binary)]
        compiled = subprocess.run(command, cwd=ROOT, env=tool_env(),
                                  capture_output=True, text=True, timeout=120)
        self.assertEqual(compiled.returncode, 0, compiled.stdout + compiled.stderr)
        cases = vectors()
        payload = b"".join(struct.pack("<II", len(data), seed) + data
                           for data, seed, _ in cases)
        ran = subprocess.run(runner + [str(binary)], input=payload, cwd=ROOT,
                             env=tool_env(), capture_output=True, timeout=120)
        self.assertEqual(ran.returncode, 0, ran.stderr.decode(errors="replace"))
        self.assertEqual(ran.stdout.decode().splitlines(), [case[2] for case in cases])
        print("PASS {}: {} actual-C SHA-256 vectors; NIST, million-a, padding, "
              "random chunks, reuse, counter wrap, hex/canaries".format(target, len(cases)))

    def test_native_gcc(self):
        cc = existing_tool(os.environ.get("HOST_CC"),
                           ["gcc", r"D:\msys64\ucrt64\bin\gcc.exe"])
        if not cc:
            self.skipTest("native GCC not available (set HOST_CC)")
        self.compile_and_compare("native", cc, [])

    def test_wasi_actual_c(self):
        sdk = Path(os.environ.get("WASI_SDK_PATH", r"D:\wasi-sdk-34.0-x86_64-windows"))
        cc = existing_tool(None, [sdk / "bin" / "clang.exe", sdk / "bin" / "clang"])
        vm = existing_tool(os.environ.get("WASMTIME"),
                           ["wasmtime", r"C:\Program Files\Wasmtime\bin\wasmtime.exe"])
        if not cc or not vm:
            self.skipTest("WASI SDK or Wasmtime not available")
        self.compile_and_compare("wasi", cc, [vm, "run"])


if __name__ == "__main__":
    unittest.main()
