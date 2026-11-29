"""Exercise the actual private ARM text passes with reused/poisoned scratch."""
from pathlib import Path
import os, subprocess, sys, tempfile, unittest
from test_arm_emit_buffer import HARNESS as SUPPORT, SDK, WASM, ROOT

HARNESS = SUPPORT.split('static char reference')[0] + r'''
static char guarded[262146];
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"check line %d\n",__LINE__); return 1; } } while(0)
static void input(AsmBuffer *b, const char *s) {
    memset(guarded, 0x5a, sizeof guarded);
    asmbuf_init_fixed(b,guarded+1,262144); b->len=(int)strlen(s);
    memcpy(b->buf,s,b->len+1);
}
static int guards(void) { return guarded[0]==0x5a && guarded[262145]==0x5a; }
int main(void) {
    AsmBuffer b; int round,i;
    const char *raw="prefix\n    PUSH {r2}\n    .loc 1 2 0\n    POP {r3}\n    STR r4, [r6, #8]\n    LDR r4, [r6, #8]\n    MOV r0, r1\n    ADD r0, r0, #7\n";
    const char *done="prefix\n    MOV r3, r2\n    .loc 1 2 0\n    STR r4, [r6, #8]\n    ADD r0, r1, #7\n";
    for(round=0;round<3;round++) {
        used=0; input(&b,raw);
        memset(&g_text_pass_workspace,0xa5,sizeof g_text_pass_workspace);
        pp_r1(&b,7); CHECK(guards());
        memset(&g_text_pass_workspace,0x3c,sizeof g_text_pass_workspace);
        pp_r3(&b,7); CHECK(guards());
        memset(&g_text_pass_workspace,0xff,sizeof g_text_pass_workspace);
        CHECK(cp_pass(&b,7)==1); CHECK(guards()); CHECK(!strcmp(b.buf,done));
        CHECK(cp_pass(&b,7)==0); CHECK(guards()); CHECK(!strcmp(b.buf,done));
        /* The last legal slot and overflow path use the production splitter. */
        input(&b,"");
        for(i=0;i<PP_MAX_LINES;i++) { b.buf[2*i]=';'; b.buf[2*i+1]='\n'; }
        b.len=2*PP_MAX_LINES; b.buf[b.len]=0;
        pp_r1(&b,0); pp_r3(&b,0); CHECK(cp_pass(&b,0)==0); CHECK(guards());
        b.buf[b.len++]=';'; b.buf[b.len++]='\n'; b.buf[b.len]=0;
        pp_r1(&b,0); pp_r3(&b,0); CHECK(cp_pass(&b,0)==0);
        CHECK(b.len==2*(PP_MAX_LINES+1)); CHECK(guards());
        /* A short function after overflow must not consume stale entries. */
        input(&b,"    MOV r0, r1\n    ADD r0, r0, #7\n");
        CHECK(cp_pass(&b,0)==1); CHECK(!strcmp(b.buf,"    ADD r0, r1, #7\n")); CHECK(guards());
    }
    puts("PASS sequential ARM scratch poisoning, deterministic text, capacity and canaries"); return 0;
}
'''

class ArmStaticBuffers(unittest.TestCase):
    def test_production_passes_reuse_scratch(self):
        with tempfile.TemporaryDirectory(dir=ROOT/'build',prefix='arm-static-share-') as tmp:
            out=Path(tmp); src=out/'h.c'; src.write_text(HARNESS); vm=out/'h.wasm'
            env=os.environ.copy(); pd=Path(sys.executable).parent
            env['PATH']=os.pathsep.join([str(pd),str(pd/'Library/bin'),env.get('PATH','')])
            sources=['src/ir/ir.c','src/ir/stack_depth.c','src/ir/ir_contract.c','src/ir/ir_contract_legacy.c','src/frontend/c/type.c','src/frontend/c/agginit.c','src/core/codegen_common.c','src/backend/arm/thumb1.c','src/backend/rules/arm_rules.c','src/backend/rules/template.c','src/backend/rules/semantic.c','src/backend/rules/abi.c','src/backend/rules/encoder.c','src/backend/rules/relocation.c','src/backend/rules/selector.c','src/backend/rules/abiplan_wire.c','src/core/scatter.c']
            p=subprocess.run([str(SDK/'clang.exe'),'--target=wasm32-wasip1','-O2','-ffunction-sections','-fdata-sections','-I.','-Iinclude','-Iconfig','-Iobject','-include','include/xh_small.h','-DTEST_ARM','-DXH_IR_TEST_DIR="build"',str(src),*sources,'-Wl,--gc-sections','-o',str(vm)],cwd=ROOT,env=env,capture_output=True,text=True)
            self.assertEqual(p.returncode,0,p.stderr)
            p=subprocess.run([WASM,'run','--dir=.',str(vm)],cwd=ROOT,capture_output=True,text=True)
            self.assertEqual(p.returncode,0,p.stderr); self.assertIn('PASS',p.stdout)

if __name__=='__main__': unittest.main()
