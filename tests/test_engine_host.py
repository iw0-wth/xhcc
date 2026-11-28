"""Compile only the independent engine SDK and a real separately compiled child.
Run native and WASI lifecycle/transaction fault injection, without legacy headers.
"""
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
CHILD = r'''
#include "xh_engine.h"
extern int mode;
extern void trace(char);
extern int nested_run(void);
static int open_child(const XhEngineDesc *d,const XhEngineConfig *c, void **ctx) {
    trace('O');
    if(d->implementation && *(const int*)d->implementation != mode)return -1;
    if(mode!=2)*ctx=(void*)c;
    if(mode==1||mode==2)return -1;
    return 0;
}
static int function_child(void *ctx,const XhEngineIrModule *m,const XhEngineIrFunction *f) {
    const XhEngineConfig *cfg=(const XhEngineConfig*)ctx;
    XhEngineEvent e={0}; static const uint8_t bytes[8]={1,2,3,4};
    (void)ctx;(void)m;(void)f;trace('F');
    if(mode==3)return -1;
    if(mode==34 && nested_run()!=0)return -1;
    e.kind=XH_ENGINE_SECTION;e.as.section.id=91;e.as.section.size=mode==20?0:8;
    e.as.section.alignment=mode==10?3:4;e.as.section.name=".new-isa";
    e.as.section.type=mode==21?99:((mode==22||mode==31)?XH_ENGINE_SECTION_NOBITS:XH_ENGINE_SECTION_PROGBITS);
    e.as.section.flags=mode==23?8:7; /* WAX is legal */
    if(mode==24)e.as.section.alignment=131072;
    cfg->sink.emit(cfg->sink.user,&e);
    if(mode==11)cfg->sink.emit(cfg->sink.user,&e); /* duplicate section */
    if(mode==20||mode==31)return 0; /* empty or NOBITS section is valid */
    e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=mode==14?92:91;e.as.bytes.offset=mode==8?7:0;
    e.as.bytes.size=4;e.as.bytes.data=bytes;cfg->sink.emit(cfg->sink.user,&e);
    if(mode==18)cfg->sink.emit(cfg->sink.user,&e); /* aggregate byte budget */
    if(mode==18)cfg->sink.emit(cfg->sink.user,&e);
    e.kind=XH_ENGINE_RELOC;e.as.reloc.section_id=91;e.as.reloc.offset=mode==15?7:0;
    e.as.reloc.width=mode==12?3:4;e.as.reloc.symbol_id=44;
    e.as.reloc.kind=mode==13?0:(mode==25?988:987);e.as.reloc.addend=-12;
    if(mode==26)e.as.reloc.width=2;
    cfg->sink.emit(cfg->sink.user,&e);
    if(mode!=9){e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=44;e.as.symbol.section_id=0;
      e.as.symbol.offset=0;e.as.symbol.size=0;e.as.symbol.name="external";
      e.as.symbol.binding=mode==27?XH_ENGINE_BIND_LOCAL:XH_ENGINE_BIND_GLOBAL;
      e.as.symbol.visibility=mode==28?2:XH_ENGINE_VIS_HIDDEN;
      e.as.symbol.type=mode==29?3:XH_ENGINE_SYMBOL_FUNC;
      if(mode==30)e.as.symbol.binding=3;
      if(mode>=32){e.as.symbol.section_id=91;e.as.symbol.offset=0;e.as.symbol.size=4;
        e.as.symbol.binding=mode==32?XH_ENGINE_BIND_LOCAL:XH_ENGINE_BIND_WEAK;
        e.as.symbol.visibility=XH_ENGINE_VIS_DEFAULT;e.as.symbol.type=XH_ENGINE_SYMBOL_OBJECT;}
      if(mode==16)e.as.symbol.offset=1;
      cfg->sink.emit(cfg->sink.user,&e);
      if(mode==17)cfg->sink.emit(cfg->sink.user,&e);
      if(mode==19||mode==32){e.as.symbol.id=45;cfg->sink.emit(cfg->sink.user,&e);}}
    return 0; /* deliberately ignore sink error to test sticky guard */
}
static int finalize_child(void *ctx){(void)ctx;trace('Z');return mode==4?-1:0;}
static void close_child(void *ctx,int success){XhEngineEvent e={0};
    const XhEngineConfig *cfg=(const XhEngineConfig*)ctx;
    trace(success?'Y':'N');
    /* cleanup emission must never reach the underlying sink. */
    cfg->sink.emit(cfg->sink.user,&e);
}
static const XhEngineCpu cpus[]={{"synthetic-cpu",{8,4,32,4,1,8}},
 {"second-cpu",{8,4,32,4,1,8}}};
static const XhEngineRelocKind relocations[]={{987,17,4}};
const XhEngineDesc external_engine={sizeof(XhEngineDesc),XH_ENGINE_API_VERSION,0x1234,
 "new-third-party-isa",XH_ENGINE_IR_VERSION,{8,4,32,4,1,8},
 0x3fe,0x3e,7,XH_ENGINE_CAP_IMPORT|XH_ENGINE_CAP_EXPORT|XH_ENGINE_CAP_ENTRY,
 XH_ENGINE_BIT(XH_ENGINE_OUTPUT_OBJECT),NULL,cpus,2,
 {XH_ENGINE_FORMAT_ELF32_RELA,32,1,0xff00,0,relocations,1},
 open_child,function_child,finalize_child,close_child,NULL};
'''
HARNESS = r'''
#include "xh_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern const XhEngineDesc external_engine;
int mode;
static char logbuf[100];static unsigned logn,events,published,aborts;
void trace(char c){logbuf[logn++]=c;logbuf[logn]=0;}
static unsigned allocations,preflight_calls;
static void *allocate(void*u,size_t s,size_t a){(void)u;(void)a;allocations++;return malloc(s);}
static void release(void*u,void*p,size_t s,size_t a){(void)u;(void)s;(void)a;free(p);}
static void diag(void*u,uint32_t c,const char*m){(void)u;(void)c;(void)m;}
static int begin(void*u){(void)u;trace('B');return mode==5?-1:0;}
static int emit(void*u,const XhEngineEvent*e){(void)u;(void)e;events++;return mode==7?1:0;}
static int commit(void*u){(void)u;trace('C');if(mode==6)return -1;published=events;return 0;}
static void abort_sink(void*u){(void)u;trace('A');aborts++;events=0;}
static const XhEngineConfig *nested_config;
static const XhEngineIrModule *nested_module;
int nested_run(void){
 XhEngineDesc child=external_engine;int program=20,saved=mode;XhEngineStatus st;
 child.implementation=&program;mode=20;
 st=xh_engine_compile(&child,nested_config,nested_module);mode=saved;
 return st==XH_ENGINE_OK?0:-1;
}
static const XhEngineDesc *preflight_desc;
static const XhEngineConfig *preflight_config;
static const XhEngineIrModule *preflight_module;
static XhEngineStatus preflight_status;
static int preflight_nested;
static XhEngineStatus preflight_child(const XhEngineDesc *d,const XhEngineConfig *c,
                                     const XhEngineIrModule *m){
 preflight_calls++;trace('P');
 if(d!=preflight_desc || c!=preflight_config || m!=preflight_module ||
    !d->implementation || *(const int*)d->implementation!=mode ||
    !c->sink.begin || !c->sink.commit || !c->sink.abort)return XH_ENGINE_INVALID;
 if(preflight_nested && nested_run()!=0)return XH_ENGINE_FAILED;
 return preflight_status;
}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"line %d: %s [%s]\n",__LINE__,#x,logbuf);return 1;}}while(0)
static void reset(int m){mode=m;logn=events=published=aborts=allocations=preflight_calls=0;logbuf[0]=0;}
int main(void){
 XhEngineIrInstruction code[]={{XH_ENGINE_IR_CONST,XH_ENGINE_IR_I32,42},{XH_ENGINE_IR_RETURN,XH_ENGINE_IR_I32,0}};
 XhEngineIrBlock block={0,0,2};
 XhEngineIrFunction f={1,0,XH_ENGINE_IR_I32,0,0,NULL,2,code,1,&block,NULL};
 XhEngineIrModule module={XH_ENGINE_IR_VERSION,0,0,0,1,&f};
 XhEngineConfig c={0};XhEngineDesc d;XhEngineRegistry reg;
 const XhEngineDesc*storage[16];int m,program0=0,program20=20;char longname[66];
 XhEngineCpu cpu[2];XhEngineRelocKind reloc[2];XhEngineDesc a,b;
 const char *expect[]={"BOFZCY","BONA","BOA","BOFNA","BOFZNA","BA","BOFZCNA","BOFNA","BOFNA","BOFZNA"};
 c.struct_size=sizeof(c);c.api_version=XH_ENGINE_API_VERSION;c.target_model=external_engine.model;
 c.cpu_id="synthetic-cpu";c.output_profile=XH_ENGINE_OUTPUT_OBJECT;
 c.services.alloc=allocate;c.services.free=release;c.services.diag=diag;
 c.sink.begin=begin;c.sink.emit=emit;c.sink.commit=commit;c.sink.abort=abort_sink;
 CHECK(xh_engine_registry_init(&reg,storage,17)==XH_ENGINE_INVALID);
 CHECK(xh_engine_registry_init(&reg,storage,16)==XH_ENGINE_OK);
 CHECK(xh_engine_register(&reg,&external_engine)==XH_ENGINE_OK);
 CHECK(storage[0]==&external_engine);
 CHECK(xh_engine_find_id(&reg,0x1234)==&external_engine);
 CHECK(xh_engine_find_name(&reg,"new-third-party-isa")==&external_engine);
 d=external_engine;d.engine_id++;CHECK(xh_engine_register(&reg,&d)==XH_ENGINE_DUPLICATE);
 d=external_engine;d.name="other";CHECK(xh_engine_register(&reg,&d)==XH_ENGINE_DUPLICATE);
 d=external_engine;d.api_version++;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 d=external_engine;d.struct_size--;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 d=external_engine;d.close=NULL;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 d=external_engine;d.model.stack_alignment=3;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 d=external_engine;d.opcode_mask|=0x80000000u;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_OK);
 memset(longname,'x',65);longname[65]=0;d=external_engine;d.name=longname;
 CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);longname[64]=0;
 CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_OK);
 CHECK(xh_engine_registry_init(&reg,storage,1)==XH_ENGINE_OK);
 CHECK(xh_engine_register(&reg,&external_engine)==XH_ENGINE_OK);
 d=external_engine;d.engine_id=8;d.name="other";
 CHECK(xh_engine_register(&reg,&d)==XH_ENGINE_LIMIT);
 reset(0);d=external_engine;d.opcode_mask&=~XH_ENGINE_BIT(XH_ENGINE_IR_CONST);
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn);
 reset(0);d=external_engine;d.type_mask=1;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn);
 reset(0);module.required_features=1;
 CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn);module.required_features=0;
 reset(0);code[1].type=XH_ENGINE_IR_U32;
 CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_INVALID);CHECK(!logn);code[1].type=XH_ENGINE_IR_I32;
 for(m=0;m<10;m++){
  XhEngineStatus st;reset(m);st=xh_engine_compile(&external_engine,&c,&module);
  CHECK(st==(m==0?XH_ENGINE_OK:(m>=5?XH_ENGINE_SINK_FAILED:XH_ENGINE_FAILED)));
  CHECK(!strcmp(logbuf,expect[m]));CHECK(aborts==(m!=0));CHECK(published==(m==0?4:0));
 }
 reset(0);c.limits.bytes=3;CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_SINK_FAILED);
 CHECK(!strcmp(logbuf,"BOFNA"));c.limits.bytes=0;
 for(m=10;m<=19;m++){
  reset(m);if(m==18)c.limits.bytes=8;if(m==19)c.limits.symbols=1;
  CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_SINK_FAILED);
  CHECK(!strcmp(logbuf,"BOFNA"));CHECK(aborts==1&&!published);
  c.limits.bytes=c.limits.symbols=0;
 }
 reset(20);CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_OK);
 CHECK(!strcmp(logbuf,"BOFZCY"));CHECK(published==1);
 reset(0);c.limits.sections=33;CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_LIMIT);CHECK(!logn);
 c.limits.sections=0;
 for(m=21;m<=30;m++){
  reset(m);CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_SINK_FAILED);
  CHECK(!strcmp(logbuf,"BOFNA"));CHECK(aborts==1&&!published);
 }
 for(m=31;m<=33;m++){
  reset(m);CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_OK);
  CHECK(!strcmp(logbuf,"BOFZCY"));CHECK(!aborts);
 }
 reset(0);c.cpu_id="missing";CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn);
 c.cpu_id="second-cpu";CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_OK);c.cpu_id="synthetic-cpu";
 for(m=1;m<=2;m++){
  reset(0);c.api_version=(uint32_t)m;
  CHECK(xh_engine_compile(&external_engine,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn&&!allocations);
  c.api_version=XH_ENGINE_API_VERSION;d=external_engine;d.api_version=(uint32_t)m;
  CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
  CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn&&!allocations);
 }
 d=external_engine;d.cpu_count=9;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 d=external_engine;d.cpus=NULL;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 cpu[0]=external_engine.cpus[0];cpu[1]=cpu[0];d=external_engine;d.cpus=cpu;
 CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_DUPLICATE);
 cpu[1]=external_engine.cpus[1];cpu[1].model.stack_alignment=16;
 CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 d=external_engine;d.format.kind=2;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn);
 d=external_engine;d.format.machine=0;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 d=external_engine;d.format.machine=40;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_OK);
 d=external_engine;d.format.flags=0xffffffffu;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_OK);
 d=external_engine;d.format.object_class=64;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 d=external_engine;d.format.endian=2;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_UNSUPPORTED);
 d=external_engine;d.format.relocation_count=33;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 reloc[0]=external_engine.format.relocations[0];reloc[1]=reloc[0];d=external_engine;d.format.relocations=reloc;d.format.relocation_count=2;
 CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_DUPLICATE);
 d.format.relocation_count=1;reloc[0].width=3;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 reloc[0].width=4;reloc[0].object_type=256;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_INVALID);
 d.format.kind=XH_ENGINE_FORMAT_RAW;CHECK(xh_engine_desc_validate(&d)==XH_ENGINE_OK);
 reset(0);CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_OK);
 a=external_engine;b=external_engine;a.implementation=&program0;b.implementation=&program20;
 reset(0);CHECK(xh_engine_compile(&a,&c,&module)==XH_ENGINE_OK);
 reset(20);CHECK(xh_engine_compile(&b,&c,&module)==XH_ENGINE_OK);
 reset(0);CHECK(xh_engine_compile(&a,&c,&module)==XH_ENGINE_OK);
 nested_config=&c;nested_module=&module;
 a=external_engine; /* NULL implementation native outer, private non-NULL inner. */
 reset(34);CHECK(xh_engine_compile(&a,&c,&module)==XH_ENGINE_OK);
 CHECK(!strcmp(logbuf,"BOFBOFZCYZCY"));CHECK(!aborts);
 d=external_engine;d.preflight=preflight_child;d.implementation=&program0;
 preflight_desc=&d;preflight_config=&c;preflight_module=&module;
 for(m=1;m<=6;m++){
  reset(0);preflight_status=(XhEngineStatus)m;
  CHECK(xh_engine_compile(&d,&c,&module)==preflight_status);
  CHECK(!strcmp(logbuf,"P")&&preflight_calls==1&&!allocations&&!events&&!published&&!aborts);
 }
 reset(0);preflight_status=(XhEngineStatus)99;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_FAILED);
 CHECK(!strcmp(logbuf,"P")&&preflight_calls==1&&!allocations&&!events&&!published&&!aborts);
 reset(0);preflight_status=(XhEngineStatus)-1;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_FAILED);
 CHECK(!strcmp(logbuf,"P")&&preflight_calls==1&&!allocations&&!aborts);
 reset(0);preflight_status=XH_ENGINE_OK;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_OK);
 CHECK(!strcmp(logbuf,"PBOFZCY")&&preflight_calls==1&&!allocations&&published==4&&!aborts);
 reset(0);preflight_nested=1;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_OK);
 CHECK(!strcmp(logbuf,"PBOFZCYBOFZCY")&&preflight_calls==1&&!allocations&&!aborts);preflight_nested=0;
 reset(0);c.cpu_id="missing";
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn&&!preflight_calls);c.cpu_id="synthetic-cpu";
 reset(0);d.opcode_mask&=~XH_ENGINE_BIT(XH_ENGINE_IR_CONST);
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn&&!preflight_calls);
 d.opcode_mask=external_engine.opcode_mask;
 reset(0);d.api_version=2;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_UNSUPPORTED);CHECK(!logn&&!preflight_calls);d.api_version=XH_ENGINE_API_VERSION;
 reset(0);c.struct_size--;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_INVALID);CHECK(!logn&&!preflight_calls);c.struct_size=sizeof(c);
 reset(0);c.limits.sections=XH_ENGINE_MAX_SECTIONS+1;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_LIMIT);CHECK(!logn&&!preflight_calls);c.limits.sections=0;
 reset(0);code[1].type=XH_ENGINE_IR_U32;
 CHECK(xh_engine_compile(&d,&c,&module)==XH_ENGINE_INVALID);CHECK(!logn&&!preflight_calls);code[1].type=XH_ENGINE_IR_I32;
 puts("engine-host v3 lifecycle/registry/preflight/sticky/transaction/CPU/format/binding OK");return 0;
}
'''


class EngineHostTests(unittest.TestCase):
    def test_native_and_wasi(self):
        native = os.environ.get("CC") or shutil.which("gcc") or r"D:\msys64\ucrt64\bin\gcc.exe"
        wasi = Path(os.environ.get("WASI_SDK_PATH", r"D:\wasi-sdk-34.0-x86_64-windows")) / "bin/clang.exe"
        runtime = os.environ.get("WASMTIME", shutil.which("wasmtime") or r"C:\Program Files\Wasmtime\bin\wasmtime.exe")
        env = os.environ.copy()
        env["PATH"] = os.pathsep.join((str(Path(native).parent), str(Path(sys.executable).parent),
                                      str(Path(sys.executable).parent / "Library/bin"), env.get("PATH", "")))
        with tempfile.TemporaryDirectory(prefix="xh-engine-host-") as tmp:
            tmp = Path(tmp)
            (tmp / "child.c").write_text(CHILD)
            (tmp / "main.c").write_text(HARNESS)
            for kind, compiler in (("native", native), ("wasi", str(wasi))):
                with self.subTest(kind=kind):
                    if not Path(compiler).exists() and not shutil.which(compiler):
                        self.fail(f"required {kind} compiler missing: {compiler}")
                    out = tmp / ("host.wasm" if kind == "wasi" else "host.exe")
                    command = [compiler, "-std=c99", "-Wall", "-Wextra", "-Werror", "-I", str(ROOT / "include"),
                               str(tmp / "child.c"), str(tmp / "main.c"), str(ROOT / "src/engine/engine_host.c"),
                               str(ROOT / "src/engine/neutral_ir.c"), "-o", str(out)]
                    subprocess.run(command, check=True, env=env)
                    subprocess.run([runtime, str(out)] if kind == "wasi" else [str(out)], check=True, env=env)

if __name__ == "__main__":
    unittest.main()
