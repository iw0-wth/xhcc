"""Direct C/WASI checks for opaque-target relocation span lookup.

Uses its own output directory; does not rebuild/copy the compiler or existing VM.
"""
from pathlib import Path
import os
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/relocation-span-tests'
SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
WASM = os.environ.get('WASMTIME', r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
HARNESS = r'''
#include "xh_relocation.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int fs_file_size(const char*p){FILE*f=fopen(p,"rb");long n;if(!f)return -1;fseek(f,0,SEEK_END);n=ftell(f);fclose(f);return(int)n;}
int fs_read_file(const char*p,char*b,int cap){FILE*f=fopen(p,"rb");int n;if(!f)return -1;n=(int)fread(b,1,cap-1,f);b[n]=0;fclose(f);return n;}
void diag_tool(int s,const char*w,const char*m,const char*a,const char*b,const char*c,const char*d,const char*e,const char*f){fprintf(stderr,"%s: %s\n",w,m);}
int main(int argc,char**argv){
 unsigned char code[12];XhRelocContext c={0x42,0,0,0};int span,rc,i;
 if(argc<5)return 2;
 if(!strcmp(argv[1],"limits")){
  char t[33],p[513];memset(t,'t',32);t[32]=0;memset(p,'p',512);p[512]=0;
  printf("%d ",xh_relocation_set_path(t,argv[3]));t[31]=0;
  printf("%d ",xh_relocation_set_path(t,p));p[511]=0;
  printf("%d ",xh_relocation_set_path(t,p));
  for(i=0;i<7;i++){char name[8];snprintf(name,sizeof(name),"z%d",i);if(xh_relocation_set_path(name,argv[3]))return 2;}
  printf("%d\n",xh_relocation_set_path("ninth",argv[3]));return 0;
 }
 if(xh_relocation_set_path(argv[2],argv[3]))return 2;
 if(!strcmp(argv[1],"switch")){
  if(argc!=6)return 2;
  printf("%d ",xh_relocation_rule_span(argv[2],argv[4]));
  if(xh_relocation_set_path(argv[2],argv[5]))return 2;
  printf("%d\n",xh_relocation_rule_span(argv[2],argv[4]));return 0;
 }
 memset(code,0xaa,sizeof(code));span=xh_relocation_rule_span(argv[2],argv[4]);
 printf("%d ",span);
 if(!strcmp(argv[1],"checked")){
  if(argc!=6)return 2;
  rc=span==atoi(argv[5])?xh_relocation_apply(argv[2],argv[4],code,sizeof(code),2,&c):-1;
 }else rc=xh_relocation_apply(argv[2],argv[4],code,sizeof(code),2,&c);
 printf("%d ",rc);for(i=0;i<12;i++)printf("%02x",code[i]);puts("");
 xh_relocation_release();return 0;
}
'''


class RelocationSpan(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        (OUT / 'harness.c').write_text(HARNESS)
        env = os.environ.copy()
        # The SDK clang DLL dependencies live here on the Windows test host.
        env['PATH'] = r'D:\miniconda3\Library\bin' + os.pathsep + env.get('PATH', '')
        p = subprocess.run([
            str(SDK / 'bin/clang.exe'), '--target=wasm32-wasip1', '-O2',
            '-Iinclude', '-include', 'include/xh_small.h',
            'build/relocation-span-tests/harness.c', 'src/backend/rules/relocation.c',
            '-o', 'build/relocation-span-tests/span.wasm',
        ], cwd=ROOT, env=env, capture_output=True, text=True)
        if p.returncode:
            raise RuntimeError(p.stderr)

    def fixture(self, name, text):
        path = OUT / name
        path.write_text(text)
        return str(path.relative_to(ROOT))

    def run_vm(self, mode, path, rule='T', *extra, target='opaque_custom'):
        p = subprocess.run([
            WASM, 'run', '--dir=.', 'build/relocation-span-tests/span.wasm',
            mode, target, path, rule, *map(str, extra),
        ], cwd=ROOT, capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stderr)
        return p.stdout.split(), p.stderr

    def test_all_legacy_spans_and_opaque_target(self):
        for span in range(1, 9):
            path = self.fixture('valid.rules', f'XHRELOC 1\nrule T {span}\nset r0 S\nwrite r0 0 1\nend\n')
            words, err = self.run_vm('apply', path)
            self.assertEqual(words, [str(span), '0', 'aaaa42' + 'aa' * 9])
            self.assertEqual(err, '')

    def test_existing_package_rule_spans(self):
        for target in ['arm', 'riscv32', 'x86', 'x86_64']:
            path = f'packages/{target}/relocation.rules'
            for line in (ROOT / path).read_text().splitlines():
                if line.startswith('rule '):
                    _, name, span = line.split()
                    words, err = self.run_vm('checked', path, name, 0, target=target)
                    self.assertEqual(words, [span, '-1', 'aa' * 12])
                    self.assertEqual(err, '')

    def test_descriptor_exact_match_preserves_adjacent_bytes(self):
        path = self.fixture('wide.rules', 'XHRELOC 1\nrule T 8\nset r0 S\nwrite r0 0 8\nend\n')
        words, err = self.run_vm('checked', path, 'T', 4)
        self.assertEqual(words, ['8', '-1', 'aa' * 12])
        words, err = self.run_vm('checked', path, 'T', 8)
        self.assertEqual(words, ['8', '0', 'aaaa4200000000000000aaaa'])

    def test_unknown_rule_has_one_diagnostic_per_lookup(self):
        path = self.fixture('known.rules', 'XHRELOC 1\nrule T 1\nconst r0 1\nend\n')
        words, err = self.run_vm('apply', path, 'missing')
        self.assertEqual(words, ['-1', '-1', 'aa' * 12])
        self.assertEqual(err.count('unknown relocation rule'), 2)

    def test_load_errors_leave_bytes_unchanged(self):
        paths = ['build/relocation-span-tests/missing.rules']
        for i, text in enumerate(['XHRELOC 2\n', 'XHRELOC 1\nrule T 9\nconst r0 0\nend\n',
                                  'XHRELOC 1\nrule T 4\nconst r0 0\nwrite r0 18446744073709551615 1\nend\n',
                                  'XHRELOC 1\nrule T 4\nread r0 18446744073709551615 1\nend\n',
                                  'XHRELOC 1\nrule T 4\nconst r0 18446744073709551616\nend\n']):
            paths.append(self.fixture(f'bad{i}.rules', text))
        for path in paths:
            words, err = self.run_vm('apply', path)
            self.assertEqual(words, ['-1', '-1', 'aa' * 12])
            self.assertEqual(len(err.splitlines()), 2)

    def test_changed_path_invalidates_active_cache(self):
        a = self.fixture('a.rules', 'XHRELOC 1\nrule T 1\nconst r0 1\nend\n')
        b = self.fixture('b.rules', 'XHRELOC 1\nrule T 8\nconst r0 1\nend\n')
        words, err = self.run_vm('switch', a, 'T', b)
        self.assertEqual(words, ['1', '8'])
        words, err = self.run_vm('switch', b, 'T', 'build/relocation-span-tests/missing.rules')
        self.assertEqual(words, ['8', '-1'])

    def test_rule_name_boundary(self):
        name = 'r' * 31
        path = self.fixture('names.rules', f'XHRELOC 1\nrule {name} 3\nconst r0 1\nend\n')
        words, err = self.run_vm('apply', path, name, target='t' * 31)
        self.assertEqual(words[:2], ['3', '0'])
        path = self.fixture('long-name.rules', f'XHRELOC 1\nrule {name}r 3\nconst r0 1\nend\n')
        words, err = self.run_vm('apply', path, name + 'r')
        self.assertEqual(words, ['-1', '-1', 'aa' * 12])

    def test_path_target_and_slot_limits_unchanged(self):
        words, err = self.run_vm('limits', 'unused')
        self.assertEqual(words, ['-1', '-1', '0', '-1'])
        self.assertIn('too many relocation targets', err)

    def test_assertion_failure_after_write_is_atomic(self):
        path = self.fixture('assert.rules', 'XHRELOC 1\nrule T 4\nset r0 S\nwrite r0 0 4\nalign r0 4\nend\n')
        words, err = self.run_vm('apply', path)
        self.assertEqual(words, ['4', '-1', 'aa' * 12])
        self.assertIn('original bytes unchanged', err)


if __name__ == '__main__':
    unittest.main()
