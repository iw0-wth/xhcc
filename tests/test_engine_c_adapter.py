"""Production C lexer/parser/sema -> owned neutral IR; never builds main/MPY."""
from pathlib import Path
import os
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build' / 'engine-c-adapter-tests'
HARNESS = r'''
#include "xh_engine_c_adapter.h"
#include "parser.h"
#include "sema.h"
#include "memory.h"
#include "config.h"
#include "diag.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
ArkccConfig g_config;
int g_irgen_no_builtin=1;
static int errors, outstanding, oom;
void ark_log(const char *fmt,...) { (void)fmt; }
void ark_abort(const char *s) { fprintf(stderr,"abort: %s\n",s); exit(90); }
int diag_at_limit(void) { return 0; }
void diag_report_at_eof(int code,DiagSeverity sev,const DiagLoc *loc) { (void)code;(void)loc;if(sev==DIAG_SEV_ERROR)errors++; }
int fs_file_size(const char *path) { (void)path;return -1; }
int fs_read_range(const char *path,uint32_t off,unsigned char *buf,uint32_t count) { (void)path;(void)off;(void)buf;(void)count;return -1; }
void diag_report(int code,DiagSeverity severity,const DiagLoc *loc,const char *a,const char *b,const char *c) {
    (void)code;(void)loc;(void)a;(void)b;(void)c;if(severity==DIAG_SEV_ERROR)errors++;
}
void diag_report_msg(DiagSeverity severity,const DiagLoc *loc,const char *fmt,const char *a,const char *b,const char *c) {
    (void)loc;(void)fmt;(void)a;(void)b;(void)c;if(severity==DIAG_SEV_ERROR)errors++;
}
static void *allocate(void *ctx,size_t bytes) { void *p; (void)ctx; if(oom)return 0;p=malloc(bytes);if(p)outstanding++;return p; }
static void release(void *ctx,void *p) { (void)ctx;if(p)outstanding--;free(p); }
static const XhEngineIrFunction *find(const XhEngineIrModule *m,uint32_t id) {
    uint32_t j;for(j=0;j<m->function_count;j++)if(m->functions[j].symbol_id==id)return &m->functions[j];return 0;
}
/* Independent neutral interpreter is only a test oracle. Production execution
 * is through the program descriptor and third-party engine. */
static uint32_t execute(const XhEngineIrModule *m,const XhEngineIrFunction *f,const uint32_t *args,unsigned depth) {
    uint32_t locals[32]={0},stack[256],sp=0,bi=0,j,ticks=0;
    if(!f || depth>20)exit(71);
    if(f->flags&XH_ENGINE_IR_FUNCTION_IMPORT) {
        if(strcmp(f->name,"external_add"))exit(72);
        return args[0]+11;
    }
    for(j=0;j<f->param_count;j++)locals[j]=args[j];
    while(++ticks<10000) {
        const XhEngineIrBlock *b=&f->blocks[bi];
        for(j=0;j<b->instruction_count;j++) {
            const XhEngineIrInstruction *i=&f->code[b->first_instruction+j];
            uint32_t a,c,result;
            switch(i->opcode) {
            case XH_ENGINE_IR_CONST:stack[sp++]=i->operand;break;
            case XH_ENGINE_IR_LOCAL_GET:stack[sp++]=locals[i->operand];break;
            case XH_ENGINE_IR_LOCAL_SET:locals[i->operand]=stack[--sp];break;
            case XH_ENGINE_IR_DROP:--sp;break;
            case XH_ENGINE_IR_BINARY:
                c=stack[--sp];a=stack[--sp];
                switch(i->operand) {
                case XH_ENGINE_IR_ADD:result=a+c;break;
                case XH_ENGINE_IR_SUB:result=a-c;break;
                case XH_ENGINE_IR_MUL:result=a*c;break;
                case XH_ENGINE_IR_EQ:result=a==c;break;
                case XH_ENGINE_IR_LT:result=i->type==XH_ENGINE_IR_I32?(int32_t)a<(int32_t)c:a<c;break;
                default:exit(73);
                }
                stack[sp++]=result;break;
            case XH_ENGINE_IR_BRANCH:bi=i->operand;break;
            case XH_ENGINE_IR_BRANCH_IF:bi=stack[--sp]?i->operand:bi+1;break;
            case XH_ENGINE_IR_DIRECT_CALL: {
                const XhEngineIrFunction *callee=find(m,i->operand);
                if(!callee)exit(74);
                sp-=callee->param_count;
                result=execute(m,callee,&stack[sp],depth+1);
                if(i->type!=XH_ENGINE_IR_VOID)stack[sp++]=result;
                break;
            }
            case XH_ENGINE_IR_RETURN:return i->type==XH_ENGINE_IR_VOID?0:stack[--sp];
            default:exit(75);
            }
        }
    }
    exit(76);
}
int main(int argc,char **argv) {
    Lexer lex; AstNode *ast; XhEngineCModule *owner=0; XhEngineIrModule module;
    XhEngineCDiagnostic diag; XhEngineCServices services={0,allocate,release};
    int ok;uint32_t value;
    if(argc<2)return 2;
    oom=argc>2;
    mem_pool_reset();type_set_long_size(4);type_set_ptr_size(4);
    lexer_init(&lex,argv[1]);ast=parse_program(&lex);
    if(!ast || errors || sema_check(ast) || errors) { puts("frontend rejected");return 3; }
    ok=xh_engine_c_adapt(ast,&module,&owner,&services,&diag);
    if(!ok) {
        if(owner || module.functions || module.function_count || outstanding)return 80;
        printf("reject %d %d %s\n",diag.status,diag.line,diag.message);return 0;
    }
    if(xh_engine_ir_validate(&module,0)!=XH_ENGINE_IR_OK || !outstanding)return 81;
    /* Poison/reuse the entire frontend arena before accessing neutral names,
     * signatures and code. Adapter output must have no borrowed AST pointers. */
    mem_pool_reset();memset(mem_pool_alloc(131072),0xa5,131072);
    if(!module.flags) { xh_engine_c_module_destroy(owner);if(outstanding)return 82;puts("ok library");return 0; }
    value=execute(&module,find(&module,module.entry_symbol_id),0,0);
    if(strcmp(xh_engine_c_symbol_name(owner,module.entry_symbol_id),"main"))return 83;
    printf("ok %u %u %u\n",value,module.function_count,find(&module,module.entry_symbol_id)->local_count);
    xh_engine_c_module_destroy(owner);
    return outstanding?84:0;
}
'''


class EngineCAdapter(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cc = os.environ.get('HOST_CC') or shutil.which('gcc') or shutil.which('clang')
        if not cc and Path(r'D:\msys64\ucrt64\bin\gcc.exe').is_file():
            cc = r'D:\msys64\ucrt64\bin\gcc.exe'
        if not cc:
            raise RuntimeError('Native C compiler required')
        OUT.mkdir(parents=True, exist_ok=True)
        src = OUT / 'harness.c'
        src.write_text(HARNESS, encoding='utf-8')
        cls.env = os.environ.copy()
        cls.env['PATH'] = str(Path(cc).parent) + os.pathsep + cls.env.get('PATH', '')
        cls.exe = OUT / ('harness.exe' if os.name == 'nt' else 'harness')
        sources = ['src/engine/c_adapter.c', 'src/engine/neutral_ir.c',
                   'src/frontend/c/lexer.c', 'src/frontend/c/source_reader.c',
                   'src/frontend/c/parser.c', 'src/frontend/c/ast.c',
                   'src/frontend/c/type.c', 'src/frontend/c/sema.c',
                   'src/frontend/c/symtab.c', 'src/core/memory.c']
        cmd = [cc, '-std=c99', '-O1', '-Wall', '-Wextra', '-I' + str(ROOT / 'include'),
               str(src), *[str(ROOT / p) for p in sources], '-o', str(cls.exe)]
        built = subprocess.run(cmd, env=cls.env, capture_output=True, text=True)
        if built.returncode:
            raise RuntimeError(built.stdout + built.stderr)

    def run_source(self, source, oom=False):
        p = subprocess.run([str(self.exe), source, *(['oom'] if oom else [])],
                           env=self.env, capture_output=True, text=True)
        self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
        return p.stdout.strip()

    def result(self, source, expected):
        out = self.run_source(source)
        self.assertTrue(out.startswith('ok '), out)
        self.assertEqual(int(out.split()[1]), expected)
        return out

    def reject(self, source, status=2):
        out = self.run_source(source)
        self.assertTrue(out.startswith(f'reject {status} '), out)

    def test_arithmetic_initialization_assignment_and_wrapping(self):
        self.result('int main(void){ int a=3,b=4; a=a+b*2; return a-1; }', 10)
        self.result('unsigned main(void){ unsigned a=4294967295u; return a+1u; }', 0)
        self.result('int main(void){return -1;}', 0xffffffff)
        self.result('int main(void){return (int)3;}', 3)
        self.result('unsigned main(void){return (unsigned)3;}', 3)
        self.result('unsigned main(void){return (unsigned)-1;}', 0xffffffff)
        self.result('int main(void){return (int)(unsigned)-1;}', 0xffffffff)

    def test_resolved_sizeof_target_model_constants(self):
        self.result('int main(void){return sizeof(int)+sizeof(long);}', 8)
        self.result('int main(void){int x=3;return sizeof(x)+sizeof(long);}', 8)
        self.result('int main(void){if(sizeof(int)<sizeof(long)+1u)return 8;return 0;}', 8)
        self.result('int main(void){int n=sizeof(int)+sizeof(long);return n;}', 8)
        self.reject('int main(void){int x=1;return sizeof(int)+x;}')

    def test_shadow_scope_stable_indices(self):
        out = self.result('int main(void){int x=3; {int x=7;x=x+1;} {int x=9;x=x+1;} return x;}', 3)
        self.assertEqual(out.split()[3], '3')

    def test_if_else_while_comparison_and_scalar_truth(self):
        self.result('int main(void){int x=0;while(x<5){x=x+1;}if(x==5)return 13;else return 20;}', 13)
        self.result('int main(void){int x=-2;if(x)return 7;else return 9;}', 7)
        self.result('int main(void){int x=0;if(x)x=8;else x=3;return x;}', 3)
        self.result('int main(void){int x=1;if(x){if(x==1)x=4;else x=8;}else x=9;return x;}', 4)
        self.result('int main(void){int x=0;while(x<3){if(x==2)return 17;x=x+1;}return 5;}', 17)
        self.result('unsigned main(void){unsigned x=4294967295u;if(x<1u)return 1u;return 2u;}', 2)

    def test_forward_prototype_import_and_owned_names(self):
        self.result('int external_add(int); int helper(int);int main(void){return external_add(helper(4));}int helper(int x){return x*2;}', 19)
        self.result('int f(int);int f(int);int f(int x){return x+2;}int main(void){return f(4);}', 6)
        self.assertEqual(self.run_source('int external_add(int);'), 'ok library')
        self.result('void f(void){return;}int main(void){f();return 3;}', 3)

    def test_no_fallback_for_unsupported_nodes_types_storage_qualifiers(self):
        for source in [
            'int g;int main(void){return 0;}',
            'int main(void){int *p;return 0;}',
            'int main(void){int a[2];return 0;}',
            'int main(void){struct S{int x;} s;return 0;}',
            'int main(void){float x=1.0f;return 0;}',
            'int main(void){long long x=1;return 0;}',
            'int main(void){static int x;return 0;}',
            'int main(void){volatile int x=0;return 0;}',
            'int main(void){const int x=0;return x;}',
            'int main(void){__asm__("nop");return 0;}',
            'int f(int,...);int main(void){return 0;}',
            'int main(void){return 4/2;}',
            'int main(void){for(;;)return 1;}',
            'int main(void){int x=0;return (unsigned)x;}',
            'int main(void){int x=0;return x<1;}',
            'int main(void){unsigned x=0u;return x==0u;}',
            'int main(void){int x=0;x=(x<1);return x;}',
            'int main(void){int x=0;if((x<1)+2)return 1;return 0;}',
        ]:
            with self.subTest(source=source):
                self.reject(source)

    def test_limits_and_failure_cleanup(self):
        self.reject('int f(int a,int b,int c,int d,int e,int f,int g,int h,int i);', 3)
        self.reject('int main(void){' + ''.join(f'int x{i}=0;' for i in range(33)) + 'return 0;}', 3)
        self.reject(''.join(f'int f{i}(void);' for i in range(17)), 3)
        self.reject('int main(void){int x=0;' + 'x=x+1;' * 70 + 'return x;}', 3)
        self.reject('int main(void){int x=0;' + 'if(x)x=1;' * 12 + 'return x;}', 3)
        self.assertTrue(self.run_source('int main(void){return 0;}', oom=True).startswith('reject 4 '))
        self.assertTrue(self.run_source('int f(int,int,int,int,int,int,int,int);').startswith('ok '))
        self.result('int main(void){' + ''.join(f'int x{i}=0;' for i in range(32)) + 'return x31;}', 0)
        self.assertTrue(self.run_source(''.join(f'int f{i}(void);' for i in range(16))).startswith('ok '))

    def test_typed_constant_and_runtime_conversion_rejections(self):
        self.reject('unsigned main(void){return 1;}')
        self.reject('unsigned main(void){unsigned x=0u;return x+1;}')
        self.reject('int main(void){unsigned x=0u;return (int)x;}')
        self.reject('int main(void){return (int)1.0;}')
        self.reject('int main(void){return (int)1LL;}')


if __name__ == '__main__':
    unittest.main()
