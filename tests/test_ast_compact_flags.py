"""Run actual AST constructors and compare the header layout with git baseline.

Only private harnesses are built; this never rebuilds the compiler application.
Set AST_BASELINE_REF to compare with a revision other than the original baseline.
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
#include <limits.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include "old_ast.h"
#include "ast.h"
#include "config.h"
#include "memory.h"
ArkccConfig g_config;
void ark_log(const char *fmt, ...) { va_list ap; va_start(ap,fmt);vfprintf(stderr,fmt,ap);va_end(ap); }
void ark_abort(const char *s) { fprintf(stderr,"FATAL %s\n",s);exit(90); }
#define CHECK(x) do { if(!(x)) { fprintf(stderr,"CHECK %d: %s\n",__LINE__,#x);return 1; } } while(0)
/* Explicit C member names exercise public field access; the loop below checks
 * every independent bit against every other bit, rather than just all-ones. */
#define FUNC_FLAGS(X) X(is_external) X(is_static) X(is_variadic) X(is_irq) X(is_weak) X(is_naked) X(is_used) X(is_unused) X(is_asm_func) X(forceinline) X(is_inline) X(is_softfp) X(is_constructor) X(is_destructor) X(is_deprecated) X(is_value_in_regs) X(is_pure) X(is_unused_result) X(is_const_attr) X(is_interwork)
#define VAR_FLAGS(X) X(is_global) X(is_static) X(is_extern) X(is_const) X(has_at) X(is_used) X(is_unused) X(is_vla) X(is_tls)
#define PREFIX(X) X(kind) X(type) X(line) X(col) X(fval) X(sizeof_operand) X(sizeof_is_vla) X(u)
int main(void) {
    AstNode *fn,*var,*num,operand,copy; Type ty; AstNode *params[1];
    int bit,k,value,i; int edges[]={INT_MIN,-1,0,1,INT_MAX};
    mem_pool_reset(); memset(&operand,0,sizeof operand);memset(&ty,0,sizeof ty);
    params[0]=&operand;
    fn=ast_func_def("function",&ty,params,1,&operand,17);
    var=ast_var_decl("variable",&ty,&operand,23);
    CHECK(fn->kind==AST_FUNC_DEF && fn->line==17 && fn->col==0);
    CHECK(fn->type==0 && fn->fval==0 && fn->sizeof_operand==0 && fn->sizeof_is_vla==0);
    CHECK(fn->u.func.smc_num==-1 && fn->u.func.global_reg==-1);
    CHECK(fn->u.func.ret_type==&ty && fn->u.func.params==params && fn->u.func.body==&operand);
    CHECK(var->u.var.var_type==&ty && var->u.var.init==&operand);
#define ZERO_FUNC(f) CHECK(fn->u.func.f==0);
    FUNC_FLAGS(ZERO_FUNC)
#define ZERO_VAR(f) CHECK(var->u.var.f==0);
    VAR_FLAGS(ZERO_VAR)
    for(bit=-1;bit<=20;bit++) {
        k=0;
#define SET_FUNC(f) fn->u.func.f=(bit==20 || k++==bit);
        FUNC_FLAGS(SET_FUNC)
        copy=*fn;k=0;
#define CHECK_FUNC(f) CHECK(copy.u.func.f==(bit==20 || k++==bit));
        FUNC_FLAGS(CHECK_FUNC)
        CHECK(copy.u.func.ret_type==&ty && copy.u.func.params==params && copy.u.func.body==&operand);
    }
    for(bit=-1;bit<=9;bit++) {
        k=0;
#define SET_VAR(f) var->u.var.f=(bit==9 || k++==bit);
        VAR_FLAGS(SET_VAR)
        copy=*var;k=0;
#define CHECK_VAR(f) CHECK(copy.u.var.f==(bit==9 || k++==bit));
        VAR_FLAGS(CHECK_VAR)
        CHECK(copy.u.var.var_type==&ty && copy.u.var.init==&operand);
    }
    fn->u.func.alias_target="alias";fn->u.func.asm_body="asm";
    var->u.var.section="section";var->u.var.vla_size_expr=&operand;
    for(i=0;i<5;i++) {
        value=edges[i];
        fn->u.func.param_count=value;fn->u.func.svc_num=value;fn->u.func.pack_align=value;
        fn->u.func.smc_num=value;fn->u.func.global_reg=value;copy=*fn;
        CHECK(copy.u.func.param_count==value && copy.u.func.svc_num==value && copy.u.func.pack_align==value);
        CHECK(copy.u.func.smc_num==value && copy.u.func.global_reg==value);
        CHECK(copy.u.func.alias_target==fn->u.func.alias_target && copy.u.func.asm_body==fn->u.func.asm_body);
        var->u.var.align_bytes=value;var->u.var.global_reg=value;copy=*var;
        CHECK(copy.u.var.align_bytes==value && copy.u.var.global_reg==value);
        CHECK(copy.u.var.section==var->u.var.section && copy.u.var.vla_size_expr==&operand);
    }
    var->u.var.at_addr=UINT_MAX;copy=*var;CHECK(copy.u.var.at_addr==UINT_MAX);
    num=ast_num(LLONG_MIN,1);num->fval=1.25;num->sizeof_operand=&operand;num->sizeof_is_vla=2;
    copy=*num;CHECK(copy.u.num_val==LLONG_MIN && copy.fval==1.25 && copy.sizeof_operand==&operand && copy.sizeof_is_vla==2);
#define CHECK_PREFIX(f) CHECK(offsetof(AstNode,f)==offsetof(OldAstNode,f));
    PREFIX(CHECK_PREFIX)
    CHECK(offsetof(AstNode,u.var.var_type)==offsetof(OldAstNode,u.var.var_type));
    CHECK(sizeof(AstNode)<sizeof(OldAstNode));
    printf("ast-flags-ok ptr=%lu old=%lu new=%lu func=%lu var=%lu prefix=%lu saved12938=%lu\n",
           (unsigned long)sizeof(void*),(unsigned long)sizeof(OldAstNode),(unsigned long)sizeof(AstNode),
           (unsigned long)sizeof(fn->u.func),(unsigned long)sizeof(var->u.var),
           (unsigned long)offsetof(AstNode,u),(unsigned long)((sizeof(OldAstNode)-sizeof(AstNode))*12938));
    return 0;
}
'''


class AstCompactFlagsTests(unittest.TestCase):
    def test_native_and_wasi_actual_ast(self):
        env = os.environ.copy()
        pd = Path(sys.executable).parent
        env['PATH'] = os.pathsep.join([str(pd), str(pd / 'Library/bin'),
                                       r'D:\msys64\ucrt64\bin',
                                       r'D:\wasi-sdk-34.0-x86_64-windows\bin', env.get('PATH', '')])
        native = os.environ.get('AST_NATIVE_CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        wasi = os.environ.get('WASI_CC') or str(sdk / 'bin/clang.exe')
        runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        baseline = os.environ.get('AST_BASELINE_REF', '73297d2')
        old = subprocess.run(['git', 'show', f'{baseline}:include/ast.h'], cwd=ROOT,
                             capture_output=True, text=True, check=True, timeout=15).stdout
        old = old.replace('ARK_AST_H', 'OLD_ARK_AST_H').replace('AstNode', 'OldAstNode').replace('OldAstNodeKind', 'AstNodeKind')
        old = old.replace('ast_', 'old_ast_').replace('block_add_stmt', 'old_block_add_stmt')
        with tempfile.TemporaryDirectory(prefix='ast-flags-', dir=ROOT / 'build') as temp:
            folder = Path(temp)
            (folder / 'old_ast.h').write_text(old, encoding='utf-8')
            source = folder / 'harness.c'
            source.write_text(HARNESS, encoding='utf-8')
            for label, cc, options in [('native', native, []), ('wasi', wasi, ['--target=wasm32-wasip1'])]:
                with self.subTest(target=label):
                    output = folder / ('harness.exe' if label=='native' else 'harness.wasm')
                    cmd = [cc, *options, '-std=c99', '-O1', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers',
                           '-DARK_POOL_SIZE=65536', '-DARK_LINK_BUF_SIZE=128', '-I'+str(ROOT/'include'),
                           str(source), str(ROOT/'src/frontend/c/ast.c'), str(ROOT/'src/frontend/c/type.c'),
                           str(ROOT/'src/core/memory.c'), '-o', str(output)]
                    built = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(built.returncode, 0, built.stdout+built.stderr)
                    run_cmd = [str(output)] if label=='native' else [runtime, 'run', str(output)]
                    run = subprocess.run(run_cmd, env=env, capture_output=True, text=True, timeout=45)
                    self.assertEqual(run.returncode, 0, run.stdout+run.stderr)
                    self.assertIn('ast-flags-ok', run.stdout)
                    print(label, run.stdout.strip())


if __name__ == '__main__':
    unittest.main()
