"""Exercise actual Symbol containers and arena/Type/AST payloads, including fatal exits."""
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
#include "ast.h"
#include "config.h"
static int blocks, allocations, registrations, fail_after=-1, fail_registration;
static size_t heap, peak;
static void *tracked_malloc(size_t n) {
    size_t *p;
    if(fail_after==0)return 0;
    if(fail_after>0)--fail_after;
    p=malloc(n+sizeof(size_t));if(!p)return 0;
    *p=n;heap+=n;if(heap>peak)peak=heap;++blocks;++allocations;return p+1;
}
static void tracked_free(void *v) {
    size_t *p;if(!v)return;p=(size_t*)v-1;heap-=*p;--blocks;
    memset(v,0xa5,*p);free(p);
}
static int tracked_atexit(void (*f)(void)) {
    ++registrations;return fail_registration ? -1 : atexit(f);
}
#define malloc tracked_malloc
#define free tracked_free
#define atexit tracked_atexit
#include "SYMTAB_SOURCE"
#undef malloc
#undef free
#undef atexit
ArkccConfig g_config;
void ark_log(const char *fmt,...) {va_list ap;va_start(ap,fmt);vfprintf(stderr,fmt,ap);va_end(ap);}
void ark_abort(const char *s) {fprintf(stderr,"FATAL %s\n",s);exit(90);}
static void check_exit(void) {
    int i;
    fprintf(stderr,"EXIT blocks=%d heap=%lu scope=%d\n",blocks,(unsigned long)heap,g_current_scope);
    if(blocks||heap||g_current_scope)_Exit(99);
    for(i=0;i<SYM_HASH_SIZE;i++)if(g_table[i])_Exit(99);
}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"CHECK %d %s\n",__LINE__,#x);return 1;}}while(0)
int main(int argc,char **argv) {
    int i,j,used;Symbol *first,*s;Type *tag,*ptr,**params;AstNode *ast;
    char *name,*copy,*alias;char temp[32];
    atexit(check_exit);mem_pool_reset();sym_init();
    if(argc>1) {
        if(!strcmp(argv[1],"malloc"))fail_after=0;
        if(!strcmp(argv[1],"second"))fail_after=1;
        if(!strcmp(argv[1],"registration"))fail_registration=1;
        sym_enter_scope();
        sym_add_borrowed(SYM_VAR,"fatal",type_int(),0);
        if(!strncmp(argv[1],"generation",10)) {
            mem_pool_reset();memset(mem_pool_alloc(1024),0xcc,1024);
            if(!strcmp(argv[1],"generation-find"))sym_find("fatal");
            if(!strcmp(argv[1],"generation-add"))sym_add(SYM_VAR,"new",type_int(),0);
            if(!strcmp(argv[1],"generation-enter"))sym_enter_scope();
            if(!strcmp(argv[1],"generation-leave"))sym_leave_scope();
            return 8;
        }
        if(!strcmp(argv[1],"arena")){mem_pool_alloc(8);mem_pool_alloc(ARK_POOL_SIZE);return 8;}
#ifdef XHCC
        for(i=1;i<ARK_SYM_SCRATCH_MAX_NODES+1;i++)sym_add_borrowed(SYM_VAR,"more",type_int(),i);
#endif
        return 8;
    }
    for(j=0;j<4;j++) {
        name=mem_strdup("Node");tag=type_struct(name,0);ptr=type_pointer(tag);
        params=mem_pool_alloc(sizeof(Type*)*2);params[0]=ptr;params[1]=type_int();
        alias=mem_strdup("real_function");ast=ast_new(AST_VAR,1);ast->type=ptr;ast->u.name=name;
        s=sym_add_borrowed(SYM_TYPEDEF,name,tag,0);CHECK(s->name==name);
        s=sym_add_borrowed(SYM_STRUCT_TAG,name,tag,0);
        CHECK(sym_find_typedef(name)->type==tag&&sym_find_tag(name)==s&&sym_is_typedef(name));
        strcpy(temp,"copied");s=sym_add(SYM_FUNC,temp,ptr,7);copy=s->name;
        CHECK(copy!=temp);temp[0]='!';CHECK(!strcmp(copy,"copied"));
        s->param_types=params;s->param_count=2;s->alias_target=alias;
        first=s;used=mem_pool_used();
#ifdef XHCC
        for(i=0;i<130;i++)sym_add_borrowed(SYM_VAR,"stable",ptr,i);
        CHECK(mem_pool_used()==used&&blocks==3&&g_sym_scratch.capacity==192);
        CHECK(heap==3*sizeof(SymChunk)&&first->param_types==params&&first->offset==7);
#endif
        sym_enter_scope();s=sym_add_borrowed(SYM_VAR,"copied",type_int(),9);
        CHECK(sym_find("copied")==s&&sym_find_current("copied")==s);
        sym_enter_scope();sym_add_borrowed(SYM_VAR,"copied",tag,11);sym_leave_scope();
        CHECK(sym_find("copied")==s);sym_leave_scope();CHECK(sym_find("copied")==first);
        CHECK(first->param_types[0]==ptr&&first->alias_target==alias);
        sym_init();CHECK(!blocks&&!heap&&!sym_find(name)&&sym_current_scope()==0);
        CHECK(ast->type->base==tag&&ast->u.name==name&&params[0]==ptr);
        CHECK(!strcmp(tag->tag,"Node")&&!strcmp(copy,"copied")&&!strcmp(alias,"real_function"));
        /* Repopulating the next phase must not corrupt escaped payloads. */
        sym_add_borrowed(SYM_VAR,"next",ptr,0);sym_leave_scope();CHECK(!sym_find("next"));
        sym_release();sym_release();CHECK(!blocks&&!heap);
    }
    /* Reuse an arena full of garbage only at the explicit new-TU boundary. */
    sym_init();sym_add(SYM_VAR,"old",type_int(),0);mem_pool_reset();
    memset(mem_pool_alloc(4096),0xcc,4096);sym_init();CHECK(!sym_find("old")&&!blocks);
    sym_add_borrowed(SYM_VAR,"fresh",type_int(),0);CHECK(sym_find("fresh"));sym_release();
#ifdef XHCC
    CHECK(registrations==1);
#else
    CHECK(registrations==0&&allocations==0);
#endif
    printf("symbol-ok allocations=%d peak=%lu Symbol=%lu\n",allocations,(unsigned long)peak,(unsigned long)sizeof(Symbol));
    return 0;
}
'''


class SymbolScratchTests(unittest.TestCase):
    def test_actual_symbol_table(self):
        self.run_table(False)

    def test_native_symbol_table(self):
        self.run_table(True)

    def run_table(self, native):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = os.environ.get('WASI_CC') or str(sdk / 'bin/clang.exe')
        if native:
            cc = os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
            if not Path(cc).is_file():
                self.skipTest('native gcc unavailable')
        runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        pd = Path(sys.executable).parent
        env['PATH'] = os.pathsep.join([str(pd), str(pd / 'Library/bin'), r'D:\miniconda3',
                                         r'D:\miniconda3\Library\bin', r'D:\msys64\ucrt64\bin', env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='symbol-scratch-', dir=ROOT / 'build') as temp:
            folder = Path(temp)
            source = folder / 'harness.c'
            source.write_text(HARNESS.replace('SYMTAB_SOURCE', (ROOT / 'src/frontend/c/symtab.c').as_posix()), encoding='utf-8')
            for limit in (8192, 65, 1, None):
                output = folder / (f'harness{limit}.exe' if native else f'harness{limit}.wasm')
                cmd = [cc, *([] if native else ['--target=wasm32-wasip1']), '-std=c99', '-O1', '-ffunction-sections', '-fdata-sections',
                       '-Wl,--gc-sections', '-DARK_POOL_SIZE=2097152', '-DARK_LINK_BUF_SIZE=128',
                       '-I'+str(ROOT / 'include')]
                if limit is not None:
                    cmd += [f'-DARK_SYM_SCRATCH_MAX_NODES={limit}', '-include', str(ROOT / 'include/xh_small.h')]
                cmd += [str(source), *[str(ROOT / p) for p in ('src/core/memory.c', 'src/frontend/c/type.c', 'src/frontend/c/ast.c')], '-o', str(output)]
                built = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(built.returncode, 0, built.stdout+built.stderr)
                cases = [('', 0, 'symbol-ok')] if limit is None else [('limit', 90, 'node limit exceeded')]
                if limit == 8192:
                    cases += [('', 0, 'symbol-ok'), ('malloc', 90, 'allocation failed'),
                              ('second', 90, 'allocation failed'), ('registration', 90, 'registration failed'),
                              ('arena', 90, 'memory pool exhausted')]
                    cases += [(f'generation-{op}', 90, 'generation changed') for op in ('find', 'add', 'enter', 'leave')]
                for mode, code, marker in cases:
                    invocation = [str(output)] if native else [runtime, 'run', str(output)]
                    run = subprocess.run([*invocation, *([mode] if mode else [])], env=env,
                                         capture_output=True, text=True, timeout=45)
                    self.assertEqual(run.returncode, code, run.stdout+run.stderr)
                    self.assertIn(marker, run.stdout+run.stderr)
                    self.assertIn('EXIT blocks=0 heap=0 scope=0', run.stderr)
                    if not mode:
                        print(run.stdout.strip())

if __name__ == '__main__':
    unittest.main()
