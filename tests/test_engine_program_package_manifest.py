"""Exercise production packages.c without compiler/firmware rebuilds."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include "xh_package.h"
#include "xh_target_rules.h"
#include <stdio.h>
#include <string.h>
static int native_calls;
#define SETTER(name) int name(const char *a,const char *b){(void)a;(void)b;native_calls++;return 0;}
#define ONE(name) int name(const char *a){(void)a;native_calls++;return 0;}
SETTER(xh_encoding_set_path)
SETTER(xh_template_set_path)
SETTER(xh_object_rules_set_path)
SETTER(xh_relocation_set_path)
SETTER(xh_target_rules_set_path)
ONE(xh_rules_set_selection_path)
ONE(cpu_set_description_path)
ONE(xh_sysv_plan_set_path)
const XhTargetDescriptor *xh_target_rules_get(const char *s){static XhTargetDescriptor d;(void)s;native_calls++;return &d;}
int main(int argc,char **argv){
  int i;ArkOptions opts;
  if(argc<3)return 99;
  memset(&opts,0,sizeof(opts));
  for(i=2;i<argc;i++){
    const XhPackageProgram *p;int rc;
    native_calls=0;
    rc=xh_package_apply(!strcmp(argv[i],"@badroot")?"nonexistent-package-root":argv[1],argv[i],!strcmp(argv[i],"@null")?0:&opts);p=xh_package_program();
    printf("rc=%d active=%d native=%d",rc,p!=0,native_calls);
    if(p)printf(" path=%s target=%s cpu=%s abi=%s id=%lu",p->path,p->target,p->cpu,p->abi,(unsigned long)p->abi_id);
    printf(" includes=%d flag=%d\n",opts.system_include_dir_count,opts.program_engine);
    if(rc && p)return 98;
    if(strcmp(argv[i],"@null") && opts.program_engine != (p!=0))return 97;
  }
  return 0;
}
'''
BASE = '''version=3
id=custom
tools=custom-gcc
target=opaque-isa
cpu=opaque-cpu
abi=engine:1
include=include
engine=program-v1
program=data/compiler.xhep
requires=engine.program.v1,engine.ir.scalar32.v1
'''


class ProgramManifest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.workspace = tempfile.TemporaryDirectory(prefix='xh-manifest-')
        cls.work = Path(cls.workspace.name)
        cc = os.environ.get('CC') or shutil.which('gcc')
        if not cc:
            candidate = Path(r'D:\msys64\ucrt64\bin\gcc.exe')
            if candidate.exists(): cc = str(candidate)
        if not cc: raise unittest.SkipTest('native C compiler unavailable')
        cls.env = os.environ.copy()
        cls.env['PATH'] = str(Path(cc).parent) + os.pathsep + cls.env.get('PATH', '')
        src = cls.work / 'harness.c'
        src.write_text(HARNESS)
        cls.exe = cls.work / 'harness.exe'
        subprocess.run([cc, '-std=c99', '-DXHCC', '-DXH_MODULE_TARGET="all"', '-I', str(ROOT/'include'),
                        str(src), str(ROOT/'src/packages.c'), '-o', str(cls.exe)],
                       check=True, env=cls.env, text=True)

    @classmethod
    def tearDownClass(cls):
        cls.workspace.cleanup()

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(dir=self.work)
        self.root = Path(self.temp.name)
        self.pack = self.root / 'custom'
        (self.pack/'include').mkdir(parents=True)
        (self.pack/'data').mkdir()
        # Loader validation is deliberately downstream of manifest discovery.
        (self.pack/'data/compiler.xhep').write_bytes(b'xhep-test-resource')

    def tearDown(self):
        self.temp.cleanup()

    def run_manifest(self, text=BASE, tools=('custom-gcc',)):
        (self.pack/'package.ini').write_text(text)
        result = subprocess.run([str(self.exe), str(self.root), *tools],
                                capture_output=True, text=True, env=self.env)
        self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        return result

    def reject(self, text):
        p = self.run_manifest(text)
        self.assertIn('rc=1 active=0', p.stdout, p.stdout+p.stderr)
        return p

    def test_opaque_program_handoff_and_no_native_policy(self):
        p = self.run_manifest()
        self.assertIn('rc=0 active=1 native=0', p.stdout)
        self.assertIn('target=opaque-isa cpu=opaque-cpu abi=engine:1 id=1 includes=1', p.stdout)
        self.assertIn('/custom/data/compiler.xhep', p.stdout.replace('\\', '/'))

    def test_bounded_target_cpu_and_decimal_abi(self):
        for field, value in [('target','../opaque'), ('target','a/b'), ('target','a'*32),
                             ('target','..'), ('cpu','a/b'), ('cpu','a'*32),
                             ('abi','aapcs-soft'), ('abi','engine:'), ('abi','engine:-1'),
                             ('abi','engine:4294967296'), ('abi','engine:1x')]:
            with self.subTest(field=field, value=value):
                old = next(x for x in BASE.splitlines() if x.startswith(field+'='))
                self.reject(BASE.replace(old, field+'='+value))
        for value in ('0', '4294967295'):
            p = self.run_manifest(BASE.replace('abi=engine:1', 'abi=engine:'+value))
            self.assertIn('id='+value, p.stdout)

    def test_program_requires_version_and_both_capabilities(self):
        self.reject(BASE.replace('version=3','version=1'))
        for caps in ('', 'engine.program.v1', 'engine.ir.scalar32.v1',
                     'engine.program.v2,engine.ir.scalar32.v1',
                     'engine.program.v1,engine.program.v1,engine.ir.scalar32.v1'):
            with self.subTest(caps=caps):
                self.reject(BASE.replace('engine.program.v1,engine.ir.scalar32.v1',caps))

    def test_native_policy_and_executable_resources_are_forbidden(self):
        for field in ('module','adapter','backend','entry','templates','encoding',
                      'selection','target_description','aggregate','object','relocations','cpus'):
            with self.subTest(field=field): self.reject(BASE+field+'=policy.rules\n')
        self.reject(BASE.replace('engine=program-v1\n',''))
        self.reject(BASE.replace('program=data/compiler.xhep\n',''))

    def test_program_path_is_relative_and_existing_regular_file(self):
        for value in ('../outside.xhep', '/outside.xhep', 'C:/outside.xhep',
                      'data\\compiler.xhep', './data/compiler.xhep', 'data/../compiler.xhep',
                      'data//compiler.xhep', 'data/missing.xhep', 'data'):
            with self.subTest(value=value):
                self.reject(BASE.replace('data/compiler.xhep',value))

    def test_metadata_cleared_on_error_and_legacy_apply(self):
        for name in ('arm','riscv32','x86','x86_64','c'):
            shutil.copytree(ROOT/'packages'/name,self.root/name)
        p = self.run_manifest(tools=('custom-gcc','arm-none-eabi-gcc','custom-gcc','missing-tool'))
        lines = p.stdout.splitlines()
        self.assertIn('active=1 native=0',lines[0])
        self.assertIn('rc=0 active=0',lines[1])
        self.assertIn('active=1 native=0',lines[2])
        self.assertIn('rc=1 active=0',lines[3])
        for line, flag in zip(lines,(1,0,1,0)):
            self.assertIn('flag='+str(flag),line)

    def test_reused_options_scan_error_clears_flag_and_null_clears_getter(self):
        p=self.run_manifest(tools=('custom-gcc','@badroot','custom-gcc','@null'))
        lines=p.stdout.splitlines()
        self.assertIn('rc=0 active=1',lines[0])
        self.assertIn('flag=1',lines[0])
        self.assertIn('rc=1 active=0',lines[1])
        self.assertIn('flag=0',lines[1])
        self.assertIn('rc=0 active=1',lines[2])
        self.assertIn('flag=1',lines[2])
        self.assertIn('rc=1 active=0',lines[3])

    def test_existing_five_manifests_keep_native_route(self):
        aliases=[]
        for name in ('arm','riscv32','x86','x86_64','c'):
            shutil.copytree(ROOT/'packages'/name,self.root/name)
            text=(ROOT/'packages'/name/'package.ini').read_text()
            aliases.append(next(x[6:].split(',')[0] for x in text.splitlines() if x.startswith('tools=')))
        p=self.run_manifest(tools=tuple(aliases))
        self.assertEqual(len(p.stdout.splitlines()),5)
        for line in p.stdout.splitlines():
            self.assertIn('rc=0 active=0',line)
            self.assertNotIn('native=0',line)


if __name__ == '__main__':
    unittest.main()
