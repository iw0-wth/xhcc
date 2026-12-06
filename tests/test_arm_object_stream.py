"""Real ARM backend ELF serialization against private 577279c, real FS adapter.
Builds standalone backend TUs, never the main compiler or an existing fixture.
"""
from pathlib import Path
import os
import subprocess
import sys
import tempfile
import unittest
from test_ir_contract import HARNESS as SUPPORT

ROOT = Path(__file__).resolve().parents[1]
SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows')) / 'bin'
WASM = os.environ.get('WASMTIME', r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
CC = os.environ.get('CC', r'D:\msys64\ucrt64\bin\gcc.exe' if os.name == 'nt' else 'cc')
SOURCES = ['src/ir/ir.c', 'src/ir/stack_depth.c', 'src/ir/ir_contract.c',
           'src/ir/ir_contract_legacy.c', 'src/frontend/c/type.c', 'src/frontend/c/agginit.c',
           'src/core/codegen_common.c', 'src/backend/arm/thumb1.c',
           'src/backend/rules/arm_rules.c', 'src/backend/rules/template.c',
           'src/backend/rules/semantic.c', 'src/backend/rules/abi.c',
           'src/backend/rules/encoder.c', 'src/backend/rules/relocation.c',
           'src/backend/rules/selector.c', 'src/backend/rules/abiplan_wire.c',
           'src/core/scatter.c', 'src/backend/rules/object_rules.c']
# Retain the established real IR arena helpers, remove its fake filesystem.
PRELUDE = ('#include "diag.h"\n' + SUPPORT.split('int fs_file_size')[0]
           .replace('void diag_tool(int s,', 'void diag_tool(DiagSeverity s,'))
HARNESS = r'''
#include "BACKEND"
int main(int argc,char **argv){
 IrProgram prog={0};IrGlobal gs[8]={{0}},*gp[8];IrFunc fs[2]={{0}},*fp[2];
 AsmLabel labels[]={{"entry",0,0,1},{".L_local",4,0,0},{"weak_fn",8,1,1},{"",12,0,0}};
 AsmLabel sets[]={{"absolute",123,0,0}};
 AsmRef refs[]={{0,"external",1},{4,"target",4},{8,"far_data",10},{16,"external",2},{20,"external",3},{24,".L_local",1}};
 unsigned char code[32];unsigned before;int i,rc,mode=argc>2?atoi(argv[2]):0;
 CpuInfo cpu={"test",7,0,0,0,0,1,1,0,0};
 if(argc<2)return 2;
 if(mode==2){cpu.arch_m=6;cpu.thumb_only=1;cpu.thumb2=0;}
 arm_set_target_features(&cpu,1);
 for(i=0;i<32;i++)code[i]=(unsigned char)(i*7+1);
 for(i=0;i<8;i++){gp[i]=&gs[i];gs[i].type=type_int();}
 gs[0].name="custom_first";gs[0].section=".custom";gs[0].has_init=1;gs[0].init_int=17;
 gs[1].name="datum";gs[1].has_init=1;gs[1].init_sym="external";gs[1].init_sym_off=-7;gs[1].align_bytes=32;
 gs[2].name="custom_second";gs[2].section=".custom";gs[2].align_bytes=32;gs[2].init_sym="entry";
 gs[3].name="blank";gs[3].align_bytes=64;
 gs[4].name="local_data";gs[4].has_init=1;gs[4].is_static=1;gs[4].init_int=0x10203040;
 gs[5].name="other";gs[5].section=".other";gs[5].init_sym="absolute";
 gs[6].name="external_common";gs[6].is_extern=1;
 gs[7].name="fixed";gs[7].has_at=1;gs[7].at_addr=0x20000000;
 fs[0].name="entry";fs[0].is_constructor=1;fs[0].is_destructor=1;
 fs[1].name="weak_fn";fs[1].is_weak=1;fs[1].is_constructor=1;
 for(i=0;i<2;i++)fp[i]=&fs[i];
 prog.globals=gp;prog.global_count=8;prog.funcs=fp;prog.func_count=2;
 xh_elf_prog=&prog;memset(&xh_elf_asm,0,sizeof xh_elf_asm);
 xh_elf_asm.labels=labels;xh_elf_asm.label_count=4;xh_elf_asm.sets=sets;xh_elf_asm.set_count=1;
 xh_elf_asm.refs=refs;xh_elf_asm.ref_count=6;
 if(mode==1){prog.global_count=prog.func_count=0;xh_elf_asm.label_count=xh_elf_asm.set_count=xh_elf_asm.ref_count=0;}
 if(mode==3)refs[4].type=12;
 before=used;rc=xhcc_arm_write_elf(argv[1],code,sizeof code);
 fprintf(stderr,"arena_tail=%u spool=%u rc=%d\n",used-before,(unsigned)sizeof(FsSpool),rc);
 return rc==ARK_OK?0:1;
}
'''
ADAPTER = r'''
#define fs_spool_create real_spool_create
#define fs_spool_append real_spool_append
#define fs_spool_finish real_spool_finish
#define fs_spool_publish real_spool_publish
#include "src/platform/wasi/flash_fs_host.c"
#undef fs_spool_create
#undef fs_spool_append
#undef fs_spool_finish
#undef fs_spool_publish
static unsigned calls;
int fs_spool_create(FsSpool*s,const char*i,const char*p){if(getenv("XH_FORBID_CREATE"))exit(77);return real_spool_create(s,i,p);}
int fs_spool_append(FsSpool*s,const unsigned char*p,uint32_t n){const char*v=getenv("XH_FAULT_APPEND");if(v&&++calls==(unsigned)atoi(v))return -1;return real_spool_append(s,p,n);}
int fs_spool_finish(FsSpool*s){int rc=real_spool_finish(s);return getenv("XH_FAULT_FINISH")?-1:rc;}
int fs_spool_publish(FsSpool*s,const char*p){return getenv("XH_FAULT_PUBLISH")?-1:real_spool_publish(s,p);}
'''


class ArmObjectStream(unittest.TestCase):
    @classmethod
    def cmd(cls, args, **kwargs):
        return subprocess.run(list(map(str, args)), cwd=ROOT, env=cls.env,
                              capture_output=True, timeout=120, **kwargs)

    @classmethod
    def setUpClass(cls):
        cls.env = os.environ.copy()
        pd = Path(sys.executable).parent
        cls.env['PATH'] = os.pathsep.join([str(pd), str(pd / 'Library/bin'),
                                         r'D:\msys64\ucrt64\bin', cls.env.get('PATH', '')])
        cls.temp = tempfile.TemporaryDirectory(dir=ROOT / 'build', prefix='arm-object-stream-')
        cls.out = Path(cls.temp.name)
        p = cls.cmd(['git', 'show', '577279c:object/arm_elf.inc'], text=True)
        if p.returncode:
            raise AssertionError(p.stderr)
        (cls.out / 'old_arm_elf.inc').write_text(p.stdout, encoding='utf-8')
        backend = (ROOT / 'src/backend/arm/backend_arm.c').read_text(encoding='utf-8')
        # Only the include is replaced; old and new consume identical production IR.
        old_backend = backend.replace('#include "arm_elf.inc"', '#include "old_arm_elf.inc"')
        if old_backend == backend:
            raise AssertionError('production ARM writer include not found')
        (cls.out / 'old_backend.c').write_text(old_backend, encoding='utf-8')
        (cls.out / 'adapter.c').write_text(ADAPTER, encoding='utf-8')
        cls.runners = {}
        for version in ('old', 'new'):
            include = ((cls.out / 'old_backend.c').relative_to(ROOT).as_posix()
                       if version == 'old' else 'src/backend/arm/backend_arm.c')
            src = cls.out / (version + '.c')
            src.write_text(PRELUDE + HARNESS.replace('BACKEND', include), encoding='utf-8')
            for target in ('native', 'wasi'):
                exe = cls.out / (target + '-' + version + ('.exe' if target == 'native' and os.name == 'nt' else '.wasm' if target == 'wasi' else ''))
                cc = [CC] if target == 'native' else [SDK / ('clang.exe' if os.name == 'nt' else 'clang'), '--target=wasm32-wasip1']
                p = cls.cmd(cc + ['-O1', '-ffunction-sections', '-fdata-sections',
                    '-I.', '-Iinclude', '-Iconfig', '-Iobject', '-include', 'include/xh_small.h',
                    '-DXHCC', '-DTEST_ARM', '-DXH_IR_TEST_DIR="build"', src,
                    cls.out / 'adapter.c', *SOURCES, '-Wl,--gc-sections', '-o', exe], text=True)
                if p.returncode:
                    raise AssertionError(p.stdout + p.stderr)
                cls.runners[target, version] = exe

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_writer(self, target, version, mode=0, fault=None, ok=True, stdout=False, existing=True):
        output = self.out / 'object.o'
        if existing:
            output.write_bytes(b'previous-valid-object')
        elif output.exists():
            output.unlink()
        before = set(self.out.iterdir())
        exe = self.runners[target, version]
        args = [exe] if target == 'native' else [WASM, 'run', '--dir=.']
        env = self.env.copy()
        env.pop('XHCC_OUTPUT_POLICY', None)
        settings = {'XHCC_TMPDIR': self.out.relative_to(ROOT).as_posix()}
        settings.update(fault or {})
        env.update(settings)
        if target == 'wasi':
            for k, v in settings.items():
                args += ['--env', k + '=' + v]
            args += [exe.relative_to(ROOT)]
        args += ['-' if stdout else output.relative_to(ROOT), str(mode)]
        p = subprocess.run(list(map(str, args)), cwd=ROOT, env=env,
                           capture_output=True, timeout=120)
        self.assertEqual(p.returncode == 0, ok, p.stderr.decode(errors='replace'))
        expected = before if existing or stdout or not ok else before | {output}
        self.assertEqual(set(self.out.iterdir()), expected, 'temporary file leaked')
        if not ok:
            if existing:
                self.assertEqual(output.read_bytes(), b'previous-valid-object')
            else:
                self.assertFalse(output.exists())
        return (p.stdout if stdout else output.read_bytes() if ok else b''), p.stderr

    def test_entire_objects_and_arena(self):
        for target in ('native', 'wasi'):
            for mode in (0, 1, 2):
                with self.subTest(target=target, mode=mode):
                    old, oldreport = self.run_writer(target, 'old', mode)
                    new, report = self.run_writer(target, 'new', mode)
                    self.assertEqual(new, old)
                    peak = lambda r: int(r.split(b'arena_tail=')[1].split()[0])
                    # Exact removed arena allocations: rounded full ELF + rp[nsec].
                    nsec = int.from_bytes(old[48:50], 'little')
                    removed = ((len(old) + 7) & ~7) + ((nsec * 4 + 7) & ~7)
                    self.assertEqual(peak(oldreport) - peak(report), removed)
                    print(f'{target} mode={mode} bytes={len(new)} removed={removed} '
                          f'old={oldreport.decode().strip()} new={report.decode().strip()}')

    def test_stdout_identical(self):
        for target in ('native', 'wasi'):
            old, _ = self.run_writer(target, 'old', stdout=True)
            new, _ = self.run_writer(target, 'new', stdout=True)
            self.assertEqual(new, old)

    def test_failures_preserve_output_and_cleanup(self):
        faults = [{'XH_FAULT_APPEND': str(i)} for i in (1, 2, 8, 20, 35)]
        faults += [{'XH_FAULT_FINISH': '1'}, {'XH_FAULT_PUBLISH': '1'},
                   {'XHCC_OUTPUT_POLICY': 'no-replace'}, {'XHCC_OUTPUT_POLICY': 'invalid'}]
        for target in ('native', 'wasi'):
            for fault in faults:
                with self.subTest(target=target, fault=fault):
                    self.run_writer(target, 'new', fault=fault, ok=False)
            for mode in (0, 1, 2):
                self.run_writer(target, 'new', mode, fault={'XHCC_OUTPUT_POLICY': 'no-replace'}, existing=False)
            # A private relocation must fail before even attempting spool creation.
            self.run_writer(target, 'new', 3, {'XH_FORBID_CREATE': '1'}, ok=False)
            self.run_writer(target, 'new', 3, {'XH_FORBID_CREATE': '1'}, ok=False, existing=False)


if __name__ == '__main__':
    unittest.main()
