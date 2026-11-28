"""Compile the caller-owned IR harness from source for native and WASI.
No compiler production build, legacy IR dependency, or allocation is involved.
"""
from pathlib import Path
import os
import shutil
import subprocess
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build' / 'engine-ir-tests'
SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
HARNESS = r'''
#include "xh_engine_ir.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define I XH_ENGINE_IR_I32
#define U XH_ENGINE_IR_U32
#define V XH_ENGINE_IR_VOID
#define INS(op,t,a) {XH_ENGINE_IR_##op,t,a}
static XhEngineIrInstruction code0[256], code1[256], code2[256];
static XhEngineIrBlock blocks0[32], blocks1[32], blocks2[32];
static uint32_t locals0[32], locals1[32], locals2[32];
static XhEngineIrFunction funcs[16];
static XhEngineIrModule module;
static void setup(void) {
    static const XhEngineIrInstruction a[] = {
        INS(CONST,I,0xffffffffu), INS(DIRECT_CALL,I,202),
        INS(DIRECT_CALL,I,303), INS(LOCAL_SET,I,0),
        INS(LOCAL_GET,I,0), INS(RETURN,I,0)
    };
    static const XhEngineIrInstruction b[] = {
        INS(LOCAL_GET,I,0), INS(CONST,I,1), INS(BINARY,I,XH_ENGINE_IR_ADD),
        INS(RETURN,I,0)
    };
    memset(funcs,0,sizeof(funcs));
    memcpy(code0,a,sizeof(a)); memcpy(code1,b,sizeof(b));
    locals0[0]=I; locals1[0]=I; locals2[0]=I;
    blocks0[0]=(XhEngineIrBlock){0,0,6};
    blocks1[0]=(XhEngineIrBlock){0,0,4};
    funcs[0]=(XhEngineIrFunction){101,XH_ENGINE_IR_FUNCTION_EXPORT,I,0,1,locals0,6,code0,1,blocks0,NULL};
    funcs[1]=(XhEngineIrFunction){202,0,I,1,1,locals1,4,code1,1,blocks1,NULL};
    funcs[2]=(XhEngineIrFunction){303,XH_ENGINE_IR_FUNCTION_IMPORT,I,1,1,locals2,0,0,0,0,NULL};
    module=(XhEngineIrModule){XH_ENGINE_IR_VERSION,0,XH_ENGINE_IR_MODULE_HAS_ENTRY,101,3,funcs};
}
static void single(const XhEngineIrInstruction *c,uint32_t n,uint32_t ret) {
    memcpy(code0,c,n*sizeof(*c));
    blocks0[0]=(XhEngineIrBlock){0,0,n};
    funcs[0].return_type=ret; funcs[0].code_count=n;
    funcs[0].block_count=1;
}
static void branch(void) {
    static const XhEngineIrInstruction c[]={
        INS(CONST,U,1),INS(BRANCH_IF,V,2),
        INS(BRANCH,V,2),INS(CONST,I,8),INS(RETURN,I,0)
    };
    single(c,5,I); funcs[0].block_count=3;
    blocks0[0]=(XhEngineIrBlock){0,0,2};
    blocks0[1]=(XhEngineIrBlock){1,2,1};
    blocks0[2]=(XhEngineIrBlock){2,3,2};
}
static int run(int c) {
    XhEngineIrError e;
    unsigned char before[sizeof(funcs)+sizeof(module)+sizeof(code0)+sizeof(code1)+sizeof(code2)+sizeof(blocks0)+sizeof(blocks1)+sizeof(blocks2)+sizeof(locals0)+sizeof(locals1)+sizeof(locals2)];
    unsigned char after[sizeof(before)];
    size_t pos=0;
    XhEngineIrStatus result;
    uint32_t j;
    static const XhEngineIrInstruction simple[]={INS(CONST,I,5),INS(RETURN,I,0)};
    setup();
    switch(c) {
    case 0: break;
    case 1: branch(); break;
    case 2: single(simple,2,I); code0[0]=(XhEngineIrInstruction)INS(LOCAL_GET,I,0); break; /* zero initialized local */
    case 3: single(simple,2,I); code0[0].operand=0x80000000u; break;
    case 4: module.version=1; break;
    case 5: module.required_features=XH_ENGINE_IR_FEATURE_FLOAT; break;
    case 6: funcs[0].return_type=3; break;
    case 7: code0[0].opcode=999; break;
    case 8: code0[0].opcode=XH_ENGINE_IR_INDIRECT_CALL; break;
    case 9: code1[2].operand=999; break;
    case 10: funcs[0].flags=0x80000000u; break;
    case 11: module.flags=0x80000000u; break;
    case 12: module.function_count=UINT32_MAX; break;
    case 13: funcs[0].param_count=9; break;
    case 14: funcs[0].local_count=33; break;
    case 15: funcs[0].code_count=UINT32_MAX; break;
    case 16: funcs[0].block_count=33; break;
    case 17: module.functions=0; break;
    case 18: funcs[0].code=0; break;
    case 19: funcs[0].blocks=0; break;
    case 20: funcs[0].local_types=0; break;
    case 21: funcs[0].param_count=2; break;
    case 22: funcs[2].symbol_id=202; break;
    case 23: module.entry_symbol_id=999; break;
    case 24: module.entry_symbol_id=303; break;
    case 25: funcs[0].flags=0; break;
    case 26: funcs[2].code_count=1; funcs[2].code=code2; break;
    case 27: funcs[2].local_count=2; locals2[1]=I; break;
    case 28: funcs[0].code_count=0; funcs[0].code=0; break;
    case 29: blocks0[0].block_id=1; break;
    case 30: blocks0[0].instruction_count=0; break;
    case 31: blocks0[0].first_instruction=UINT32_MAX; break;
    case 32: blocks0[0].first_instruction=1; blocks0[0].instruction_count=UINT32_MAX; break;
    case 33: branch(); blocks0[1].first_instruction=1; break; /* overlap */
    case 34: branch(); blocks0[0].instruction_count=1; break; /* uncovered */
    case 35: code0[0]=(XhEngineIrInstruction)INS(RETURN,I,0); break;
    case 36: code0[5]=(XhEngineIrInstruction)INS(LOCAL_GET,I,0); break;
    case 37: code0[1].operand=999; break;
    case 38: code0[0].type=U; break; /* arg mismatch */
    case 39: code0[1].type=U; break; /* call return mismatch */
    case 40: code0[0]=(XhEngineIrInstruction)INS(DIRECT_CALL,I,202); break; /* missing arg */
    case 41: code0[3].type=U; break;
    case 42: code0[3].operand=32; break;
    case 43: code1[1].type=U; break; /* binary mixed scalar types */
    case 44: branch(); code0[0].type=I; break;
    case 45: branch(); code0[1].operand=3; break;
    case 46: branch(); code0[1].opcode=XH_ENGINE_IR_BRANCH; break; /* nonempty stack */
    case 47: branch(); code0[2]=(XhEngineIrInstruction)INS(BRANCH_IF,V,2); break; /* empty stack */
    case 48: branch(); code0[4]=(XhEngineIrInstruction)INS(BRANCH_IF,V,0); code0[3].type=U; break; /* no fallthrough */
    case 49: code0[5].operand=1; break;
    case 50: code0[5].type=V; break;
    case 51: single(simple,2,I); code0[0].type=V; break;
    case 52: locals0[0]=V; break;
    case 53: funcs[2].code=code2; break; /* zero-count pointer */
    case 54: funcs[0].local_count=0; funcs[0].local_types=locals0; break;
    case 55: module.flags=0; break; /* inactive entry not canonical */
    case 56: branch(); code0[1]=(XhEngineIrInstruction)INS(BRANCH,V,2); code0[0]=(XhEngineIrInstruction)INS(DIRECT_CALL,V,303); funcs[2].return_type=V; funcs[2].param_count=0; funcs[2].local_count=0; funcs[2].local_types=0; code0[2]=(XhEngineIrInstruction)INS(DROP,I,0); break; /* unreachable invalid block */
    case 57: {
        static const XhEngineIrInstruction v[]={INS(DIRECT_CALL,V,303),INS(RETURN,V,0)};
        single(v,2,V); funcs[2].return_type=V; funcs[2].param_count=0; funcs[2].local_count=0; funcs[2].local_types=0;
        break;
    }
    case 58: {
        static const XhEngineIrInstruction v[]={INS(CONST,I,1),INS(CONST,I,2),INS(BINARY,I,XH_ENGINE_IR_LT),INS(RETURN,U,0)};
        single(v,4,U); break;
    }
    case 59: {
        static const XhEngineIrInstruction v[]={INS(CONST,U,1),INS(CONST,U,2),INS(BINARY,U,XH_ENGINE_IR_EQ),INS(DROP,U,0),INS(RETURN,V,0)};
        single(v,5,V); break;
    }
    case 60: {
        /* Simultaneously reach all shape caps with 16 definitions, 32 blocks,
         * 256 instructions, 8 params and 32 locals per function. */
        for(j=0;j<32;++j)locals0[j]=I;
        for(j=0;j<32;++j){
            uint32_t at=j*8;
            blocks0[j]=(XhEngineIrBlock){j,at,8};
            code0[at]=(XhEngineIrInstruction)INS(CONST,I,1);
            code0[at+1]=(XhEngineIrInstruction)INS(LOCAL_SET,I,31);
            code0[at+2]=(XhEngineIrInstruction)INS(LOCAL_GET,I,31);
            code0[at+3]=(XhEngineIrInstruction)INS(CONST,I,2);
            code0[at+4]=(XhEngineIrInstruction)INS(BINARY,I,XH_ENGINE_IR_MUL);
            code0[at+5]=(XhEngineIrInstruction)INS(CONST,I,3);
            code0[at+6]=(XhEngineIrInstruction)INS(BINARY,I,XH_ENGINE_IR_SUB);
            code0[at+7]=(XhEngineIrInstruction)INS(RETURN,I,0);
        }
        funcs[0]=(XhEngineIrFunction){101,XH_ENGINE_IR_FUNCTION_EXPORT,I,8,32,locals0,256,code0,32,blocks0,NULL};
        for(j=1;j<16;++j){funcs[j]=funcs[0]; funcs[j].symbol_id=101+j;}
        module.function_count=16; break;
    }
    case 61: branch(); blocks0[0].first_instruction=3;blocks0[0].instruction_count=2;
        blocks0[2].first_instruction=0;blocks0[2].instruction_count=2;
        code0[0]=(XhEngineIrInstruction)INS(CONST,I,8);code0[1]=(XhEngineIrInstruction)INS(RETURN,I,0);
        code0[3]=(XhEngineIrInstruction)INS(CONST,U,1);code0[4]=(XhEngineIrInstruction)INS(BRANCH_IF,V,2);break;
    case 62: single(simple,2,I); code0[1]=(XhEngineIrInstruction)INS(RETURN,I,0);code0[0]=(XhEngineIrInstruction)INS(DROP,I,0);break;
    case 63: single(simple,2,V); code0[1]=(XhEngineIrInstruction)INS(RETURN,V,0);break;
    case 64: branch(); code0[2]=(XhEngineIrInstruction)INS(BRANCH,V,99);break;
    case 65: code0[0].type=99;break;
    case 66: module.required_features=XH_ENGINE_IR_FEATURE_VARIADIC;break;
    case 67: module.required_features=XH_ENGINE_IR_FEATURE_AGGREGATE;break;
    case 68: module.required_features=XH_ENGINE_IR_FEATURE_INDIRECT_CALL;break;
    case 69: module.function_count=0;module.functions=0;break;
    case 70: single(simple,2,I);code0[0]=(XhEngineIrInstruction)INS(DIRECT_CALL,I,101);break; /* recursion legal */
    case 71: module.flags=0;module.entry_symbol_id=0;break;
    case 72: code0[3]=(XhEngineIrInstruction)INS(DROP,I,1);break;
    case 73: funcs[0].local_count=2;locals0[1]=U;code0[0]=(XhEngineIrInstruction)INS(CONST,U,0);funcs[1].param_count=2;funcs[1].local_count=2;locals1[0]=I;locals1[1]=U;break; /* missing ordered args */
    case 74: {
        static const XhEngineIrInstruction v[]={INS(CONST,I,1),INS(CONST,U,2),INS(DIRECT_CALL,I,303),INS(RETURN,I,0)};
        single(v,4,I); funcs[2].param_count=2;funcs[2].local_count=2;locals2[0]=I;locals2[1]=U;break;
    }
    case 75: {
        static const XhEngineIrInstruction v[]={INS(CONST,U,1),INS(CONST,I,2),INS(DIRECT_CALL,I,303),INS(RETURN,I,0)};
        single(v,4,I); funcs[2].param_count=2;funcs[2].local_count=2;locals2[0]=I;locals2[1]=U;break;
    }
    case 76: funcs[0].name="exported";funcs[1].name="local";funcs[2].name="imported";break;
    case 77: funcs[0].name="";break;
    case 78: funcs[0].name="exported";funcs[2].name="exported";break;
    case 79: funcs[0].name="\xc0\xaf";break;
    case 80: funcs[0].name="\xed\xa0\x80";break;
    case 81: funcs[0].name="\xf4\x90\x80\x80";break;
    case 82: funcs[0].name="\xe0\x80\xaf";break;
    case 83: funcs[0].name="\xf0\x90";break;
    case 84: funcs[0].name="\x80";break;
    case 85: funcs[0].name="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789ab";break;
    case 86: funcs[0].name="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abc";break;
    case 87: funcs[0].name="\xe5\x87\xbd\xe6\x95\xb0";break;
    case 88: funcs[0].name="foo";funcs[1].name="Foo";break;
    case 89: funcs[0].name="local";funcs[1].name="local";break;
    case 90: funcs[0].name="\xf0\x90\x80\x80";break;
    case 91: {
        XhEngineIrFunction other=funcs[2];
        XhEngineIrModule tu={XH_ENGINE_IR_VERSION,0,0,0,1,&other};
        other.symbol_id=999;other.name="shared";
        if(xh_engine_ir_validate(&tu,0)!=XH_ENGINE_IR_OK)return 6;
        funcs[0].name="shared";break;
    }
    default:return 2;
    }
#define SNAP(dst,obj) memcpy((dst)+pos,&(obj),sizeof(obj));pos+=sizeof(obj)
#define ALL(dst) SNAP(dst,funcs);SNAP(dst,module);SNAP(dst,code0);SNAP(dst,code1);SNAP(dst,code2);SNAP(dst,blocks0);SNAP(dst,blocks1);SNAP(dst,blocks2);SNAP(dst,locals0);SNAP(dst,locals1);SNAP(dst,locals2)
    ALL(before);
    result=xh_engine_ir_validate(&module,&e);
    pos=0;ALL(after);
    if(memcmp(before,after,sizeof(before)))return 3;
    if(result!=e.status)return 4;
    if(xh_engine_ir_validate(&module,0)!=result)return 5;
    printf("%u %u %u %u\n",(unsigned)result,e.function,e.block,e.instruction);
    return 0;
}
int main(int argc,char **argv) {
    XhEngineIrError e;
    if(argc!=2)return 2;
    if(!strcmp(argv[1],"null")) {
        XhEngineIrStatus s=xh_engine_ir_validate(0,&e);
        printf("%u %u %u %u\n",(unsigned)s,e.function,e.block,e.instruction);return 0;
    }
    return run(atoi(argv[1]));
}
'''


class EngineIr(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        (OUT / 'harness.c').write_text(HARNESS, encoding='utf-8')
        cls.env = os.environ.copy()
        native = os.environ.get('CC') or shutil.which('gcc') or shutil.which('clang')
        if not native and Path(r'D:\msys64\ucrt64\bin\gcc.exe').is_file():
            native = r'D:\msys64\ucrt64\bin\gcc.exe'
        clang = SDK / 'bin' / ('clang.exe' if os.name == 'nt' else 'clang')
        wasmtime = os.environ.get('WASMTIME') or shutil.which('wasmtime')
        if not native or not clang.is_file() or not wasmtime:
            raise RuntimeError('Native C compiler, WASI_SDK_PATH and wasmtime are required')
        # LLVM's Windows binaries use the Python distribution's runtime DLLs.
        python_dir = Path(os.sys.executable).parent
        cls.env['PATH'] = os.pathsep.join([str(Path(native).parent), str(python_dir),
                                            str(python_dir / 'Library' / 'bin'),
                                            cls.env.get('PATH', '')])
        cls.commands = {}
        sources = [str(OUT / 'harness.c'), str(ROOT / 'src/engine/neutral_ir.c')]
        common = ['-std=c99', '-O2', '-Wall', '-Wextra', '-Werror', '-pedantic', '-I' + str(ROOT / 'include')]
        exe = OUT / ('harness.exe' if os.name == 'nt' else 'harness')
        wasm = OUT / 'harness.wasm'
        for command in ([native, *common, *sources, '-o', str(exe)],
                        [str(clang), '--target=wasm32-wasip1', *common, *sources, '-o', str(wasm)]):
            compiled = subprocess.run(command, cwd=ROOT, env=cls.env, capture_output=True, text=True)
            if compiled.returncode:
                raise RuntimeError(f'{command[0]} exited {compiled.returncode}:\n' + compiled.stdout + compiled.stderr)
        cls.commands['native'] = [str(exe)]
        cls.commands['wasi'] = [wasmtime, 'run', str(wasm)]

    def check(self, cases, status, location=None):
        for runtime, command in self.commands.items():
            for case in cases:
                with self.subTest(runtime=runtime, case=case):
                    p = subprocess.run([*command, str(case)], cwd=ROOT, env=self.env,
                                       capture_output=True, text=True)
                    self.assertEqual(p.returncode, 0, p.stdout + p.stderr)
                    result = tuple(map(int, p.stdout.split()))
                    self.assertEqual(result[0], status)
                    if location is not None:
                        self.assertEqual(result[1:], location)
                    if status == 0:
                        self.assertEqual(result[1:], (0xffffffff,) * 3)

    def test_valid_forward_import_calls_blocks_zero_locals_and_limits(self):
        self.check([0, 1, 2, 3, 57, 58, 59, 60, 61, 70, 71, 74], 0)

    def test_optional_utf8_names_and_module_uniqueness(self):
        self.check([76, 85, 87, 88, 90, 91], 0)
        self.check([77, 78, 79, 80, 81, 82, 83, 84, 86, 89], 1)

    def test_unsupported_versions_features_types_operations_and_flags(self):
        self.check([4, 5, 6, 7, 8, 9, 10, 11, 52, 65, 66, 67, 68], 2)

    def test_count_caps_before_pointer_or_span_access(self):
        self.check(range(12, 17), 3)

    def test_malformed_shapes_signatures_and_entry(self):
        self.check(list(range(17, 29)) + [53, 54, 55, 69], 1)
        self.check(['null'], 1, (0xffffffff,) * 3)

    def test_block_coverage_overflow_and_terminators(self):
        self.check(range(29, 37), 1)
        self.check([33], 1, (0, 1, 1))
        self.check([34], 1, (0, 0xffffffff, 1))
        self.check([32], 1, (0, 0, 0xffffffff))

    def test_exact_call_and_local_types(self):
        self.check(range(37, 44), 1)
        self.check([72, 73, 75], 1)
        self.check([38], 1, (0, 0, 1))
        self.check([75], 1, (0, 0, 2))

    def test_empty_branch_stacks_and_typed_returns(self):
        self.check(range(44, 52), 1)
        self.check([62, 63, 64], 1)

    def test_unreachable_blocks_are_validated(self):
        self.check([56], 1, (0, 1, 2))


if __name__ == '__main__':
    unittest.main()
