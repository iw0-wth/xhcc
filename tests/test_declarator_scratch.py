"""Production parser scratch lifetimes, bounded failure and fatal-exit cleanup.

Builds an isolated WASI harness, never the compiler application. The harness
includes the actual parser translation unit to observe private scratch state;
only its malloc/free/atexit calls are intercepted, not parsing or arena payloads.
"""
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
#include "config.h"
#include "diag.h"
#include "memory.h"
static int blocks, allocations, fail_after=-1, fail_registration, errors;
static size_t heap, peak;
static void *tracked_malloc(size_t n) {
    size_t *p;
    if (fail_after==0) return 0;
    if (fail_after>0) --fail_after;
    p=malloc(n+sizeof(size_t)); if(!p)return 0;
    *p=n; heap+=n; if(heap>peak)peak=heap; ++blocks; ++allocations;
    return p+1;
}
static void tracked_free(void *v) {
    size_t *p;if(!v)return;p=(size_t*)v-1;heap-=*p;--blocks;
    memset(v,0xa5,*p);free(p);
}
static int tracked_atexit(void (*f)(void)) {
    return fail_registration ? -1 : atexit(f);
}
#define malloc tracked_malloc
#define free tracked_free
#define atexit tracked_atexit
#include "PARSER_SOURCE"
#undef malloc
#undef free
#undef atexit
ArkccConfig g_config;
void ark_log(const char *fmt,...) { va_list ap;va_start(ap,fmt);vfprintf(stderr,fmt,ap);va_end(ap); }
void ark_abort(const char *s) { fprintf(stderr,"FATAL %s\n",s);exit(90); }
void diag_report_msg(DiagSeverity s,const DiagLoc*l,const char*m,const char*a,const char*b,const char*c) {
    (void)s;(void)l;(void)a;(void)b;(void)c;++errors;fprintf(stderr,"DIAG %s\n",m);
}
void diag_report(int code,DiagSeverity s,const DiagLoc*l,const char*a,const char*b,const char*c) {
    (void)code;diag_report_msg(s,l,"syntax error",a,b,c);
}
void diag_report_at_eof(int code,DiagSeverity s,const DiagLoc*l) {diag_report(code,s,l,0,0,0);}
int diag_at_limit(void) { return errors>=30; }
const char *diag_num(char *b,int n) {sprintf(b,"%d",n);return b;}
int fs_file_size(const char*p){(void)p;return -1;}
int fs_read_range(const char*p,unsigned o,void*b,unsigned n){(void)p;(void)o;(void)b;(void)n;return -1;}
static void check_exit(void) {
    fprintf(stderr,"EXIT blocks=%d heap=%lu\n",blocks,(unsigned long)heap);
    if(blocks||heap)_Exit(99);
}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"CHECK %d %s\n",__LINE__,#x);return 1;}}while(0)
static AstNode *program(const char *text) {
    static Lexer lex;lexer_init(&lex,text);return parse_program(&lex);
}
static AstNode *operand(const char *text) {
    static Lexer lex;lexer_init(&lex,text);return parse_asm_operand_expr(&lex);
}
int main(int argc,char **argv) {
    int i,j;AstNode *p,*e,*pick,*fn,*vla;char deep[300];
    atexit(check_exit);g_config.enable_vla=1;mem_pool_reset();
    if(argc>1) {
        if(!strcmp(argv[1],"malloc"))fail_after=0;
        if(!strcmp(argv[1],"second"))fail_after=1;
        if(!strcmp(argv[1],"registration"))fail_registration=1;
        if(!strcmp(argv[1],"arena")) {
            decl_scratch_begin();decl_scratch_alloc();mem_pool_alloc(8);mem_pool_alloc(ARK_POOL_SIZE);return 8;
        }
        if(!strcmp(argv[1],"generation")) {
            decl_scratch_begin();decl_scratch_alloc();mem_pool_reset();decl_scratch_begin();return 8;
        }
        strcpy(deep,"int ");for(i=0;i<40;i++)strcat(deep,"(");strcat(deep,"value");
        for(i=0;i<40;i++)strcat(deep,")");strcat(deep,";");program(deep);return 8;
    }
    for(i=0;i<25;i++) {
        mem_pool_reset();errors=0;
        p=program("typedef int (*FP)(int); int (*pick(int x))(int y){return (FP)0;} "
                  "int (*table[3])(int, int (*)(double)); int a[sizeof(int (*)(int))]; "
                  "int f(int n){int a[n]; return sizeof(int[n])+(int)(long)a;}");
        CHECK(p&&errors==0);CHECK(!blocks&&!heap&&!g_decl_scratch.live&&!g_decl_scratch.head);
        CHECK(p->u.program.decl_count>=4);
        /* Handoff AST, function-pointer parameters, names and VLA ASTs survive
         * freeing/poisoning all scratch chunks and later scratch reuse. */
        pick=fn=0;for(j=0;j<p->u.program.decl_count;j++) {
            AstNode *d=p->u.program.decls[j];
            if(d->kind==AST_FUNC_DECL||d->kind==AST_FUNC_DEF) {
                if(!strcmp(d->u.func.name,"pick"))pick=d;
                if(!strcmp(d->u.func.name,"f"))fn=d;
            }
        }
        CHECK(pick&&pick->u.func.param_count==1);
        CHECK(fn&&fn->u.func.body&&fn->u.func.body->u.block.stmt_count>=2);
        vla=fn->u.func.body->u.block.stmts[0];
        CHECK(vla->u.var.var_type->is_vla&&vla->u.var.var_type->vla_bound);
        CHECK(vla->u.var.var_type->vla_bound->kind==AST_VAR);
        CHECK(!strcmp(vla->u.var.var_type->vla_bound->u.name,"n"));
        CHECK(!strcmp(pick->u.func.params[0]->u.var.name,"x"));
        e=operand("(sizeof(int (*)(int, int (*)(double))))");CHECK(e&&!blocks&&!heap);
        CHECK(pick->u.func.params[0]->u.var.var_type->kind==TYPE_INT);
        CHECK(!strcmp(vla->u.var.var_type->vla_bound->u.name,"n"));
        CHECK(!operand("missing")&&!blocks);CHECK(!operand("(sizeof(int (*)(int))")&&!blocks);
        errors=0;program("int (*bad[2])(int; int next;");CHECK(errors>0&&!blocks&&!heap);
        /* This standalone operand starts a new TU after resetting its payload
         * arena. Unlike parse_program, the asm helper borrows the caller's
         * symbol table (including typedefs), so the caller must initialize it. */
        mem_pool_reset();sym_init();errors=0;e=operand("(sizeof(int[2][3]))");CHECK(e&&!blocks&&!heap);
    }
    /* Force stable-address chunk growth and release within one transaction. */
    mem_pool_reset();errors=0;strcpy(deep,"int ");
    for(i=0;i<40;i++)strcat(deep,"(");strcat(deep,"deep");
    for(i=0;i<40;i++)strcat(deep,")");strcat(deep,";");
    p=program(deep);CHECK(p&&!errors&&!blocks&&!heap);
    printf("scratch-ok allocations=%d peak=%lu node=%lu descriptor=%lu\n",allocations,
           (unsigned long)peak,(unsigned long)sizeof(DeclNode),(unsigned long)sizeof(g_decl_scratch));
    return 0;
}
'''


class DeclaratorScratchTests(unittest.TestCase):
    def test_production_parser(self):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = os.environ.get('WASI_CC') or str(sdk / 'bin/clang.exe')
        runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        pd = Path(sys.executable).parent
        env['PATH'] = os.pathsep.join([str(pd), str(pd / 'Library/bin'), env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='decl-scratch-', dir=ROOT / 'build') as temp:
            folder = Path(temp)
            source = folder / 'harness.c'
            source.write_text(HARNESS.replace('PARSER_SOURCE', (ROOT / 'src/frontend/c/parser.c').as_posix()), encoding='utf-8')
            sources = ['src/core/memory.c', 'src/frontend/c/lexer.c', 'src/frontend/c/source_reader.c',
                       'src/frontend/c/ast.c', 'src/frontend/c/type.c', 'src/frontend/c/symtab.c', 'src/frontend/c/sema.c']
            for limit in (1024, 2):
                output = folder / f'harness{limit}.wasm'
                cmd = [cc, '--target=wasm32-wasip1', '-std=c99', '-O1', '-ffunction-sections', '-fdata-sections',
                       '-Wl,--gc-sections', '-DARK_POOL_SIZE=2097152', '-DARK_LINK_BUF_SIZE=128',
                       f'-DARK_DECL_SCRATCH_MAX_NODES={limit}', '-include', str(ROOT / 'include/xh_small.h'),
                       '-I'+str(ROOT / 'include'), str(source), *[str(ROOT / s) for s in sources], '-o', str(output)]
                built = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(built.returncode, 0, built.stdout+built.stderr)
                cases = [('', 0, 'scratch-ok'), ('malloc', 90, 'allocation failed'),
                         ('second', 90, 'allocation failed'), ('registration', 90, 'registration failed'),
                         ('arena', 90, 'memory pool exhausted'), ('generation', 90, 'generation changed')] if limit==1024 else [('limit', 90, 'node limit exceeded')]
                for mode, code, marker in cases:
                    run = subprocess.run([runtime, 'run', str(output), *([mode] if mode else [])], env=env,
                                         capture_output=True, text=True, timeout=45)
                    self.assertEqual(run.returncode, code, run.stdout+run.stderr)
                    self.assertIn(marker, run.stdout+run.stderr)
                    self.assertIn('EXIT blocks=0 heap=0', run.stderr)
                    if not mode: print(run.stdout.strip())

if __name__ == '__main__':
    unittest.main()
