"""WASI/package/capacity regressions; stdlib only."""
from pathlib import Path
import importlib.util, os, shutil, subprocess, tempfile, unittest, sys, hashlib, struct
ROOT=Path(__file__).resolve().parents[1]
sys.path.insert(0,str(ROOT/'tools'))
from wasm_audit import audit
RUNTIME=shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
class PlatformTests(unittest.TestCase):
    def setUp(self):
        self.temp=tempfile.TemporaryDirectory(prefix='platform-',dir=ROOT/'build');self.dir=Path(self.temp.name);self.rel=self.dir.relative_to(ROOT).as_posix()
    def tearDown(self):self.temp.cleanup()
    def run_cc(self,*args,ok=True):
        cmd=[RUNTIME,'run','--dir=.','--env','XHCC_TMPDIR='+self.rel,str(ROOT/'build/wasm/xhcc.wasm'),*args]
        r=subprocess.run(cmd,cwd=ROOT,capture_output=True,text=True,timeout=30)
        self.assertEqual(r.returncode==0,ok,r.stdout+r.stderr);return r
    def test_memory_and_wasi_contract(self):
        result=audit(ROOT/'build/wasm/xhcc.wasm',max_mib=32)
        memory=result['memories'][0]
        self.assertEqual(memory['initial_pages']*65536,32*1024*1024)
        self.assertEqual(memory['maximum_bytes'],32*1024*1024)
    def test_nested_includes_and_dependency_escaping(self):
        d=self.dir/'space dir';d.mkdir();(d/'nested').mkdir();(d/'nested/b.h').write_text('#define VALUE 19\n');(d/'a.h').write_text('#include "nested/b.h"\n');(d/'main.c').write_text('#include "a.h"\nint answer(void){return VALUE;}\n')
        source=(d/'main.c').relative_to(ROOT).as_posix();dep=self.rel+'/result.d';out=self.rel+'/result.o'
        self.run_cc('-c','-MMD','-MF',dep,'-MQ','obj with space','-O0','-o',out,source)
        text=(ROOT/dep).read_text();self.assertIn('obj\\ with\\ space:',text);self.assertIn('space\\ dir/nested/b.h',text)
    def test_bare_source_quoted_include_uses_current_directory(self):
        (self.dir/'local.h').write_text('#define LOCAL_VALUE 29\n')
        (self.dir/'source.c').write_text('#include "local.h"\nint local(void){return LOCAL_VALUE;}\n')
        command=[RUNTIME,'run','--dir=.','--dir='+str(ROOT/'packages')+'::/packages','--env','XHCC_PACKAGE_ROOT=/packages',str(ROOT/'build/wasm/xhcc.wasm'),'arm-none-eabi-gcc','-c','source.c','-o','source.o']
        result=subprocess.run(command,cwd=self.dir,capture_output=True,text=True,timeout=30)
        self.assertEqual(result.returncode,0,result.stdout+result.stderr)
        self.assertEqual((self.dir/'source.o').read_bytes()[:4],b'\x7fELF')
    def test_errors_and_limits(self):
        source=self.dir/'large.c';source.write_text(' '*(32*1024)+'\nint large_tail(void){return 17;}\n');out=self.rel+'/bad.o'
        self.run_cc('-c','-o',out,self.rel+'/large.c');self.assertEqual((ROOT/out).read_bytes()[:4],b'\x7fELF')
        (ROOT/out).unlink()
        source.write_text('int f( { return; }\n');self.run_cc('-c','-o',out,self.rel+'/large.c',ok=False);self.assertFalse((ROOT/out).exists())
        for i in range(10):(self.dir/f'h{i}.h').write_text(f'#include "h{i+1}.h"\n' if i<9 else '#define END 1\n')
        source.write_text('#include "h0.h"\nint f(void){return END;}\n');self.run_cc('-c','-o',out,self.rel+'/large.c',ok=False)
    def test_existing_object_is_preserved_on_error_and_replaced_on_success(self):
        source=self.dir/'replace.c';output=self.dir/'replace.o'
        args=['arm-none-eabi-gcc','-O0','-c',self.rel+'/replace.c','-o',self.rel+'/replace.o']
        source.write_text('int preserved(void){return 17;}\n')
        self.run_cc(*args)
        original=output.read_bytes();original_hash=hashlib.sha256(original).digest();original_mtime=output.stat().st_mtime_ns
        self.assertEqual(original[:4],b'\x7fELF')
        source.write_text('int broken( { return; }\n')
        self.run_cc(*args,ok=False)
        self.assertEqual(hashlib.sha256(output.read_bytes()).digest(),original_hash)
        self.assertEqual(output.stat().st_mtime_ns,original_mtime)
        source.write_text('int replacement(void){return 29;}\nint second(void){return 31;}\n')
        self.run_cc(*args)
        replaced=output.read_bytes()
        self.assertNotEqual(hashlib.sha256(replaced).digest(),original_hash)
        self.assertEqual(replaced[:4],b'\x7fELF')
        self.assertIn(b'replacement\x00',replaced);self.assertIn(b'second\x00',replaced)
        self.assertNotIn(b'preserved\x00',replaced)
        # ELF32 section-table and every file-backed section must fit in the
        # complete replacement, detecting a truncated successful overwrite.
        self.assertEqual(replaced[4:6],b'\x01\x01')
        section_offset=struct.unpack_from('<I',replaced,32)[0]
        entry_size,count=struct.unpack_from('<HH',replaced,46)
        self.assertGreater(count,0);self.assertGreaterEqual(entry_size,40)
        self.assertLessEqual(section_offset+entry_size*count,len(replaced))
        for i in range(count):
            kind,offset,size=struct.unpack_from('<I8xII',replaced,section_offset+i*entry_size+4)
            if kind!=8:self.assertLessEqual(offset+size,len(replaced))
    def test_arena_exhaustion_and_io_failure(self):
        # Capacity failure belongs to the explicit compact build; the other
        # platform checks exercise the general production application.
        compact=Path(os.environ.get('XH_COMPACT_APP') or 'build/wasm/dev/compact/all/xhcc/xhcc.wasm')
        if not compact.is_absolute():compact=ROOT/compact
        if not compact.is_file():
            self.fail(f'compact application missing: {compact}; build it explicitly with '
                      'python tools/build.py --budget compact --target all --app xhcc '
                      '(or set XH_COMPACT_APP to that compact artifact)')
        memory=audit(compact,max_mib=4)['memories'][0]
        self.assertEqual(memory['initial_pages']*65536,4*1024*1024)
        self.assertEqual(memory['maximum_bytes'],4*1024*1024)
        source=self.dir/'arena.c';source.write_text('int f(void){int x=0;\n'+('x=x+1;\n'*3000)+'return x;}\n')
        before=set(self.dir.glob('*.xhcc-tmp-*'))
        root_before=set(ROOT.glob('.xhcc-spool.xhcc-tmp-*'))
        command=[RUNTIME,'run','--dir='+str(ROOT)+'::.','--env','XHCC_TMPDIR='+self.rel,
                 str(compact),'arm-none-eabi-gcc','-O0','-c',self.rel+'/arena.c','-o',self.rel+'/arena.o']
        r=subprocess.run(command,cwd=ROOT,capture_output=True,text=True,timeout=30)
        self.assertNotEqual(r.returncode,0,r.stdout+r.stderr)
        self.assertEqual(set(self.dir.glob('*.xhcc-tmp-*')),before)
        self.assertEqual(set(ROOT.glob('.xhcc-spool.xhcc-tmp-*')),root_before)
        self.assertIn('memory pool exhausted',r.stderr)
        self.assertFalse((self.dir/'arena.o').exists())
        source.write_text('int f(void){return 1;}\n')
        self.run_cc('-c',self.rel+'/arena.c','-o',self.rel+'/absent/out.o',ok=False)
    def test_copy_resources_and_alias_conflicts(self):
        root=self.dir/'packages';root.mkdir();shutil.copytree(ROOT/'packages/arm',root/'arm',ignore=shutil.ignore_patterns('compiler.wasm'))
        manifest=root/'arm/package.ini';text=manifest.read_text();manifest.write_text(text.replace('arm-none-eabi-gcc,armcc','arm-none-eabi-gcc,armcc,newcc'))
        self.assertIn('newcc',self.run_cc('--package-root',root.relative_to(ROOT).as_posix(),'--list-tools').stdout)
        (self.dir/'alias.c').write_text('int alias(void){return 3;}\n')
        self.run_cc('newcc','--package-root',root.relative_to(ROOT).as_posix(),'-c',self.rel+'/alias.c','-o',self.rel+'/alias.o')
        shutil.copytree(root/'arm',root/'duplicate');p=root/'duplicate/package.ini';p.write_text(text.replace('id=arm','id=duplicate'))
        self.run_cc('--package-root',root.relative_to(ROOT).as_posix(),'--list-tools',ok=False)
if __name__=='__main__':unittest.main()
