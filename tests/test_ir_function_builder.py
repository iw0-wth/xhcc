"""Exercise actual IR builder ownership and fatal cleanup in isolated WASI."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include "memory.h"
static int blocks, fail_after=-1, fail_registration;
static size_t heap, peak;
static void *tracked_malloc(size_t n) {
    size_t *p;
    if(fail_after==0)return 0;
    if(fail_after>0)--fail_after;
    p=malloc(n+sizeof(size_t));if(!p)return 0;
    *p=n;heap+=n;if(heap>peak)peak=heap;++blocks;return p+1;
}
static void tracked_free(void *v) {
    size_t *p;if(!v)return;p=(size_t*)v-1;heap-=*p;--blocks;
    memset(v,0xa5,*p);free(p);
}
static int tracked_atexit(void (*f)(void)) { return fail_registration?-1:atexit(f); }
#define malloc tracked_malloc
#define free tracked_free
#define atexit tracked_atexit
#include "IR_SOURCE"
#undef malloc
#undef free
#undef atexit
void ark_log(const char *fmt,...) {va_list ap;va_start(ap,fmt);vfprintf(stderr,fmt,ap);va_end(ap);}
void ark_abort(const char *s) {fprintf(stderr,"FATAL %s\n",s);exit(90);}
static void check_exit(void) {
    fprintf(stderr,"EXIT blocks=%d heap=%lu\n",blocks,(unsigned long)heap);
    if(blocks||heap)_Exit(99);
}
#define CHECK(x) do {if(!(x)){fprintf(stderr,"CHECK %d %s\n",__LINE__,#x);return 1;}}while(0)
int main(int argc,char **argv) {
    int i,j,before;IrFunc *f,*old;const char *payload;
    atexit(check_exit);mem_pool_reset();
    if(argc>1) {
        if(!strcmp(argv[1],"registration"))fail_registration=1;
        if(!strcmp(argv[1],"malloc"))fail_after=0;
        f=ir_func_builder_new("failure");
        if(!strcmp(argv[1],"second"))fail_after=0;
        if(!strcmp(argv[1],"nested"))ir_func_builder_new("nested");
        if(!strcmp(argv[1],"finish"))ir_func_builder_finish(ir_func_new("legacy"));
        if(!strcmp(argv[1],"generation")){mem_pool_reset();ir_emit(f,IR_NOP,0,0,0);}
        if(!strcmp(argv[1],"generation-finish")){mem_pool_reset();ir_func_builder_finish(f);}
        if(!strcmp(argv[1],"generation-new")){mem_pool_reset();ir_func_builder_new("next");}
        if(!strcmp(argv[1],"arena")){mem_pool_alloc(ARK_POOL_SIZE-mem_pool_used()-16);ir_emit(f,IR_RETURN,0,0,0);ir_func_builder_finish(f);}
        for(i=0;i<100000;i++)ir_emit(f,IR_PUSH_INT,i,0,0);
        return 8;
    }
    for(j=0;j<25;j++) {
        mem_pool_reset();old=ir_func_new("legacy");CHECK(old->code_capacity==64&&!blocks);
        f=ir_func_builder_new("function");CHECK(blocks==1&&f->code_capacity==64);
        payload=mem_strdup("persistent");before=mem_pool_used();
        for(i=0;i<150;i++) {
            g_ir_cur_line=i+1;ir_emit(f,IR_PUSH_INT,i,payload,i+2);
            f->code[f->code_count-1].aux2=i+3;f->code[f->code_count-1].abi_plan=i+4;
            ir_emit(old,IR_PUSH_INT,i,0,0);
        }
        CHECK(f->code_count==150&&f->code_capacity==256&&blocks==1);
        CHECK(peak>=384*sizeof(IrInst));
        ir_func_builder_finish(f);CHECK(!blocks&&!heap&&f->code_capacity==150);
        CHECK(!strcmp(f->name,"function")&&f->ret_type==0&&f->smc_num==-1&&f->global_reg==-1);
        CHECK(mem_pool_used()>before);
        for(i=0;i<150;i++)CHECK(f->code[i].val==i&&f->code[i].name==payload&&
            f->code[i].line==i+1&&f->code[i].aux==i+2&&f->code[i].aux2==i+3&&f->code[i].abi_plan==i+4);
        ir_emit(f,IR_RETURN,9,0,0);CHECK(f->code_count==151&&f->code_capacity==300&&!blocks);
        f=ir_func_builder_new("empty");ir_func_builder_finish(f);
        CHECK(!f->code&&!f->code_count&&!f->code_capacity&&!blocks);
        ir_emit(f,IR_RETURN,0,0,0);CHECK(f->code_count==1&&f->code_capacity==64&&!blocks);
        CHECK(!strcmp(payload,"persistent"));
    }
    printf("builder-ok peak=%lu inst=%lu\n",(unsigned long)peak,(unsigned long)sizeof(IrInst));return 0;
}
'''


class IrFunctionBuilderTests(unittest.TestCase):
    def test_builder_lifetime_and_failures(self):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = os.environ.get('WASI_CC') or str(sdk / 'bin/clang.exe')
        runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        pd = Path(sys.executable).parent
        env['PATH'] = os.pathsep.join([str(pd), str(pd / 'Library/bin'), env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='ir-builder-', dir=ROOT / 'build') as temp:
            source = Path(temp) / 'harness.c'
            source.write_text(HARNESS.replace('IR_SOURCE', (ROOT / 'src/ir/ir.c').as_posix()), encoding='utf-8')
            for limit in (1048576, 8000):
                output = Path(temp) / f'harness{limit}.wasm'
                cmd = [cc, '--target=wasm32-wasip1', '-std=c99', '-O1', '-ffunction-sections', '-fdata-sections',
                       '-Wl,--gc-sections', '-DARK_POOL_SIZE=2097152', '-DARK_LINK_BUF_SIZE=128',
                       f'-DARK_IR_BUILDER_MAX_BYTES={limit}', '-include', str(ROOT / 'include/xh_small.h'),
                       '-I'+str(ROOT / 'include'), str(source), str(ROOT / 'src/core/memory.c'), '-o', str(output)]
                built = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(built.returncode, 0, built.stdout+built.stderr)
                cases = [('', 0, 'builder-ok'), ('malloc', 90, 'allocation failed'),
                         ('second', 90, 'allocation failed'), ('registration', 90, 'registration failed'),
                         ('arena', 90, 'memory pool exhausted'), ('nested', 90, 'another function is active'),
                         ('finish', 90, 'does not match'), ('generation', 90, 'generation changed'),
                         ('generation-finish', 90, 'generation changed'), ('generation-new', 90, 'generation changed'),
                         ('limit', 90, 'byte limit exceeded')] if limit==1048576 else [('limit', 90, 'byte limit exceeded')]
                for mode, code, marker in cases:
                    with self.subTest(limit=limit, mode=mode):
                        run = subprocess.run([runtime, 'run', str(output), *([mode] if mode else [])],
                                             capture_output=True, text=True, timeout=45)
                        self.assertEqual(run.returncode, code, run.stdout+run.stderr)
                        self.assertIn(marker, run.stdout+run.stderr)
                        self.assertIn('EXIT blocks=0 heap=0', run.stderr)
                        if not mode: print(run.stdout.strip())

if __name__ == '__main__':
    unittest.main()
