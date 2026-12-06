"""Compile actual C receipt/SHA/spool code; Python only drives fixtures.
XH_RECEIPT_CC / XH_RECEIPT_RUN are JSON argv for optional WASI execution.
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
#include "xh_build_receipt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <stdint.h>
static size_t live, peak, attempts;
static long fail_at = -1;
typedef union Allocation { size_t bytes; long double ld; void *p; } Allocation;
void *receipt_malloc(size_t n) {
    Allocation *p;
    if ((long)attempts++ == fail_at) return NULL;
    p = malloc(sizeof(*p) + n); if (!p) return NULL;
    p->bytes = n; live += n; if (live > peak) peak = live; return p + 1;
}
void *receipt_calloc(size_t a, size_t b) { void *p = receipt_malloc(a*b); if(p) memset(p,0,a*b); return p; }
void receipt_free(void *p) { if(p) { Allocation *h = (Allocation*)p-1; live -= h->bytes; free(h); } }
void ark_log(const char *fmt, ...) { (void)fmt; }
int main(int argc, char **argv) {
    char e[256], o[512]="sentinel", d[512]="sentinel"; int rc;
    const char *headers[2048]; size_t i, n = 1;
    XhBuildReceiptFields f;
    if(argc < 4) return 10;
    if (getenv("FAIL_ALLOC")) fail_at = strtol(getenv("FAIL_ALLOC"), NULL, 10);
    if(!strcmp(argv[1], "write")) {
        if(argc > 4) n = (size_t)strtoul(argv[4],NULL,10);
        if(n > 2048) n = 2048;
        for(i=0;i<n;++i) headers[i]="header.h";
        f.toolchain_contract=argv[3]; f.object_path="out.o"; f.dependency_path="out.P";
        f.source_path="source.c"; f.headers=headers; f.header_count=n;
        rc=xh_build_receipt_write(!strcmp(argv[2],"@unicode") ? "\xe6\x94\xb6\xe6\x8d\xae.txt" : argv[2],&f,e,sizeof(e));
    } else rc=xh_build_receipt_verify(!strcmp(argv[2],"@unicode") ? "\xe6\x94\xb6\xe6\x8d\xae.txt" : argv[2],argv[3],o,d,e,sizeof(e));
    if(rc && (strcmp(argv[1],"write") && (*o || *d))) return 11;
    if(live || peak > XH_RECEIPT_HEAP_MAX) return 12;
    fprintf(stderr,"rc=%d peak=%lu live=%lu %s\n",rc,(unsigned long)peak,(unsigned long)live,e);
    if(!rc && strcmp(argv[1],"write")) printf("%s\n%s\n",o,d);
    return rc;
}
'''


class BuildReceipt(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        (ROOT / 'build').mkdir(exist_ok=True)
        cls.temp = tempfile.TemporaryDirectory(prefix='receipt-test-', dir=ROOT / 'build')
        cls.build = Path(cls.temp.name)
        cc = json.loads(os.environ.get('XH_RECEIPT_CC', 'null')) or [os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe']
        if os.name == 'nt' and Path(cc[0]).is_absolute():
            os.environ['PATH'] = str(Path(cc[0]).parent) + os.pathsep + os.environ.get('PATH', '')
        cls.runtime = json.loads(os.environ.get('XH_RECEIPT_RUN', '[]'))
        cls.exe = cls.build / ('receipt.wasm' if cls.runtime else 'receipt.exe')
        harness = cls.build / 'harness.c'
        harness.write_text(HARNESS)
        flags = [*cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include')]
        obj = cls.build / 'receipt.o'
        subprocess.run([*flags, '-fstack-usage', '-Dmalloc=receipt_malloc', '-Dcalloc=receipt_calloc', '-Dfree=receipt_free', '-c', str(ROOT / 'src/core/build_receipt.c'), '-o', str(obj)], check=True)
        subprocess.run([*flags, str(harness), str(obj), str(ROOT / 'src/make/sha256.c'), str(ROOT / 'src/platform/wasi/flash_fs_host.c'), '-o', str(cls.exe)], check=True)
        for report in cls.build.glob('*.su'):
            print('stack usage: ' + report.read_text().replace('\n', '; '))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.tempdir = tempfile.TemporaryDirectory(dir=self.build)
        self.dir = Path(self.tempdir.name)
        for name, data in [('source.c', b'int x;\n'), ('header.h', b'#define X 1\n'), ('out.o', b'object\0bytes'), ('out.P', b'out.o: source.c header.h\n')]:
            (self.dir / name).write_bytes(data)
        self.contract = 'a' * 64

    def tearDown(self):
        self.tempdir.cleanup()

    def run_c(self, mode='verify', receipt='receipt', contract=None, rc=0, extra=(), env=None):
        runtime = [arg.replace('{cwd}', str(self.dir)) for arg in self.runtime]
        if runtime:
            for key, value in (env or {}).items():
                runtime.extend(['--env', key + '=' + value])
        proc = subprocess.run([*runtime, str(self.exe), mode, receipt, contract or self.contract, *extra], cwd=self.dir, capture_output=True, text=True, encoding='utf-8', env={**os.environ, **(env or {})}, timeout=30)
        self.assertEqual(proc.returncode, rc, proc.stdout + proc.stderr)
        return proc

    def write(self):
        return self.run_c('write')

    def mutate(self, transform, rc=2):
        p = self.dir / 'receipt'
        old = p.read_bytes()
        p.write_bytes(transform(old))
        self.run_c(rc=rc)
        p.write_bytes(old)

    def test_roundtrip_and_contract(self):
        p = self.write()
        self.assertIn('live=0', p.stderr)
        print('small fixture ' + p.stderr.strip())
        self.assertEqual(self.run_c().stdout, 'out.o\nout.P\n')
        self.run_c(contract='b'*64, rc=1)  # effective flags/module contract changed
        self.run_c(contract='A'*64, rc=2)
        data = (self.dir/'receipt').read_text()
        for name in ['source.c', 'header.h', 'out.o', 'out.P']:
            self.assertIn(hashlib.sha256((self.dir/name).read_bytes()).hexdigest()+'\t'+name, data)

    def test_content_and_io(self):
        self.write()
        for name in ['source.c', 'header.h', 'out.o', 'out.P']:
            p = self.dir/name
            old = p.read_bytes()
            p.write_bytes(old+b'changed')
            self.run_c(rc=2)
            p.unlink()
            self.run_c(rc=2)
            p.write_bytes(old)
        self.run_c(receipt='missing', rc=2)

    def test_grammar_and_duplicates(self):
        self.write()
        for transform in [lambda b: b+b'\n', lambda b: b+b'garbage', lambda b: b[:-1],
                          lambda b: b.replace(b'end\n', b''), lambda b: b.replace(b'XHRECEIPT1',b'XHRECEIPT2'),
                          lambda b: b.replace(b'header.h',b'header\x00.h'), lambda b: b.replace(b'header.h',b'header\\h'),
                          lambda b: b.replace(b'header.h',b'\xc0\x80'), lambda b: b.replace(b'header.h',b'x:y'),
                          lambda b: b.replace(b'input\t',b'unknown\t'),
                          lambda b: b.replace(b'end\n', b.splitlines(keepends=True)[5]+b'end\n'),
                          lambda b: b.replace(b'end\n',b'x'*700+b'\nend\n')]:
            self.mutate(transform)
        # Duplicate source as an input is also forbidden.
        self.mutate(lambda b: b.replace(b'end\n',b.splitlines(keepends=True)[4].replace(b'source\t',b'input\t')+b'end\n'))

    def test_immutable_cleanup_and_policy(self):
        self.write()
        old = (self.dir/'receipt').read_bytes()
        self.run_c('write', rc=2)
        self.assertEqual((self.dir/'receipt').read_bytes(),old)
        self.run_c('write',receipt='duplicate',extra=['2'],rc=2)
        self.run_c('write',receipt='policy',env={'XHCC_OUTPUT_POLICY':'bad'},rc=2)
        self.assertFalse((self.dir/'duplicate').exists())
        self.assertFalse((self.dir/'policy').exists())
        self.assertFalse(list(self.dir.glob('*.xhcc-*')))
        self.run_c('write',receipt='safe',env={'XHCC_OUTPUT_POLICY':'no-replace'})

    def test_allocation_failures(self):
        self.write()
        for n in range(3):
            self.run_c(rc=2,env={'FAIL_ALLOC':str(n)})
            self.run_c('write',receipt='fail',rc=2,env={'FAIL_ALLOC':str(n)})
            self.assertFalse((self.dir/'fail').exists())
        self.run_c(env={'FAIL_ALLOC':'4'})

    def test_unicode_receipt_and_input(self):
        self.run_c('write',receipt='@unicode')
        self.run_c(receipt='@unicode')
        self.run_c('write',receipt='@unicode',rc=2)
        self.write()
        (self.dir/'头.h').write_bytes((self.dir/'header.h').read_bytes())
        self.mutate(lambda b:b.replace(b'header.h','头.h'.encode()),rc=0)

    def test_input_and_receipt_limits(self):
        self.write()
        old=(self.dir/'receipt').read_bytes()
        prefix=old[:old.index(b'input\t')]
        h=hashlib.sha256((self.dir/'header.h').read_bytes()).hexdigest().encode()
        records=[]
        for i in range(2047):
            alias=''.join('./' if i & (1<<j) else './/' for j in range(11))+'header.h'
            records.append(b'input\t'+h+b'\t'+alias.encode()+b'\n')
        # 2048 total unique inputs fits both receipt and requested heap caps.
        p=self.dir/'receipt'
        p.write_bytes(prefix+b''.join(records)+b'end\n')
        print('2048 inputs ' + self.run_c().stderr.strip())
        p.write_bytes(prefix+b''.join(records)+b'input\t'+h+b'\t./header.h\nend\n')
        self.run_c(rc=2)
        self.run_c('write',receipt='count',extra=['2048'],rc=2)
        long_records = []
        for i in range(2047):
            alias = ''.join('./' if i & (1 << j) else './/' for j in range(11)) + './' * 80 + 'header.h'
            long_records.append(b'input\t' + h + b'\t' + alias.encode() + b'\n')
        oversized = prefix + b''.join(long_records) + b'end\n'
        self.assertGreater(len(oversized), 256 * 1024)
        p.write_bytes(oversized)
        self.run_c(rc=2)

    def test_wasi_absolute_preopen_path(self):
        if not self.runtime:
            self.skipTest('WASI /work preopen fixture')
        self.write()
        self.mutate(lambda b: b.replace(b'header.h', b'/work/header.h'), rc=0)

    def test_final_symlink_and_directory(self):
        self.write()
        try:
            (self.dir/'link').symlink_to('receipt')
        except (OSError,NotImplementedError):
            self.skipTest('symlinks not available')
        self.run_c(receipt='link',rc=2)
        (self.dir/'header.h').unlink()
        (self.dir/'header.h').symlink_to('source.c')
        self.run_c(rc=2)


if __name__ == '__main__':
    unittest.main()
