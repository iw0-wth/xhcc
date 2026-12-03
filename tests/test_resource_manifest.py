"""Compile/run the real resource verifier, native and optionally WASI.
XH_RESOURCE_CC: JSON compiler argv; XH_RESOURCE_RUN: JSON runtime argv.
Default uses CC/gcc natively; WASI compiler requires XH_RESOURCE_RUN.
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
#include "xh_resource_manifest.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static long attempt, failed = -1;
void *rm_test_malloc(size_t n) {
    if (attempt++ == failed) return NULL;
    return malloc(n);
}
int main(int argc, char **argv) {
    XhResourceSet *set = (XhResourceSet *)1;
    char error[160]; int rc;
    if (argc < 2) return 10;
    if (argc > 3) failed = strtol(argv[3], NULL, 10);
    rc = xh_resources_load(argv[1], &set, error, sizeof(error));
    if (rc) {
        if (set) return 11;
        fprintf(stderr, "%s\n", error); return 1;
    }
    if (argc > 2) printf("%d\n", xh_resources_contains(set, argv[2]));
    xh_resources_free(set);
    xh_resources_free(NULL);
    return 0;
}
'''


def sha(data):
    return hashlib.sha256(data).hexdigest()


class ResourceManifest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='resource-test-', dir=ROOT / 'build')
        cls.build = Path(cls.temp.name)
        cc = json.loads(os.environ.get('XH_RESOURCE_CC', 'null'))
        if not cc:
            cc = [os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe']
        cls.runtime = json.loads(os.environ.get('XH_RESOURCE_RUN', '[]'))
        cls.exe = cls.build / ('verify.wasm' if cls.runtime else 'verify.exe')
        harness = cls.build / 'harness.c'
        harness.write_text(HARNESS)
        obj = cls.build / 'resource.o'
        common = [*cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include')]
        subprocess.run([*common, '-Dmalloc=rm_test_malloc', '-c', str(ROOT / 'src/make/resource_manifest.c'), '-o', str(obj)], check=True)
        subprocess.run([*common, str(harness), str(obj), str(ROOT / 'src/make/sha256.c'), '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=self.build)
        self.dir = Path(self.tmp.name)
        (self.dir / 'source space.c').write_bytes(b'input\0data')
        (self.dir / 'generated.h').write_bytes(b'#define VALUE 1\n')
        (self.dir / 'sources').mkdir()
        (self.dir / 'sources/a').write_bytes(b'a')
        (self.dir / 'sources/a b').mkdir()
        (self.dir / 'sources/.hidden').write_bytes(b'h')
        self.records = ['input\t' + sha(b'input\0data') + '\tsource space.c',
                        'output\t' + sha(b'#define VALUE 1\n') + '\tgenerated.h',
                        'directory\t' + sha(b'F\t.hidden\nF\ta\nD\ta b\n') + '\tsources']

    def tearDown(self):
        self.tmp.cleanup()

    def run_manifest(self, records=None, raw=None, success=True, query='generated.h', alloc=None):
        manifest = self.dir / 'resources.txt'
        manifest.write_bytes(raw if raw is not None else ('XHRESOURCES 1\n' + '\n'.join(self.records if records is None else records) + '\n').encode())
        before = (self.dir / 'generated.h').read_bytes() if (self.dir / 'generated.h').exists() else None
        args = [*self.runtime, str(self.exe), 'resources.txt', query]
        if alloc is not None:
            args.append(str(alloc))
        proc = subprocess.run(args, cwd=self.dir, text=True, capture_output=True, timeout=30)
        self.assertEqual(proc.returncode == 0, success, proc.stdout + proc.stderr)
        after = (self.dir / 'generated.h').read_bytes() if (self.dir / 'generated.h').exists() else None
        self.assertEqual(before, after)
        return proc

    def test_success_and_exact_queries(self):
        self.assertEqual(self.run_manifest().stdout, '1\n')
        self.assertEqual(self.run_manifest(query='./generated.h').stdout, '0\n')
        self.assertEqual(self.run_manifest(query='source space.c').stdout, '0\n')

    def test_crlf_and_parent_paths(self):
        self.run_manifest(raw=('XHRESOURCES 1\r\n' + '\r\n'.join(self.records) + '\r\n').encode())
        self.run_manifest(records=[self.records[0].replace('source space.c', './source space.c')])

    def test_changed_or_deleted_inputs_and_outputs(self):
        for name in ['source space.c', 'generated.h']:
            p = self.dir / name
            original = p.read_bytes()
            p.write_bytes(b'changed')
            self.assertIn('digest mismatch', self.run_manifest(success=False).stderr)
            p.unlink()
            self.assertIn('cannot hash', self.run_manifest(success=False).stderr)
            p.write_bytes(original)

    def test_added_removed_and_changed_directory_types(self):
        extra = self.dir / 'sources/new.c'
        extra.write_bytes(b'new')
        self.run_manifest(success=False)
        extra.unlink()
        (self.dir / 'sources/a').unlink()
        self.run_manifest(success=False)
        (self.dir / 'sources/a').mkdir()
        self.run_manifest(success=False)

    def test_directory_membership_does_not_hash_contents(self):
        (self.dir / 'sources/a').write_bytes(b'changed contents')
        self.run_manifest()

    def test_strict_schema(self):
        variants = [b'', b'XHRESOURCES 2\n', b'XHRESOURCES 1', b'XHRESOURCES 1\n\n',
                    b'XHRESOURCES 1\n' + b'x' * 2048 + b'\n', b'XHRESOURCES 1\ninput\x00x\n']
        for raw in variants:
            with self.subTest(raw=raw[:40]):
                self.run_manifest(raw=raw, success=False)
        for rec in ['other\t' + '0' * 64 + '\tx',
                    'input\t' + 'A' * 64 + '\tx',
                    'input\t' + '0' * 63 + '\tx',
                    'input\t' + '0' * 64 + '\t/x',
                    'input\t' + '0' * 64 + '\ta\\b',
                    'input\t' + '0' * 64 + '\tx\ty']:
            self.run_manifest(records=[rec], success=False)
        for rec in self.records:
            self.assertIn('duplicate', self.run_manifest(records=[rec, rec], success=False).stderr)

    def test_limits_and_allocation_failures(self):
        # Distinct textual aliases reach the manifest byte cap before record
        # count/heap caps, while referring to the same real file.
        aliases = []
        for i in range(8192):
            prefix = ''.join('./' if i & (1 << j) else './/' for j in range(13))
            aliases.append('input\t' + sha(b'input\0data') + '\t' + prefix * 2 + 'source space.c')
        self.assertIn('byte limit', self.run_manifest(records=aliases, success=False).stderr)
        # Fail every allocation in a valid fixture; successful later indices prove
        # the traversal reaches completion. The harness also checks *out == NULL.
        successes = 0
        for i in range(16):
            manifest = self.dir / 'resources.txt'
            manifest.write_text('XHRESOURCES 1\n' + '\n'.join(self.records) + '\n')
            proc = subprocess.run([*self.runtime, str(self.exe), 'resources.txt', 'generated.h', str(i)], cwd=self.dir, text=True, capture_output=True, timeout=30)
            self.assertIn(proc.returncode, (0, 1), proc.stderr)
            successes += proc.returncode == 0
        self.assertGreater(successes, 0)
        self.run_manifest(records=['input\t' + '0' * 64 + '\t' + 'x' * 512], success=False)

    def test_record_output_and_directory_caps(self):
        for kind, limit, name, digest in [
                ('output', 512, 'generated.h', sha(b'#define VALUE 1\n')),
                ('directory', 512, 'sources', sha(b'F\t.hidden\nF\ta\nD\ta b\n')),
                ('input', 8192, 'source space.c', sha(b'input\0data'))]:
            records = []
            for i in range(limit + 1):
                alias = ''.join('./' if i & (1 << j) else './/' for j in range(14)) + name
                records.append(kind + '\t' + digest + '\t' + alias)
            self.assertIn('count limit', self.run_manifest(records=records, success=False).stderr)

    def test_live_heap_budget(self):
        # Long aliases exceed retained-path budget before byte/count limits.
        records = []
        for i in range(2400):
            alias = ''.join('./' if i & (1 << j) else './/' for j in range(13)) * 9 + 'source space.c'
            records.append('input\t' + sha(b'input\0data') + '\t' + alias)
        inventory = self.dir / 'inventory'
        inventory.mkdir()
        names = [f'{i:05d}' + 'x' * 45 for i in range(5000)]
        for name in names:
            (inventory / name).touch()
        digest = sha(''.join('F\t' + name + '\n' for name in names).encode())
        records.append('directory\t' + digest + '\tinventory')
        proc = self.run_manifest(records=records, success=False)
        self.assertIn('allocation limit', proc.stderr)

    def test_host_producer_interoperability(self):
        import importlib.util
        spec = importlib.util.spec_from_file_location('prepare_resources', ROOT / 'tools/prepare_resources.py')
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
        module.prepare_manifest(self.dir, 'resources.txt',
                                inputs=['source space.c'], outputs=['generated.h'],
                                directories=['sources'])
        raw = (self.dir / 'resources.txt').read_bytes()
        self.assertEqual(self.run_manifest(raw=raw).stdout, '1\n')

    def test_symlink_and_special_types(self):
        if os.name == 'nt':
            self.skipTest('native Windows symlink privilege is not assumed')
        link = self.dir / 'linked'
        link.symlink_to('source space.c')
        self.run_manifest(records=['input\t' + sha(b'input\0data') + '\tlinked'], success=False)
        (self.dir / 'sources/link').symlink_to('../source space.c')
        self.run_manifest(success=False)

    def test_directory_entry_limit(self):
        crowded = self.dir / 'crowded'
        crowded.mkdir()
        for i in range(8193):
            (crowded / str(i)).touch()
        self.assertIn('cannot hash', self.run_manifest(records=['directory\t' + sha(b'') + '\tcrowded'], success=False).stderr)

    def test_empty_set(self):
        self.assertEqual(self.run_manifest(raw=b'XHRESOURCES 1\n').stdout, '0\n')


if __name__ == '__main__':
    unittest.main()
