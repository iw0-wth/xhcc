"""Exercise the production resource gate, including its bounded collision chains.
Uses the same native/WASI compiler/runtime environment as test_resource_manifest.
No filesystem or hashing algorithm is mocked.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void ark_log(const char *fmt, ...) { (void)fmt; }
static size_t comparisons, live, peak, calls;
static long fail_at = -1;
static int counted_strcmp(const char *a, const char *b) {
    ++comparisons; return strcmp(a, b);
}
static void *counted_malloc(size_t n) {
    size_t *p;
    if ((long)calls++ == fail_at) return NULL;
    p = malloc(n + sizeof(size_t));
    if (!p) return NULL;
    *p = n; live += n; if (live > peak) peak = live;
    return p + 1;
}
static void counted_free(void *v) {
    size_t *p;
    if (!v) return;
    p = (size_t *)v - 1; live -= *p; free(p);
}
#define strcmp counted_strcmp
#define malloc counted_malloc
#define free counted_free
#include RESOURCE_SOURCE
#undef strcmp
#undef malloc
#undef free
int main(int argc, char **argv) {
    XhResourceSet *set = NULL; char error[256]; int rc;
    if (argc < 2) return 10;
    if (argc > 2) fail_at = strtol(argv[2], NULL, 10);
    rc = xh_resources_load(argv[1], &set, error, sizeof(error));
    if (rc) fprintf(stderr, "%s\n", error);
    if (rc && set) return 11;
    xh_resources_free(set);
    printf("rc=%d peak=%lu comparisons=%lu live=%lu calls=%lu\n", rc,
           (unsigned long)peak, (unsigned long)comparisons,
           (unsigned long)live, (unsigned long)calls);
    return live ? 12 : rc ? 1 : 0;
}
'''


class ResourceGateEfficiency(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='resource-efficiency-', dir=ROOT / 'build')
        cls.build = Path(cls.temp.name)
        cls.cc = json.loads(os.environ.get('XH_RESOURCE_CC', 'null')) or [os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe']
        cls.runtime = json.loads(os.environ.get('XH_RESOURCE_RUN', '[]'))
        cls.exe = cls.build / ('probe.wasm' if cls.runtime else 'probe.exe')
        cls.compile_probe(ROOT / 'src/make/resource_manifest.c', cls.exe)
        cls.data = cls.build / 'data'
        cls.data.mkdir()
        # 8192 short real paths are bounded, portable, and necessarily exercise
        # collisions in the production 2048-bucket table.
        for i in range(8193):
            (cls.data / f'f{i:04d}').write_bytes(b'x')
        digest = hashlib.sha256(b'x').hexdigest()
        cls.records = [f'input\t{digest}\tf{i:04d}' for i in range(8193)]

    @classmethod
    def compile_probe(cls, source, exe):
        harness = cls.build / (exe.stem + '.c')
        harness.write_text(HARNESS)
        subprocess.run([*cls.cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include'),
                        '-DRESOURCE_SOURCE="' + source.as_posix() + '"', str(harness),
                        str(ROOT / 'src/make/sha256.c'), str(ROOT / 'src/platform/wasi/flash_fs_host.c'),
                        '-o', str(exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_gate(self, records, progress=None, fail=None):
        manifest = self.data / 'resources.txt'
        manifest.write_text('XHRESOURCES 1\n' + '\n'.join(records) + '\n')
        env = os.environ.copy()
        env.pop('XHCC_RESOURCE_PROGRESS', None)
        if progress is not None:
            env['XHCC_RESOURCE_PROGRESS'] = progress
        # WASI runtime must explicitly inherit this opt-in variable.
        args = list(self.runtime)
        if progress is not None and args:
            args += ['--env', 'XHCC_RESOURCE_PROGRESS=' + progress]
        args += [str(self.exe), 'resources.txt']
        if fail is not None:
            args.append(str(fail))
        p = subprocess.run(args, cwd=self.data, env=env, capture_output=True, text=True, timeout=120)
        self.assertIn(p.returncode, (0, 1), p.stderr)
        stats = dict(item.split('=') for item in p.stdout.strip().split())
        self.assertEqual(stats['live'], '0')
        return p, {k: int(v) for k, v in stats.items()}

    def test_8192_collision_chains_and_last_duplicate(self):
        p, stats = self.run_gate(self.records[:8192])
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stderr, '')
        self.assertLess(stats['peak'], 1024 * 1024)
        self.assertLess(stats['comparisons'], 100000)
        # Duplicate at the last permitted record; overflow retains count priority.
        p, _ = self.run_gate(self.records[:8191] + [self.records[0]])
        self.assertIn('duplicate record', p.stderr)
        p, _ = self.run_gate(self.records)
        self.assertIn('record count limit', p.stderr)

    def test_exact_kind_path_and_order(self):
        base = self.records[0]
        for records in ([base, base.replace('input', 'output', 1)],
                        [base, base.replace('f0000', './f0000')],
                        list(reversed(self.records[:200]))):
            self.assertEqual(self.run_gate(records)[0].returncode, 0)
        # Case-sensitive textual identity even on a case-insensitive host FS.
        (self.data / 'CaseFile').write_bytes(b'x')
        (self.data / 'casefile').write_bytes(b'x')
        self.assertEqual(self.run_gate([base.replace('f0000', 'CaseFile'),
                                       base.replace('f0000', 'casefile')])[0].returncode, 0)
        bad = base.replace('f0000', 'missing')
        self.assertIn('cannot hash', self.run_gate([bad, base, base])[0].stderr)
        self.assertIn('duplicate', self.run_gate([base, base, bad])[0].stderr)

    def test_progress_and_oom(self):
        for invalid in ('0', '-1', 'abc', '1x', '42949672960'):
            self.assertEqual(self.run_gate(self.records[:3], progress=invalid)[0].stderr, '')
        p, _ = self.run_gate(self.records[:3], progress='2')
        self.assertIn('running completed=2 total=unknown limit=8192 bytes=2 path=f0001', p.stderr)
        self.assertIn('done completed=3 total=unknown limit=8192 bytes=3', p.stderr)
        self.assertIn('clock=', p.stderr)
        bad = self.records[2].replace('f0002', 'missing')
        p, _ = self.run_gate(self.records[:2] + [bad], progress='1')
        self.assertIn('failed completed=2 total=unknown limit=8192 bytes=2 path=missing', p.stderr)
        before = sorted(p.name for p in self.data.iterdir())
        for attempt in range(5):
            p, _ = self.run_gate(self.records[:3], fail=attempt)
            self.assertEqual(p.returncode, 1)
            self.assertIn('allocation limit', p.stderr)
        self.assertEqual(before, sorted(p.name for p in self.data.iterdir()))


if __name__ == '__main__':
    unittest.main()
