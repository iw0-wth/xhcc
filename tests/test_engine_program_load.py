"""Independent loader tests. VM callbacks are link stubs: no VM semantics claimed.
Actual executable integration links program_vm.c (see VM/package test suites).
"""
from pathlib import Path
import importlib.util
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('engine_program_asm', ROOT/'tools/engine_program_asm.py')
asm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(asm)

def get(data, index): return struct.unpack_from('<I',data,index*4)[0]
def patch(data, index, value):
    data=bytearray(data);struct.pack_into('<I',data,index*4,value);return bytes(data)
def section_word(data, section, index, value):
    return patch(data,get(data,20+section*2)//4+index,value)
def simple(**kwargs):
    p=asm.ProgramBuilder(**kwargs)
    p.proc('root').emit('LI',imm=0).emit('RET')
    return p.build()

def cases():
    good=simple()
    yield 'minimal',good,True
    yield 'old-neutral-ir',patch(good,5,1),False
    yield 'old-query-epoch',patch(good,6,1),False
    yield 'abi-metadata',simple(abi_id=173),True
    yield 'utf8',simple(name='引擎',cpus=[dict(name='核心')]),True
    yield 'opaque-machine',simple(machine=65535,format_flags=0xffffffff),True
    yield 'max-name-bytes',simple(name='e'*64,cpus=['c'*64]),True
    yield 'elf',simple(format_kind=1,relocations=[(11,255,8)]),True
    for n in range(len(good)):
        yield 'truncate-'+str(n),good[:n],False
    for i in [0,1,2,3,4,5,6,7,8,13,17,18,19,*range(38,64)]:
        yield 'header-'+str(i),patch(good,i,get(good,i)^1),False
    for i,maxi in [(9,4096),(10,64),(11,8),(12,32)]:
        yield 'count-over-'+str(i),patch(good,i,maxi+1),False
        if i!=12:yield 'count-zero-'+str(i),patch(good,i,0),False
    for i in range(9):
        yield 'offset-'+str(i),patch(good,20+i*2,0xffffffff),False
        yield 'length-'+str(i),patch(good,21+i*2,get(good,21+i*2)+1),False
    yield 'trailing',patch(good+b'\0',3,len(good)+1),False
    yield 'manifest-reserved',section_word(good,0,23,1),False
    for i,v in [(0,0),(3,16),(4,8),(5,64),(6,8),(7,0),(8,3),(8,131072),
                (9,1),(10,1),(11,8),(12,8),(13,0),(14,2),(15,64),(16,2),
                (17,65536),(17,0),(19,0),(20,0),(20,0x80000000),(21,1),(22,16)]:
        yield f'manifest-{i}-{v}',section_word(good,0,i,v),False
    for i in range(24):
        yield 'limit-over-'+str(i),section_word(good,1,i,asm.DEFAULT_LIMITS[i]+1),False
        if i not in (3,4,7):yield 'limit-zero-'+str(i),section_word(good,1,i,0),False
    for i in range(24,32):yield 'limit-reserved-'+str(i),section_word(good,1,i,1),False
    yield 'low-metadata',section_word(good,1,21,1),False
    yield 'low-total',section_word(good,1,22,1),False
    for i,v in [(0,4096),(1,0),(1,65),(2,16),(7,3),(9,1),(10,1),(11,1)]:
        yield f'cpu-{i}-{v}',section_word(good,2,i,v),False
    yield 'duplicate-cpu',simple(cpus=['same','same']),False
    yield 'max-cpus',simple(cpus=[f'cpu{i}' for i in range(8)]),True
    yield 'max-relocs',simple(relocations=[(i+1,i,4) for i in range(32)]),True
    yield 'duplicate-reloc',simple(relocations=[(1,1,4),(1,2,4)]),False
    for row in [(0,1,4),(1,1,3)]:yield 'bad-reloc-'+str(row),simple(relocations=[row]),False
    yield 'elf-reloc-over',simple(format_kind=1,relocations=[(1,256,4)]),False
    # Coverage and shortest-form UTF8 (mutating bytes, not using Python decoder).
    for payload in [b'\0',b'\xc0\xaf',b'\xed\xa0\x80',b'\xf4\x90\x80\x80',b'\xe0\x80\xaf',b'\x80',b'\xf0\x90']:
        b=bytearray(good);off=get(good,28)
        b[off:off+len(payload)]=payload
        yield 'utf8-'+payload.hex(),bytes(b),False
    yield 'uncovered-strings',section_word(good,0,2,1),False
    # A positive string span is followed by minimal alignment padding.
    for i in range(9):
        off=get(good,20+i*2);length=get(good,21+i*2)
        if length and (off+length)%4 and i<8:
            b=bytearray(good);b[off+length]=1
            yield 'nonzero-padding',bytes(b),False
    for i,v in [(0,1),(1,0),(1,3)]:yield f'proc-{i}-{v}',section_word(good,5,i,v),False
    for i in range(3):
        yield 'root-not-start-'+str(i),patch(good,14+i,1),False
        yield 'abi-role-'+str(i),section_word(good,6,i*2,0),False
        yield 'abi-start-'+str(i),section_word(good,6,i*2+1,1),False
    # All 27 operations including statically unreachable bodies are checked.
    valid={1:(15,0,0xffffffff),2:(15,15,0),3:(15,15|(15<<16),0),
           4:(0,0,0),5:(0,0,0),6:(0,0,0),7:(0,0,0),8:(0,0,0),9:(0,0,0),
           10:(0,0,1),11:(0,0,5),12:(0,0,0),13:(15,1,0),14:(0,0,'root'),
           15:(15,0,0),16:(0,0,65535),17:(15,15|(5<<16),0xffffffff),
           18:(15,15|(2<<16),0xffffffff),19:(8,0,57),20:(15,0,26),
           21:(8,0,10),22:(8,0,6),23:(8,0,2),24:(8,0,1),25:(8,0,4),
           26:(8,0,1),27:(8,0,0)}
    for op,params in valid.items():
        p=asm.ProgramBuilder();p.proc('root').emit(op,*params).emit('RET')
        b=p.build();yield f'op-valid-{op}',b,True
        yield f'op-reg-{op}',section_word(b,7,1,16),False
        yield f'op-mask-{op}',section_word(b,0,20,1<<14 if op!=15 else 0),False
        if op>=19 and op!=20:yield f'op-window-{op}',section_word(b,7,1,9),False
        if op in asm.EFFECTS:yield f'op-effect-{op}',section_word(b,0,22,0),False
    for op in [0,28,0xffffffff]:yield f'unknown-op-{op}',section_word(good,7,0,op),False
    invalid={1:(0,1,0),2:(0,16,0),3:(0,16,0),4:(0,0,1),5:(0,16<<16,0),
             6:(0,0,1),7:(0,0,1),8:(0,0,1),9:(0,0,1),10:(0,0,2),
             11:(0,0,6),12:(0,0,2),13:(0,2,0),14:(0,0,1),15:(0,0,1),
             16:(0,0,0),17:(0,6<<16,0),18:(0,3<<16,0),19:(0,0,6),
             20:(0,0,12),21:(0,0,11),22:(0,0,7),23:(0,0,3),24:(0,0,2),
             25:(0,0,0),26:(0,0,2),27:(0,0,1)}
    for op,params in invalid.items():
        p=asm.ProgramBuilder();p.proc('root').emit(op,*params).emit('RET')
        yield f'op-invalid-{op}',p.build(),False
    for op,imm,limit in [('LABEL',0,3),('FIXUP',0,3),('FIXUP',0,4),('EVENT',4,7)]:
        p=asm.ProgramBuilder();p.proc('root').emit(op,imm=imm).emit('RET')
        p.limits[limit]=0
        yield f'used-zero-cap-{op}-{limit}',p.build(),False
    p=asm.ProgramBuilder();p.proc('root').emit('FIXUP',imm=1).emit('RET')
    p.limits[3]=p.limits[4]=p.limits[7]=0
    yield 'resolve-no-facilities',p.build(),True
    # Every defined selector, and holes, are validated even when never executed.
    properties=[*range(1,6),*range(16,24),32,*range(40,43),*range(48,51),56,57,58,59]
    for x in range(61):
        p=asm.ProgramBuilder();p.proc('root').emit('IRGET',imm=x).emit('RET')
        yield f'property-{x}',p.build(),x in properties
    p=asm.ProgramBuilder();p.proc('root').emit('JMP',imm='other');p.proc('other').emit('RET')
    yield 'cross-procedure-branch',p.build(),False
    p=asm.ProgramBuilder();p.proc('root').emit('JCC',imm='root')
    yield 'conditional-last',p.build(),False
    p=asm.ProgramBuilder()
    for i in range(64):p.proc('proc'+str(i)).emit('RET')
    yield 'max-procedures',p.build(),True
    p=asm.ProgramBuilder();p.proc('root')
    for i in range(4095):p.emit('LI')
    p.emit('RET');yield 'max-code',p.build(),True
    yield 'max-ro',simple(rodata=b'x'*65536,cpus=[dict(name='base',ro_length=65536)]),True
    p=asm.ProgramBuilder(rodata=b'x'*65536);p.proc('root')
    for i in range(4095):p.emit('LI')
    p.emit('RET');yield 'combined-owned-metadata-over',p.build(),False
    p=asm.ProgramBuilder();p.proc('root').emit('JMP',imm='done').label('done').emit('RET')
    yield 'symbolic-label',p.build(),True

STUBS=r'''
#include "xh_engine_program_internal.h"
XhEngineStatus xh_engine_program_vm_preflight(const XhEngineDesc*d,const XhEngineConfig*c,const XhEngineIrModule*m){(void)d;(void)c;(void)m;return XH_ENGINE_OK;}
int xh_engine_program_vm_open(const XhEngineDesc*d,const XhEngineConfig*c,void**x){(void)d;(void)c;(void)x;return -1;}
int xh_engine_program_vm_compile_function(void*x,const XhEngineIrModule*m,const XhEngineIrFunction*f){(void)x;(void)m;(void)f;return -1;}
int xh_engine_program_vm_finalize(void*x){(void)x;return -1;}
void xh_engine_program_vm_close(void*x,int s){(void)x;(void)s;}
'''
RUNNER=r'''
#include "xh_engine_program_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static size_t ledger, allocated;static unsigned calls,fail_n,freed;
static void put32(unsigned char*p,uint32_t v){p[0]=(unsigned char)v;p[1]=(unsigned char)(v>>8);p[2]=(unsigned char)(v>>16);p[3]=(unsigned char)(v>>24);}
static void *alloc_mem(void*u,size_t n,size_t a){void*p;(void)u;(void)a;
 calls++;if(calls==fail_n)return NULL;p=malloc(n);if(p){ledger+=n;allocated=n;}return p;}
static void free_mem(void*u,void*p,size_t n,size_t a){(void)u;(void)a;
 if(n!=allocated||ledger<n)abort();
 ledger-=n;freed++;free(p);}
int main(void){XhEngineServices s={NULL,alloc_mem,free_mem,NULL};size_t i;unsigned checks=0;
 if(xh_engine_program_descriptor(NULL)||xh_engine_program_object_capacity(NULL)||xh_engine_program_abi_id(NULL))return 1;
 xh_engine_program_release(NULL);
 {XhEngineProgram*p=(XhEngineProgram*)1;XhEngineServices bad=s;
  if(xh_engine_program_load(NULL,256,&s,&p)!=XH_ENGINE_INVALID||p)return 9;
  if(xh_engine_program_load(fixtures[0].data,fixtures[0].size,&s,NULL)!=XH_ENGINE_INVALID)return 10;
  bad.alloc=NULL;p=(XhEngineProgram*)1;
  if(xh_engine_program_load(fixtures[0].data,fixtures[0].size,&bad,&p)!=XH_ENGINE_INVALID||p)return 11;
  bad=s;bad.free=NULL;p=(XhEngineProgram*)1;
  if(xh_engine_program_load(fixtures[0].data,fixtures[0].size,&bad,&p)!=XH_ENGINE_INVALID||p)return 12;
 }
 for(i=0;i<sizeof(fixtures)/sizeof(fixtures[0]);i++){
  const struct fixture*f=&fixtures[i];XhEngineProgram*p=(XhEngineProgram*)1;XhEngineStatus st;
  unsigned char *alias=malloc(f->size?f->size:1);memcpy(alias,f->data,f->size);
  calls=freed=fail_n=0;st=xh_engine_program_load(alias,f->size,&s,&p);
  if((st==XH_ENGINE_OK)!=f->ok || (!f->ok&&p)){
   printf("fixture %s status %d expected %u\n",f->name,st,f->ok);return 2;}
  if(f->ok){const XhEngineDesc*d=xh_engine_program_descriptor(p);uint32_t op=xh_ep_u32(p->code);
   if(!d||d->implementation!=p||d->api_version!=XH_ENGINE_API_VERSION||d->preflight!=xh_engine_program_vm_preflight||
     xh_engine_desc_validate(d)!=XH_ENGINE_OK||ledger!=p->allocation_bytes||p->allocation_bytes!=sizeof(*p)+f->size)return 3;
   if(xh_engine_program_abi_id(p)!=xh_ep_u32(f->data+xh_ep_u32(f->data+80)+19*4))return 16;
   if(d->ir_version!=XH_ENGINE_IR_VERSION)return 17;
   if(xh_engine_program_object_capacity(p)!=xh_ep_u32(f->data+xh_ep_u32(f->data+88)+23*4))return 15;
    memset(alias,0,f->size);if(xh_ep_u32(p->code)!=op||!d->name[0])return 4;
   xh_engine_program_release(p);if(ledger||freed!=1)return 5;
   if(i==0){uint32_t limitoff=xh_ep_u32(f->data+88);size_t exact=sizeof(*p)+f->size;
    memcpy(alias,f->data,f->size);put32(alias+limitoff+21*4,(uint32_t)exact);
    fail_n=0;
    if(xh_engine_program_load(alias,f->size,&s,&p)!=XH_ENGINE_OK)return 13;
    xh_engine_program_release(p);put32(alias+limitoff+21*4,(uint32_t)exact-1);
    if(xh_engine_program_load(alias,f->size,&s,&p)!=XH_ENGINE_LIMIT||p||ledger)return 14;
   }
   /* Exact every-Nth allocation matrix: this compact loader owns one block. */
   calls=freed=0;fail_n=1;p=(XhEngineProgram*)1;
   st=xh_engine_program_load(f->data,f->size,&s,&p);
   if(st!=XH_ENGINE_FAILED||p||ledger||freed)return 6;
   calls=freed=0;fail_n=2;
   if(xh_engine_program_load(f->data,f->size,&s,&p)!=XH_ENGINE_OK||calls!=1)return 7;
   xh_engine_program_release(p);
  }
  free(alias);if(ledger)return 8;checks++;
 }
 printf("engine-program loader: %u fixtures, native/WASI immutable copy and allocation rollback OK\n",checks);return 0;
}
'''

class LoaderTests(unittest.TestCase):
    def test_native_and_wasi(self):
        native=os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
        wasi=Path(os.environ.get('WASI_SDK_PATH',r'D:\wasi-sdk-34.0-x86_64-windows'))/'bin/clang.exe'
        runtime=os.environ.get('WASMTIME',shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
        env=os.environ.copy()
        env['PATH']=os.pathsep.join((str(Path(native).parent),str(Path(sys.executable).parent/'Library/bin'),str(Path(sys.executable).parent),env.get('PATH','')))
        fixtures=list(cases())
        source=['#include <stddef.h>']
        for i,(_,data,_) in enumerate(fixtures):
            source.append('static const unsigned char f%d[]={%s};'%(i,','.join(map(str,data)) or '0'))
        source.append('static const struct fixture {const char*name;const unsigned char*data;size_t size;unsigned ok;} fixtures[]={')
        source.extend('{"%s",f%d,%d,%d},'%(name,i,len(data),ok) for i,(name,data,ok) in enumerate(fixtures))
        source.append('};')
        with tempfile.TemporaryDirectory(prefix='xh-program-load-') as temp:
            temp=Path(temp);(temp/'main.c').write_text('\n'.join(source)+RUNNER)
            (temp/'stubs.c').write_text(STUBS)
            for kind,cc in [('native',native),('wasi',str(wasi))]:
                with self.subTest(kind=kind):
                    out=temp/('load.wasm' if kind=='wasi' else 'load.exe')
                    cmd=[cc,'-std=c99','-Wall','-Wextra','-Werror','-I',str(ROOT/'include'),
                         str(temp/'main.c'),str(temp/'stubs.c'),str(ROOT/'src/engine/program_load.c'),
                         str(ROOT/'src/engine/engine_host.c'),str(ROOT/'src/engine/neutral_ir.c'),'-o',str(out)]
                    subprocess.run(cmd,check=True,env=env)
                    subprocess.run([runtime,str(out)] if kind=='wasi' else [str(out)],check=True,env=env)

if __name__=='__main__':unittest.main()
