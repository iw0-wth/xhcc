"""Exercise real immutable resource checkpoint chunks, native or WASI.
XH_RESOURCE_CC and XH_RESOURCE_RUN are JSON argv, like the manifest suite.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import struct
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
SHA = lambda b: hashlib.sha256(b).hexdigest()
HARNESS = r'''
#include "xh_resource_manifest.h"
#include <stdio.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include "flash_fs.h"
#ifdef _WIN32
#include <wchar.h>
FILE *cp_open(const wchar_t *p, const wchar_t *mode) { if(getenv("CP_READ_FAIL")&&wcsstr(p,L"f089")){errno=54;return NULL;}return _wfopen(p,mode); }
#else
FILE *cp_open(const char *p, const char *mode) { if(getenv("CP_READ_FAIL")&&strstr(p,"f089")){errno=54;return NULL;}return fopen(p,mode); }
#endif
static long allocations, live;
void *cp_malloc(size_t n) { void *p; const char *s=getenv("CP_OOM"); if(s && allocations++==strtol(s,NULL,10)) return NULL; p=malloc(n); if(p)++live;return p; }
void cp_free(void *p) { if(p)--live;free(p); }
int cp_append(FsSpool *s,const unsigned char *p,uint32_t n) { if(getenv("CP_WRITE_FAIL")){errno=EIO;return -1;}return fs_spool_append(s,p,n); }
int cp_finish(FsSpool *s) { if(getenv("CP_FINISH_FAIL")){errno=EIO;return -1;}return fs_spool_finish(s); }
int cp_publish(FsSpool *s,const char *p) { if(getenv("CP_PUBLISH_FAIL")){errno=EIO;return -1;}return fs_spool_publish(s,p); }
void ark_log(const char *fmt, ...) { (void)fmt; }
int main(void) {
 XhResourceSet *s = NULL; char error[1024];
 int r = xh_resources_load("resources.txt", &s, error, sizeof(error));
 if (r) fprintf(stderr,"%s\n",error);
 xh_resources_free(s); if(live) { fprintf(stderr,"live=%ld\n",live); return 12; } return r ? 1 : 0;
}
'''


class ResourceCheckpoint(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='resource-checkpoint-', dir=ROOT / 'build')
        cls.build = Path(cls.temp.name)
        cc = json.loads(os.environ.get('XH_RESOURCE_CC', 'null')) or [os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe']
        cls.runtime = json.loads(os.environ.get('XH_RESOURCE_RUN', '[]'))
        cls.exe = cls.build / ('verify.wasm' if cls.runtime else 'verify.exe')
        h = cls.build / 'harness.c'
        h.write_text(HARNESS)
        common = [*cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include')]
        obj = cls.build / 'resource.o'
        wrapper = cls.build / 'resource-wrapper.c'
        open_name = 'fopen' if cls.runtime or os.name != 'nt' else '_wfopen'
        wrapper.write_text('#define _POSIX_C_SOURCE 200809L\n#define _XOPEN_SOURCE 700\n#include <stdio.h>\n#include <wchar.h>\n' +
                           ('FILE *cp_open(const char *,const char *);\n' if open_name == 'fopen' else 'FILE *cp_open(const wchar_t *,const wchar_t *);\n') +
                           f'#define {open_name} cp_open\n#include "{(ROOT / "src/make/resource_manifest.c").as_posix()}"\n')
        subprocess.run([*common, '-Dmalloc=cp_malloc', '-Dfree=cp_free',
                        '-Dfs_spool_append=cp_append', '-Dfs_spool_finish=cp_finish',
                        '-Dfs_spool_publish=cp_publish', '-c', str(wrapper), '-o', str(obj)], check=True)
        subprocess.run([*common, str(h), str(obj), str(ROOT / 'src/make/sha256.c'),
                        str(ROOT / 'src/platform/wasi/flash_fs_host.c'), '-o', str(cls.exe)], check=True)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(dir=self.build)
        self.dir = Path(self.tmp.name)
        (self.dir / 'state').mkdir()
        (self.dir / 'files').mkdir()
        self.data = b'abcdef' * 101
        self.records = []
        for i in range(100):
            name = f'files/f{i:03}'
            (self.dir / name).write_bytes(self.data)
            self.records.append(f'input\t{SHA(self.data)}\t{name}')
        self.manifest()

    def tearDown(self):
        self.tmp.cleanup()

    def manifest(self):
        (self.dir / 'resources.txt').write_text('XHRESOURCES 1\n' + '\n'.join(self.records) + '\n')

    def run_gate(self, output=None, old=None, ack=True, success=True, **extra):
        env = os.environ.copy()
        for k in list(env):
            if k.startswith('XHCC_RESOURCE_'):
                env.pop(k)
        env.update(XHCC_RESOURCE_PROGRESS='100', XHCC_RESOURCE_CONTRACT='1' * 64)
        if output is not None:
            env['XHCC_RESOURCE_CHECKPOINT'] = output
        if old is not None:
            env['XHCC_RESOURCE_RESUME_FROM'] = old
        if ack:
            env['XHCC_RESOURCE_FROZEN_ACK'] = '1'
        env.update(extra)
        runtime = list(self.runtime)
        if runtime:
            for k, v in env.items():
                if k.startswith('XHCC_RESOURCE_') or k.startswith('CP_'):
                    runtime += ['--env', f'{k}={v}']
        p = subprocess.run([*runtime, str(self.exe)], cwd=self.dir, env=env,
                           capture_output=True, text=True, timeout=60)
        self.assertEqual(p.returncode == 0, success, p.stdout + p.stderr)
        return p.stderr

    def chunk(self, prefix, n):
        return self.dir / f'state/{prefix}.{n:06}'

    def test_record_only_default_and_carry_forward(self):
        self.assertNotIn('checkpoint', self.run_gate())
        log = self.run_gate('state/a')
        self.assertIn('reused=0 chunks=2 mode=record-only', log)
        self.assertIn(f'bytes={100 * len(self.data)}', log)
        self.assertIn('reused=100 chunks=2 mode=frozen', self.run_gate('state/b', 'state/a'))
        self.assertIn('bytes=0 ', self.run_gate(old='state/b'))
        self.assertIn(f'bytes={100 * len(self.data)}', self.run_gate(old='state/a', ack=False))
        self.assertEqual(struct.unpack_from('<I', self.chunk('a', 1).read_bytes(), 112)[0], 64)

    def test_failed_item_not_committed_and_partial_prefix(self):
        p = self.dir / 'files/f089'
        p.write_bytes(b'wrong')
        self.run_gate('state/a', success=False)
        self.assertEqual(struct.unpack_from('<I', self.chunk('a', 2).read_bytes(), 112)[0], 25)
        p.write_bytes(self.data)
        self.assertIn('reused=89', self.run_gate('state/b', 'state/a'))
        self.assertIn('reused=100', self.run_gate(old='state/b'))

    def test_corrupt_first_chunk_stops_whole_chain(self):
        self.run_gate('state/a')
        p = self.chunk('a', 1)
        raw = bytearray(p.read_bytes()); raw[150] ^= 1; p.write_bytes(raw)
        log = self.run_gate(old='state/a')
        self.assertIn('checkpoint rejected', log)
        self.assertIn('reused=0', log)
        self.assertIn(f'bytes={100 * len(self.data)}', log)

    def test_truncated_second_and_missing_first(self):
        self.run_gate('state/a')
        p = self.chunk('a', 2); p.write_bytes(p.read_bytes()[:-1])
        self.assertIn('reused=64', self.run_gate(old='state/a'))
        self.chunk('a', 1).unlink()
        self.assertIn('reused=0', self.run_gate(old='state/a'))

    def test_binding_contract_manifest_and_identity(self):
        self.run_gate('state/a')
        self.assertIn('reused=0', self.run_gate(old='state/a', XHCC_RESOURCE_CONTRACT='2' * 64))
        self.records.reverse(); self.manifest()
        self.assertIn('reused=0', self.run_gate(old='state/a'))

    def test_metadata_change_and_frozen_limitation(self):
        self.run_gate('state/a')
        p = self.dir / 'files/f000'; st = p.stat()
        p.write_bytes(b'X' * len(self.data))
        os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns))
        # Explicit frozen contract accepts that same size/time cannot prove bytes.
        self.assertIn('reused=100', self.run_gate(old='state/a'))
        self.run_gate(success=False)
        os.utime(p, ns=(st.st_atime_ns, st.st_mtime_ns + 2000000000))
        self.run_gate(old='state/a', success=False)

    def test_directory_always_revalidated(self):
        payload = ''.join(f'F\tf{i:03}\n' for i in range(100)).encode()
        self.records.append(f'directory\t{SHA(payload)}\tfiles'); self.manifest()
        self.run_gate('state/a')
        (self.dir / 'files/extra').write_bytes(b'x')
        self.assertIn('digest mismatch', self.run_gate(old='state/a', success=False))

    def test_output_failures_and_original_error_priority(self):
        for fault in ('CP_WRITE_FAIL', 'CP_FINISH_FAIL', 'CP_PUBLISH_FAIL'):
            log = self.run_gate(f'state/{fault}', success=False, **{fault: '1'})
            self.assertIn('checkpoint_publish', log)
            self.assertFalse(list((self.dir / 'state').glob(f'{fault}.*')))
        (self.dir / 'files/f002').write_bytes(b'bad')
        log = self.run_gate('state/failed', success=False, CP_WRITE_FAIL='1')
        self.assertIn('digest mismatch', log)
        self.assertIn('operation=verify_digest', log)

    def test_io_errno54_current_item_not_committed(self):
        log = self.run_gate('state/a', success=False, CP_READ_FAIL='1')
        self.assertIn('saved_errno=54', log)
        self.assertEqual(struct.unpack_from('<I', self.chunk('a', 2).read_bytes(), 112)[0], 25)
        self.assertIn('reused=89', self.run_gate(old='state/a'))

    def test_budgeted_alloc_failures_cleanup(self):
        for n in range(7):
            log = self.run_gate(f'state/oom{n}', success=False, CP_OOM=str(n))
            self.assertIn('alloc', log)
            self.assertNotIn('live=', log)

    def test_zero_mtime_falls_back(self):
        p = self.dir / 'files/f000'
        os.utime(p, ns=(0, 0))
        self.run_gate('state/a')
        self.assertIn('reused=99', self.run_gate(old='state/a'))

    def test_conflict_prefix_and_immutable_existing(self):
        self.run_gate('state/a')
        before = self.chunk('a', 1).read_bytes()
        self.run_gate('state/a', success=False)
        self.assertEqual(before, self.chunk('a', 1).read_bytes())
        self.run_gate('state/a', 'state/a', success=False)
        self.run_gate('state/../state/b', success=False)
        self.run_gate('missing/a', success=False)
        self.records.append(f'directory\t{SHA(b"")}\tstate'); self.manifest()
        self.run_gate('state/b', success=False)


if __name__ == '__main__':
    unittest.main()
