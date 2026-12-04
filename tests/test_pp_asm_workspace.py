"""Actual PP/ASM overlay ownership and capacity checks, native and WASI."""
import os
import re
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_pp_workspace import BASE, ROOT

HARNESS = BASE + r'''
#include "arkcc_config.h"
#include "flash_fs.h"
#define CHECK(x) do {if(!(x)){fprintf(stderr,"check failed %d: %s\n",__LINE__,#x);exit(5);}}while(0)
static char captured[32768];static int length,hook,fired,recursive;
static void diagnostic_reentry(void){if(recursive){recursive=0;CHECK(!preproc_asm_acquire());preproc_reset();}}
static int sink(void *ctx,const char *s,int n){
 (void)ctx;
 if(hook&&!fired){fired=1;recursive=1;CHECK(!preproc_asm_acquire());CHECK(!recursive);}
 CHECK(length+n<(int)sizeof(captured));memcpy(captured+length,s,n);length+=n;captured[length]=0;return 0;
}
static void put(const char *p,const char*s){FILE*f=fopen(p,"wb");CHECK(f);CHECK(fwrite(s,1,strlen(s),f)==strlen(s));CHECK(!fclose(f));}
static void reset(void){preproc_reset();used=0;gen++;errors=0;preproc_set_main_file("main.c");}
static int stream(void){int rc;length=0;rc=preproc_stream_file("main.c",0,0,sink,0,0,0);CHECK(!provider_path);return rc;}
int main(int argc,char **argv){char *p,*old;int i,mode;FsSpool spool={0};
 CHECK(argc==2);mode=atoi(argv[1]);put("main.c","#include \"leaf.h\"\nint tail=V;\n");put("leaf.h","#define V 37\nint leaf=V;\n");
 if(mode==0){
  reset();old=preproc_process("#include \"leaf.h\"\nint memory=V;\n");CHECK(strstr(old,"int memory=37;"));
  CHECK(!stream());CHECK(strstr(captured,"int tail=37;"));
  p=preproc_asm_acquire();CHECK(p);CHECK((uintptr_t)(void*)p==preproc_asm_address());
  for(i=0;i<ARK_ASM_BUF_SIZE;i++)p[i]=(char)(i%113+1);
  CHECK(strstr(old,"int memory=37;"));CHECK(!preproc_asm_acquire());
  CHECK(preproc_process("destroy\n")[0]==0);CHECK(preproc_process_forced("destroy\n",0,0)[0]==0);CHECK(stream()<0);preproc_reset();CHECK(errors==5);
  for(i=0;i<ARK_ASM_BUF_SIZE;i++)CHECK(p[i]==(char)(i%113+1));
  preproc_asm_release();reset();CHECK(!stream());CHECK(strstr(captured,"int tail=37;"));CHECK(!errors);
  CHECK(strstr(preproc_process("#include \"leaf.h\"\nint again=V;\n"),"int again=37;"));
  p=preproc_asm_acquire();CHECK(p);preproc_asm_release();
 }else if(mode==1){
  reset();hook=1;CHECK(!stream());CHECK(fired);CHECK(errors==1);CHECK(strstr(captured,"int tail=37;"));hook=0;
  p=preproc_asm_acquire();CHECK(p);preproc_asm_release();reset();CHECK(!stream());CHECK(!errors);
 }else if(mode==2){
  reset();put("main.c","#include \"missing.h\"\n");CHECK(stream()<0||errors);p=preproc_asm_acquire();CHECK(p);preproc_asm_release();
  put("main.c","int recovered;\n");reset();CHECK(!stream());CHECK(!errors);
 }else{
  /* Real process exit while a production spool is active: its atexit cleanup
   * must preserve old output even when a workspace rejection was diagnosed. */
  CHECK(!fs_spool_create(&spool,"main.c","output.bin"));CHECK(!fs_spool_append(&spool,(const unsigned char*)"new",3));
  reset();if(mode==3){hook=1;CHECK(!stream());CHECK(fired&&errors);}else{p=preproc_asm_acquire();CHECK(p);CHECK(preproc_process("bad\n")[0]==0);CHECK(errors);}
  exit(7);
 }
 printf("overlay mode %d capacity %d passed\n",mode,ARK_ASM_BUF_SIZE);return 0;
}
'''


EMIT_HARNESS = BASE + r'''
#include "compiler.h"
#include "backend.h"
#include "ipo.h"
#define CHECK(x) do {if(!(x)){fprintf(stderr,"emit check %d: %s\n",__LINE__,#x);exit(5);}}while(0)
static void diagnostic_reentry(void){}
static int mode,emits;
int g_arm_vt_reserve;
void mem_pool_set_phase(const char *s){(void)s;}
void mem_pool_report_phase(void){}
int diag_errors(void){return errors;}
int ir_drop_unused_inline(IrProgram *p){(void)p;return 0;}
const unsigned char *ir_stashed_payload(int *n){*n=0;return 0;}
static int emit(IrProgram *ir,char *out,int cap);
static ArkBackend be={"c","test",4,emit,0,0,0};
static ArkOptions opts;
static int emit(IrProgram *ir,char *out,int cap){
 emits++;CHECK(cap==ARK_ASM_BUF_SIZE);CHECK((uintptr_t)(void*)out==preproc_asm_address());
 strcpy(out,"int intact;\n");
 if(mode==1)return -1;
 if(mode==2){CHECK(ark_emit_program(&opts,ir,&be)==ARK_ERR_CODEGEN);CHECK(!strcmp(out,"int intact;\n"));CHECK(!preproc_asm_acquire());return -1;}
 if(mode==3){CHECK(preproc_process("bad\n")[0]==0);preproc_reset();CHECK(!strcmp(out,"int intact;\n"));return -1;}
 return (int)strlen(out);
}
int main(void){IrProgram ir={0};int i;char *p;opts.input_path="main.c";opts.emit_asm=1;opts.output_path="NUL";
 CHECK(arkcc_buf_addr()==(unsigned long)preproc_asm_address());
 for(i=0;i<5;i++){
  mode=i;errors=0;emits=0;
  if(i==4)opts.output_path="absent-dir/out.s";
  CHECK(ark_emit_program(&opts,&ir,&be)==(i==0?ARK_OK:i==4?ARK_ERR_IO:ARK_ERR_CODEGEN));CHECK(emits==1);
  p=preproc_asm_acquire();CHECK(p);preproc_asm_release();preproc_reset();used=0;gen++;errors=0;
  CHECK(strstr(preproc_process("int next;\n"),"int next;"));CHECK(!errors);
 }
 puts("programmatic emit: success, codegen failure, nested emit, PP reentry, write failure cleanup passed");return 0;
}
'''


class PpAsmWorkspaceTests(unittest.TestCase):
    def suite(self, native):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = (os.environ.get('XH_NATIVE_CLANG') or shutil.which('clang') or r'D:\msys64\ucrt64\bin\clang.exe') if native else str(sdk/'bin/clang.exe')
        runtime = shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        env['PATH'] = os.pathsep.join([str(Path(cc).parent), r'D:\miniconda3\Library\bin', env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='pp-asm-', dir=ROOT/'build') as tmp:
            d = Path(tmp)
            src = d/'harness.c'
            src.write_text(HARNESS, encoding='utf8')
            for capacity in (65536, 786432):
                binary = d/('pp.exe' if native else 'pp.wasm')
                # Include the real small profile, then override its guarded ASM
                # capacity to test both sides of the PP workspace size.
                profile = d/'profile.h'
                profile.write_text('#include "xh_small.h"\n#undef ARK_ASM_BUF_SIZE\n#define ARK_ASM_BUF_SIZE '+str(capacity)+'\n', encoding='utf8')
                cmd = [cc] + ([] if native else ['--target=wasm32-wasip1', '-Wl,-z,stack-size=131072']) + ['-std=c99', '-include', str(profile), '-I'+str(ROOT/'include'), str(src), str(ROOT/'src/frontend/c/preproc.c'), str(ROOT/'src/frontend/c/source_reader.c'), str(ROOT/'src/platform/wasi/flash_fs_host.c'), '-o', str(binary)]
                r = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
                if native:
                    # Measure actual object BSS, rather than counting a buffer
                    # as a saving after moving it to another static allocation.
                    obj_cmd = [cc, '-std=c99', '-include', str(profile), '-I'+str(ROOT/'include'), '-S', str(ROOT/'src/frontend/c/preproc.c'), '-o', '-']
                    r = subprocess.run(obj_cmd, env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
                    workspace = re.search(r'\.lcomm\s+pp_workspace,(\d+),', r.stdout)
                    self.assertIsNotNone(workspace, r.stdout)
                    self.assertEqual(int(workspace.group(1)), max(131072, capacity))
                    r = subprocess.run([cc, '-std=c99', '-include', str(profile), '-I'+str(ROOT/'include'), '-S', str(ROOT/'src/core/compiler.c'), '-o', '-'], env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
                    asm_pointer = re.search(r'\.lcomm\s+g_asm,(\d+),', r.stdout)
                    self.assertIsNotNone(asm_pointer, r.stdout)
                    self.assertEqual(int(asm_pointer.group(1)), 8)
                    print('native BSS: ASM='+str(capacity)+' pp_workspace='+workspace.group(1)+' compiler g_asm=8 (pointer)')
                for mode in range(5):
                    with self.subTest(native=native, capacity=capacity, mode=mode):
                        output = d/'output.bin'
                        output.write_bytes(b'old-output')
                        args = ([str(binary)] if native else [runtime, 'run', '--dir=.', str(binary)])+[str(mode)]
                        r = subprocess.run(args, cwd=d, env=env, capture_output=True, text=True, timeout=60)
                        self.assertEqual(r.returncode, 7 if mode>=3 else 0, r.stdout+r.stderr)
                        self.assertEqual(output.read_bytes(), b'old-output')
                        self.assertFalse(list(d.glob('*.xhcc-tmp-*')))
            print(('native' if native else 'WASI')+' overlay: executed 10 production C cases (64/768 KiB ASM)')

    def test_emit_wasi(self):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = str(sdk/'bin/clang.exe')
        runtime = shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        env['PATH'] = os.pathsep.join([str(Path(cc).parent), r'D:\miniconda3\Library\bin', env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='pp-emit-', dir=ROOT/'build') as tmp:
            d = Path(tmp)
            src = d/'emit.c'
            src.write_text(EMIT_HARNESS, encoding='utf8')
            binary = d/'emit.wasm'
            cmd = [cc] + ['--target=wasm32-wasip1', '-Wl,-z,stack-size=131072'] + ['-std=c99', '-ffunction-sections', '-fdata-sections', '-DARKCC_BACKEND_ARM=0', '-DARKCC_BACKEND_X86_64=0', '-DARKCC_BACKEND_RISCV32=0', '-DARKCC_FEATURE_SCATTER=0', '-include', str(ROOT/'include/xh_small.h'), '-I'+str(ROOT/'include'), str(src), str(ROOT/'src/core/compiler.c'), str(ROOT/'src/frontend/c/preproc.c'), str(ROOT/'src/frontend/c/source_reader.c'), str(ROOT/'src/platform/wasi/flash_fs_host.c'), '-o', str(binary)]
            r = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
            args = [runtime, 'run', '--dir=.', str(binary)]
            r = subprocess.run(args, cwd=d, env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
            print('WASI '+r.stdout.strip())

    def test_native(self): self.suite(True)
    def test_wasi(self): self.suite(False)


if __name__ == '__main__': unittest.main()
