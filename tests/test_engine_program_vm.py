"""Execute real loader + VM + SDK guard on native and WASI (no loader stubs)."""
from pathlib import Path
import importlib.util
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location('epasm', ROOT/'tools/engine_program_asm.py')
asm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(asm)
C = r'''
#include "xh_engine_program.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static const char *expected_bytes="\x12\x34\x56\x78";
static size_t live,peak;static unsigned allocations,failat,events,commits,aborts,begins,sinkfail;
static void *alloc(void*u,size_t n,size_t a){void*p;(void)u;(void)a;if(++allocations==failat)return NULL;p=malloc(n);if(p){live+=n;if(live>peak)peak=live;}return p;}
static void release(void*u,void*p,size_t n,size_t a){(void)u;(void)a;live-=n;free(p);}
static void diag(void*u,uint32_t c,const char*m){(void)u;(void)c;(void)m;}
static int begin(void*u){(void)u;begins++;return 0;}
static int emit(void*u,const XhEngineEvent*e){(void)u;events++;if(e->kind==2&&(e->as.bytes.size!=4||memcmp(e->as.bytes.data,expected_bytes,4)))return -1;return sinkfail?-1:0;}
static int commit(void*u){(void)u;commits++;return 0;}
static void abort_sink(void*u){(void)u;aborts++;}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(int argc,char**argv){int k;static const XhEngineIrInstruction code[]={{1,1,0},{9,1,0}};static const XhEngineIrBlock blocks[]={{0,0,2}};static const XhEngineIrFunction functions[]={{17,0,1,0,0,NULL,2,code,1,blocks,"f\xc3\xa9"},{19,0,1,0,0,NULL,2,code,1,blocks,NULL}};static const XhEngineIrModule module={XH_ENGINE_IR_VERSION,0,0,0,2,functions};
 for(k=1;k<argc;k++){FILE*f;long n;unsigned char*data;XhEngineProgram*p=NULL;XhEngineServices s={NULL,alloc,release,diag};XhEngineConfig c;XhEngineStatus st;unsigned round,total=0,expect=argv[k][0]=='p';expected_bytes=strstr(argv[k],"resize")?"\x12\0\0\0":"\x12\x34\x56\x78";f=fopen(argv[k],"rb");CHECK(f);CHECK(!fseek(f,0,SEEK_END));n=ftell(f);rewind(f);data=malloc((size_t)n);CHECK(data);CHECK(fread(data,1,(size_t)n,f)==(size_t)n);fclose(f);
 for(round=0;round<2;round++){allocations=0;failat=0;begins=events=commits=aborts=0;sinkfail=round;CHECK(xh_engine_program_load(data,(size_t)n,&s,&p)==XH_ENGINE_OK);memset(&c,0,sizeof c);c.struct_size=sizeof c;c.api_version=XH_ENGINE_API_VERSION;c.target_model=xh_engine_program_descriptor(p)->model;c.cpu_id="base";c.output_profile=1;c.services=s;c.sink.user=NULL;c.sink.begin=begin;c.sink.emit=emit;c.sink.commit=commit;c.sink.abort=abort_sink;st=xh_engine_compile(xh_engine_program_descriptor(p),&c,&module);CHECK(begins==(!strstr(argv[k],"preflight")));if(round==0){CHECK((st==XH_ENGINE_OK)==expect);if(expect)CHECK(commits==1&&aborts==0);else CHECK(!commits);}else if(events)CHECK(st!=XH_ENGINE_OK&&aborts==1&&!commits);total=allocations;xh_engine_program_release(p);CHECK(!live);}
 for(round=1;round<=total;round++){allocations=0;failat=round;begins=events=commits=aborts=0;sinkfail=0;p=NULL;st=xh_engine_program_load(data,(size_t)n,&s,&p);if(st==XH_ENGINE_OK){memset(&c,0,sizeof c);c.struct_size=sizeof c;c.api_version=XH_ENGINE_API_VERSION;c.target_model=xh_engine_program_descriptor(p)->model;c.cpu_id="base";c.output_profile=1;c.services=s;c.sink.begin=begin;c.sink.emit=emit;c.sink.commit=commit;c.sink.abort=abort_sink;st=xh_engine_compile(xh_engine_program_descriptor(p),&c,&module);xh_engine_program_release(p);}CHECK(st!=XH_ENGINE_OK);CHECK(!live);CHECK(!commits);}
 free(data);printf("%s OK peak=%zu\n",argv[k],peak);}
 return 0;}
'''

NESTED = r'''
#include "xh_engine_program.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static size_t live;static unsigned outer_events,inner_events,commits,aborts,nested;
static const XhEngineDesc *inner_desc;static XhEngineConfig inner_config;
static const XhEngineIrInstruction code[]={{1,1,0},{9,1,0}};
static const XhEngineIrBlock blocks[]={{0,0,2}};
static const XhEngineIrFunction functions[]={{17,0,1,0,0,NULL,2,code,1,blocks,NULL}};
static const XhEngineIrModule module={XH_ENGINE_IR_VERSION,0,0,0,1,functions};
static void ndiag(void*u,uint32_t c,const char*m){(void)u;fprintf(stderr,"nested diagnostic %u %s\n",c,m);}
static void *allocate(void*u,size_t n,size_t a){void*p;(void)u;(void)a;p=malloc(n);if(p)live+=n;return p;}
static void release(void*u,void*p,size_t n,size_t a){(void)u;(void)a;live-=n;free(p);}
static int begin(void*u){(void)u;return 0;}
static int commit(void*u){(void)u;commits++;return 0;}
static void abort_sink(void*u){(void)u;aborts++;}
static int emit(void*u,const XhEngineEvent*e){unsigned inner=u!=NULL;uint32_t expected=inner?0x87654321:0x12345678;const uint8_t*b;unsigned i;
 if(inner)inner_events++;else outer_events++;
 if(!inner&&!nested){nested=1;if(xh_engine_compile(inner_desc,&inner_config,&module)!=XH_ENGINE_OK)return -1;}
 if(e->kind==2){if(e->as.bytes.size!=4)return -1;b=e->as.bytes.data;for(i=0;i<4;i++)if(b[i]!=(uint8_t)(expected>>(8*i)))return -1;}
 return 0;}
static XhEngineProgram *load(const char*path,XhEngineServices*s){FILE*f=fopen(path,"rb");long n;uint8_t*data;XhEngineProgram*p=NULL;if(!f)return NULL;if(fseek(f,0,SEEK_END)){fclose(f);return NULL;}n=ftell(f);rewind(f);data=malloc((size_t)n);if(!data){fclose(f);return NULL;}if(fread(data,1,(size_t)n,f)!=(size_t)n){free(data);fclose(f);return NULL;}fclose(f);if(xh_engine_program_load(data,(size_t)n,s,&p)!=XH_ENGINE_OK)p=NULL;free(data);return p;}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"nested line %d: %s\n",__LINE__,#x);return 1;}}while(0)
int main(int argc,char**argv){XhEngineProgram*a,*b;XhEngineServices s={NULL,allocate,release,ndiag};XhEngineConfig outer;unsigned mode;CHECK(argc==3);a=load(argv[1],&s);b=load(argv[2],&s);CHECK(a&&b);memset(&outer,0,sizeof outer);outer.struct_size=sizeof outer;outer.api_version=XH_ENGINE_API_VERSION;outer.target_model=xh_engine_program_descriptor(a)->model;outer.cpu_id="outer";outer.output_profile=1;outer.services=s;outer.sink.begin=begin;outer.sink.emit=emit;outer.sink.commit=commit;outer.sink.abort=abort_sink;inner_config=outer;inner_config.cpu_id="inner";inner_config.sink.user=&nested;
 for(mode=0;mode<2;mode++){inner_desc=xh_engine_program_descriptor(mode?b:a);outer_events=inner_events=commits=aborts=nested=0;CHECK(xh_engine_compile(xh_engine_program_descriptor(a),&outer,&module)==XH_ENGINE_OK);CHECK(nested==1&&outer_events==3&&inner_events==3&&commits==2&&!aborts);}
 xh_engine_program_release(b);xh_engine_program_release(a);CHECK(!live);puts("nested same-program/two-program live-context isolation OK");return 0;}
'''

def isolation_package(engine_id):
    p=asm.Program(engine_id=engine_id,cpus=[dict(name='outer',features=0x12345678),dict(name='inner',features=0x87654321)],rodata=b'x')
    def clear():
        for r in range(8):p.emit('LI',r)
    def stores(off,values):
        for i,val in enumerate(values):p.emit('LI',9,imm=val).emit('LI',10,imm=off+4*i).emit('STORE',9,10|(2<<16))
    def end():p.emit('LI',0).emit('RET')
    p.proc('open').emit('CONFIGGET',9,imm=2).emit('LI',10,imm=200).emit('STORE',9,10|(2<<16))
    clear();p.emit('LI',1,imm=4).emit('BUF');clear();p.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1)
    clear();p.emit('LI',1,imm=1).emit('CONFIGGET',3,imm=2).emit('BUF',imm=5);end()
    p.proc('function');end();p.proc('finalize');clear();p.emit('FIXUP',imm=1)
    stores(0,[1,8,1,1,1,1,0,1,0]);clear();p.emit('LI',2,imm=36).emit('EVENT',imm=1)
    # The outer SECTION sink has just compiled another VM before this load.
    p.emit('LI',10,imm=200).emit('LOAD',9,10|(2<<16)).emit('CONFIGGET',11,imm=2).emit('CMP',12,9|(11<<16)).emit('JCC',12,1,'private_ok').emit('TRAP',imm=91).label('private_ok')
    stores(40,[1,0,1,0,4]);clear();p.emit('LI',1,imm=40).emit('LI',2,imm=20).emit('EVENT',imm=2)
    stores(40,[1,4,1,0,4]);clear();p.emit('LI',1,imm=40).emit('LI',2,imm=20).emit('EVENT',imm=2);end()
    p.entry(open='open',function='function',finalize='finalize')
    return p.build()

def cases():
    result = {}
    def new(**kw):
        p=asm.Program(**kw);p.proc('open');return p
    def finish(p):
        p.entry(open='open',function='function',finalize='finalize')
        return p.build()
    def end(p): p.emit('LI',0,imm=0).emit('RET')
    def clear(p):
        for r in range(8): p.emit('LI',r)
    def check(p,r,val):
        p.emit('LI',15,imm=val).emit('CMP',14,r|(15<<16),0)
        name=f'ok{len(p.instructions)}';p.emit('JCC',14,1,name).emit('TRAP',imm=77).label(name)
    p=new(rodata=b'\x12\x34\x56\x78')
    # Exercise wrapping ALU, signed-by-bits comparisons, unaligned LE memory.
    p.emit('LI',1,imm=0xffffffff).emit('LI',2,imm=1)
    for op,val in [('ADD',0),('SUB',0xfffffffe),('MUL',0xffffffff),('AND',1),('OR',0xffffffff),('XOR',0xfffffffe)]:
        p.emit(op,3,1|(2<<16));check(p,3,val)
    p.emit('SHL',3,2|(2<<16));check(p,3,2)
    p.emit('SHR',3,1|(2<<16),1);check(p,3,0xffffffff)
    p.emit('SHR',3,1|(2<<16));check(p,3,0x7fffffff)
    for mode,val in [(0,0),(1,1),(2,0),(3,0),(4,1),(5,1)]:
        p.emit('CMP',3,1|(2<<16),mode);check(p,3,val)
    p.emit('MOV',4,2);check(p,4,1)
    p.emit('LI',5,imm=3).emit('STORE',1,5|(2<<16)).emit('LOAD',3,5|(2<<16));check(p,3,0xffffffff)
    p.emit('LI',5).emit('LOAD',3,5|(5<<16));check(p,3,0x78563412)
    p.emit('CONFIGGET',3,imm=1);check(p,3,0)
    clear(p);p.emit('COUNTER',imm=0)
    p.emit('LI',7,imm=99).emit('CALL',imm='child');check(p,0,123);check(p,7,99)
    end(p);p.proc('child').emit('LI',7,imm=88).emit('LI',0,imm=123).emit('RET')
    p.proc('function');check(p,1,0)
    # Full module signature query from each callback and private persistence.
    clear(p);p.emit('LI',1,imm=1).emit('IRGET',imm=16);check(p,0,19)
    p.emit('LI',5,imm=100).emit('LOAD',3,5|(2<<16)).emit('LI',2,imm=1).emit('ADD',3,3|(2<<16)).emit('STORE',3,5|(2<<16));end(p)
    p.proc('finalize').emit('LI',5,imm=100).emit('LOAD',3,5|(2<<16));check(p,3,2);end(p)
    result['p_alu']=finish(p)
    p=new();end(p);p.proc('function')
    clear(p);p.emit('IRGET',imm=58);check(p,0,3)
    for idx,byte in enumerate(b'f\xc3\xa9'):
        clear(p);p.emit('LI',2,imm=idx).emit('IRGET',imm=59);check(p,0,byte)
    clear(p);p.emit('LI',1,imm=1).emit('IRGET',imm=58);check(p,0,0)
    end(p);p.proc('finalize');end(p);result['p_name_queries']=finish(p)
    # Buffers, zeroing, names, decimal formatting, labels and forward fixups.
    ro=asm.words([1,4,1,1,5,1,0,1,0])+b'x'+b'\x12\x34\x56\x78'
    p=new(rodata=ro,relocations=[(8,9,4)])
    clear(p);p.emit('LI',1,imm=4).emit('BUF',imm=0);check(p,0,1)
    clear(p);p.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1)
    clear(p);p.emit('LI',1,imm=1).emit('LABEL',imm=0)
    clear(p);p.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('LABEL',imm=1)
    clear(p);p.emit('LI',1,imm=1).emit('LABEL',imm=2);check(p,0,4)
    clear(p);p.emit('LI',1,imm=1).emit('BUF',imm=2);check(p,0,4)
    # descriptor memory from RO; overwrite name offset from 0 to 36
    clear(p);p.emit('LI',3,imm=36).emit('LI',4,imm=1).emit('MEM',imm=1)
    p.emit('LI',9,imm=36).emit('LI',10,imm=24).emit('STORE',9,10|(2<<16))
    clear(p);p.emit('LI',1,imm=60).emit('LI',2,imm=10).emit('LI',3,imm=4294967295).emit('FORMAT');check(p,0,10)
    clear(p);p.emit('LI',1,imm=60).emit('LI',3,imm=10).emit('MEM')
    end(p);p.proc('function');end(p)
    p.proc('finalize');clear(p);p.emit('LI',1,imm=1).emit('LI',3,imm=1).emit('LI',4,imm=37).emit('LI',5,imm=4).emit('BUF',imm=6)
    clear(p);p.emit('FIXUP',imm=1)
    clear(p);p.emit('LI',2,imm=36).emit('EVENT',imm=1)
    # BYTES descriptor using STORE
    for off,val in enumerate([1,0,1,0,4]):p.emit('LI',9,imm=val).emit('LI',10,imm=80+off*4).emit('STORE',9,10|(2<<16))
    clear(p);p.emit('LI',1,imm=80).emit('LI',2,imm=20).emit('EVENT',imm=2);end(p)
    result['p_events']=finish(p)
    for name,op,a,b,imm in [('shift','SHL',0,1|(2<<16),0),('private','LOAD',0,1|(2<<16),0),('ro','LOAD',0,1|(5<<16),0),('trap','TRAP',0,0,88),('irphase','IRGET',0,0,1)]:
        p=new();p.emit('LI',1,imm=0xffffffff).emit('LI',2,imm=32).emit(op,a,b,imm);end(p);p.proc('function');end(p);p.proc('finalize');end(p);result['f_'+name]=finish(p)
    for phase in ['open','finalize']:
        for selector in [58,59]:
            q=new();clear(q)
            if phase=='open':q.emit('IRGET',imm=selector)
            end(q);q.proc('function');end(q);q.proc('finalize');clear(q)
            if phase=='finalize':q.emit('IRGET',imm=selector)
            end(q);result[f'f_name_phase_{phase}_{selector}']=finish(q)
    p=new();p.emit('JMP',imm='open');p.proc('function');end(p);p.proc('finalize');end(p);result['f_fuel']=finish(p)
    p=new();p.emit('CALL',imm='open');end(p);p.proc('function');end(p);p.proc('finalize');end(p);result['f_depth']=finish(p)
    p=new();end(p);p.proc('function');end(p);p.proc('finalize');clear(p);p.emit('IRGET',imm=1);end(p);result['f_final_ir']=finish(p)
    for name,build in [
        ('reserved',lambda q:q.emit('LI',7,imm=1).emit('COUNTER')),
        ('ir_oob',lambda q:q.emit('LI',1,imm=2).emit('IRGET',imm=16)),
        ('name_length_unused',lambda q:q.emit('LI',2,imm=1).emit('IRGET',imm=58)),
        ('name_byte_oob',lambda q:q.emit('LI',2,imm=3).emit('IRGET',imm=59)),
        ('name_byte_anonymous',lambda q:q.emit('LI',1,imm=1).emit('IRGET',imm=59)),
        ('name_function_oob',lambda q:q.emit('LI',1,imm=2).emit('IRGET',imm=58)),
        ('name_reserved',lambda q:q.emit('LI',3,imm=1).emit('IRGET',imm=59)),
        ('ir_unused',lambda q:q.emit('LI',2,imm=1).emit('IRGET',imm=16)),
        ('mem_overlap',lambda q:q.emit('LI',1,imm=1).emit('LI',3,imm=4).emit('MEM',imm=1)),
        ('format_span',lambda q:q.emit('LI',1,imm=65535).emit('LI',2,imm=10).emit('FORMAT')),
        ('buffer_bad',lambda q:q.emit('LI',1,imm=33).emit('BUF',imm=2)),
    ]:
        q=new();end(q);q.proc('function');clear(q);build(q);end(q);q.proc('finalize');end(q);result['f_'+name]=finish(q)
    q=new();end(q);q.proc('function');q.emit('LI',0,imm=1).emit('RET');q.proc('finalize');end(q);result['f_nonzero']=finish(q)
    # Zero fuel teardown: private clear consumes all lifetime fuel before root.
    limits=list(asm.DEFAULT_LIMITS);limits[0]=16;limits[11]=16
    q=new(limits=limits);end(q);q.proc('function');end(q);q.proc('finalize');end(q);result['f_zero_fuel']=finish(q)
    limits=list(asm.DEFAULT_LIMITS);limits[13]=1
    q=new(limits=limits);end(q);q.proc('function');end(q);q.proc('finalize');end(q);result['f_preflight']=finish(q)
    # Positive JMP and every BUF PUT width; resize growth must re-zero bytes.
    q=new(rodata=b'\x12\x34\x56\x78')
    clear(q);q.emit('LI',1,imm=4).emit('BUF');clear(q);q.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1)
    for op,val in [(3,0x12),(4,0x3412),(5,0x78563412)]:clear(q);q.emit('LI',1,imm=1).emit('LI',3,imm=val).emit('BUF',imm=op)
    clear(q);q.emit('LI',1,imm=1).emit('LI',2,imm=1).emit('BUF',imm=1);clear(q);q.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1)
    q.emit('JMP',imm='done').emit('TRAP',imm=99).label('done');end(q);q.proc('function');end(q);q.proc('finalize');clear(q);q.emit('FIXUP',imm=1)
    for i,val in enumerate([1,4,1,1,1,1,0,1,0]):q.emit('LI',9,imm=val).emit('LI',10,imm=i*4).emit('STORE',9,10|(2<<16))
    clear(q);q.emit('LI',2,imm=36).emit('EVENT',imm=1)
    for i,val in enumerate([1,0,1,0,4]):q.emit('LI',9,imm=val).emit('LI',10,imm=40+i*4).emit('STORE',9,10|(2<<16))
    clear(q);q.emit('LI',1,imm=40).emit('LI',2,imm=20).emit('EVENT',imm=2);end(q);result['p_buffer_put_resize']=finish(q)
    # Relocation and SYMBOL events, forward references, and full fixup arithmetic.
    descs = asm.words([1,4,1,1,1,1,0,1,0])+b'x'
    p=new(rodata=descs,relocations=[(8,9,4)])
    clear(p);p.emit('LI',1,imm=4).emit('BUF',imm=0)
    clear(p);p.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1)
    clear(p);p.emit('LI',1,imm=1).emit('LABEL',imm=0)
    # A forward fixup patches exactly the sink's expected bytes.
    def store_words(p,base,vals):
        for off,val in enumerate(vals):p.emit('LI',9,imm=val).emit('LI',10,imm=base+off*4).emit('STORE',9,10|(2<<16))
    store_words(p,120,[1,0,4,1,1,0xffffffff,0x7856340e,0,0,0])
    clear(p);p.emit('LI',1,imm=120).emit('LI',2,imm=40).emit('FIXUP')
    clear(p);p.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('LABEL',imm=1)
    end(p);p.proc('function');end(p);p.proc('finalize');clear(p);p.emit('FIXUP',imm=1)
    store_words(p,0,[1,4,1,1,1,1,36,1,0]);clear(p);p.emit('LI',2,imm=36).emit('EVENT',imm=1)
    store_words(p,40,[1,0,1,0,4]);clear(p);p.emit('LI',1,imm=40).emit('LI',2,imm=20).emit('EVENT',imm=2)
    store_words(p,64,[1,0,44,8,4,0xfffffff4]);clear(p);p.emit('LI',1,imm=64).emit('LI',2,imm=24).emit('EVENT',imm=4)
    store_words(p,80,[44,0,0,0,1,0,2,1,36,1,0]);clear(p);p.emit('LI',1,imm=80).emit('LI',2,imm=44).emit('EVENT',imm=3);end(p)
    result['p_fixups_reloc']=finish(p)
    for name,vals in [('overlap',[1,0,4,1,1,0xffffffff,0,0,0,0]),('range',[1,0,1,1,1,0xffffffff,0x7fffffff,0,0,0]),('divisibility',[1,0,4,1,1,0xffffffff,1,1,0,0]),('foreign',[1,0,4,1,2,0xffffffff,0,0,0,0])]:
        q=new();clear(q);q.emit('LI',1,imm=4).emit('BUF',imm=0);clear(q);q.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('BUF',imm=1);clear(q);q.emit('LI',1,imm=1).emit('LABEL',imm=0)
        store_words(q,0,vals);clear(q);q.emit('LI',2,imm=40).emit('FIXUP')
        if name=='overlap':clear(q);q.emit('LI',2,imm=40).emit('FIXUP')
        clear(q);q.emit('LI',1,imm=1).emit('LI',2,imm=4).emit('LABEL',imm=1);end(q);q.proc('function');end(q);q.proc('finalize');clear(q);q.emit('FIXUP',imm=1);end(q);result['f_fix_'+name]=finish(q)
    # Table-driven dynamic event enum/name/reserved/buffer guard failures.
    for name,vals,ro in [
        ('section_type',[1,4,1,3,1,1,0,1,0],b'x'),
        ('section_flags',[1,4,1,1,8,1,0,1,0],b'x'),
        ('section_reserved',[1,4,1,1,1,1,0,1,1],b'x'),
        ('utf8',[1,4,1,1,1,1,0,2,0],b'\xc0\x80'),
    ]:
        q=new(rodata=ro);end(q);q.proc('function');end(q);q.proc('finalize');clear(q);q.emit('FIXUP',imm=1);store_words(q,0,vals);clear(q);q.emit('LI',2,imm=36).emit('EVENT',imm=1);end(q);result['f_event_'+name]=finish(q)
    # Fuel never resets across roots: open+two callbacks leave finalize short.
    limits=list(asm.DEFAULT_LIMITS);limits[0]=1;limits[11]=8
    q=new(limits=limits);end(q);q.proc('function');end(q);q.proc('finalize');end(q);result['f_lifetime_fuel']=finish(q)
    return result

class ProgramVmTests(unittest.TestCase):
    def test_native_and_wasi(self):
        native=os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
        wasi=Path(os.environ.get('WASI_SDK_PATH',r'D:\wasi-sdk-34.0-x86_64-windows'))/'bin/clang.exe'
        runtime=os.environ.get('WASMTIME',shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
        env=os.environ.copy();env['PATH']=os.pathsep.join([str(Path(native).parent),str(Path(sys.executable).parent),str(Path(sys.executable).parent/'Library/bin'),str(wasi.parent),r'D:\miniconda3\Library\bin',env.get('PATH','')])
        with tempfile.TemporaryDirectory(prefix='xh-program-vm-') as tmp:
            tmp=Path(tmp);(tmp/'main.c').write_text(C);(tmp/'nested.c').write_text(NESTED)
            (tmp/'isolation_a').write_bytes(isolation_package(101))
            (tmp/'isolation_b').write_bytes(isolation_package(202))
            names=[]
            for name,data in cases().items():(tmp/name).write_bytes(data);names.append(name)
            for kind,cc in [('native',native),('wasi',str(wasi))]:
                with self.subTest(kind=kind):
                    out=tmp/('vm.wasm' if kind=='wasi' else 'vm.exe')
                    cmd=[cc,'-std=c99','-Wall','-Wextra','-Werror','-I',str(ROOT/'include'),str(tmp/'main.c')]+[str(ROOT/'src/engine'/s) for s in ['program_load.c','program_vm.c','engine_host.c','neutral_ir.c']]+['-o',str(out)]
                    subprocess.run(cmd,check=True,env=env)
                    subprocess.run(([runtime,'--dir=.',str(out)] if kind=='wasi' else [str(out)])+names,check=True,env=env,cwd=tmp)
                    nested_out=tmp/('nested.wasm' if kind=='wasi' else 'nested.exe')
                    nested_cmd=[str(tmp/'nested.c') if item==str(tmp/'main.c') else str(nested_out) if item==str(out) else item for item in cmd]
                    subprocess.run(nested_cmd,check=True,env=env)
                    subprocess.run(([runtime,'--dir=.',str(nested_out)] if kind=='wasi' else [str(nested_out)])+['isolation_a','isolation_b'],check=True,env=env,cwd=tmp)

if __name__=='__main__':unittest.main()
