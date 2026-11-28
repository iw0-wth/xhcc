/* Standalone ELF consumer: the sample engine and its RAW descriptor stay intact. */
#include "simple32_engine.h"
#include "xh_engine_object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define REQUIRE(x) do { if (!(x)) { fprintf(stderr,"simple32 ELF check line %d: %s\n",__LINE__,#x); exit(1); } } while (0)
typedef struct { size_t budget,live,peak; unsigned allocs,frees; } Memory;
static void *allocate(void *user,size_t size,size_t alignment) {
 Memory *m=user;void *p;(void)alignment;
 if(size>m->budget-m->live)return NULL;
 p=malloc(size);if(p){m->live+=size;m->allocs++;if(m->live>m->peak)m->peak=m->live;}return p;
}
static void release(void *user,void *p,size_t size,size_t alignment) {
 Memory *m=user;(void)alignment;REQUIRE(p && size<=m->live);m->live-=size;m->frees++;free(p);
}
static void diagnose(void *user,uint32_t code,const char *message) {
 (void)user;fprintf(stderr,"simple32 ELF diagnostic %u: %s\n",(unsigned)code,message);
}
#define I(op,t,x) {XH_ENGINE_IR_##op,XH_ENGINE_IR_##t,x}
#define T XH_ENGINE_IR_I32
static const uint32_t parameter[]={T};
static const XhEngineIrInstruction main_code[]={I(CONST,I32,41),I(DIRECT_CALL,I32,2),I(RETURN,I32,0)};
static const XhEngineIrInstruction bridge_code[]={I(LOCAL_GET,I32,0),I(DIRECT_CALL,I32,3),I(RETURN,I32,0)};
static const XhEngineIrInstruction inc_code[]={I(LOCAL_GET,I32,0),I(CONST,I32,1),I(BINARY,I32,XH_ENGINE_IR_ADD),I(RETURN,I32,0)};
static const XhEngineIrBlock three={0,0,3},four={0,0,4};
static const XhEngineIrFunction caller_functions[]={
 {1,XH_ENGINE_IR_FUNCTION_EXPORT,T,0,0,NULL,3,main_code,1,&three,NULL},
 {2,0,T,1,1,parameter,3,bridge_code,1,&three,NULL},
 {3,XH_ENGINE_IR_FUNCTION_IMPORT,T,1,1,parameter,0,NULL,0,NULL,NULL}};
static const XhEngineIrFunction callee_functions[]={
 {3,XH_ENGINE_IR_FUNCTION_EXPORT,T,1,1,parameter,4,inc_code,1,&four,NULL}};
static const XhEngineIrModule caller={XH_ENGINE_IR_VERSION,0,XH_ENGINE_IR_MODULE_HAS_ENTRY,1,3,caller_functions};
static const XhEngineIrModule callee={XH_ENGINE_IR_VERSION,0,0,0,1,callee_functions};
static void build(const char *path,const char *cpu,const XhEngineIrModule *module) {
 static uint8_t output[XH_ENGINE_OBJECT_MAX_OUTPUT];
 Memory memory={4u*1024u*1024u,0,0,0,0};XhEngineServices services;
 XhEngineDesc local=simple32_engine;XhEngineRelocKind relocation={1,7,4};
 XhEngineObject *object=NULL;XhEngineConfig config;FILE *file;size_t size;
 memset(&services,0,sizeof(services));services.user=&memory;services.alloc=allocate;services.free=release;services.diag=diagnose;
 local.format.kind=XH_ENGINE_FORMAT_ELF32_RELA;
 local.format.relocations=&relocation; /* Prove event kind 1 maps to custom ELF type 7. */
 REQUIRE(local.format.machine==0xff00 && local.format.flags==0);
 REQUIRE(xh_engine_object_open(&local.format,&services,output,sizeof(output),&object)==XH_ENGINE_OK);
 memset(&config,0,sizeof(config));config.struct_size=sizeof(config);config.api_version=XH_ENGINE_API_VERSION;
 config.target_model=local.model;config.cpu_id=cpu;config.output_profile=XH_ENGINE_OUTPUT_OBJECT;
 config.services=services;config.sink=xh_engine_object_sink(object);
 {XhEngineStatus status=xh_engine_compile(&local,&config,module);
  if(status!=XH_ENGINE_OK){XhEngineIrError error;XhEngineIrStatus ir=xh_engine_ir_validate(module,&error);
   fprintf(stderr,"compile=%u IR=%u function=%u block=%u instruction=%u live=%lu peak=%lu\n",
    (unsigned)status,(unsigned)ir,(unsigned)error.function,(unsigned)error.block,(unsigned)error.instruction,
    (unsigned long)memory.live,(unsigned long)memory.peak);}
  REQUIRE(status==XH_ENGINE_OK);
 }
 size=xh_engine_object_size(object);REQUIRE(size>0 && size<=sizeof(output));
 file=fopen(path,"wb");REQUIRE(file);REQUIRE(fwrite(output,1,size,file)==size);REQUIRE(fclose(file)==0);
 xh_engine_object_close(object);REQUIRE(memory.live==0 && memory.allocs==memory.frees && memory.allocs>=2);
 REQUIRE(simple32_engine.format.kind==XH_ENGINE_FORMAT_RAW && simple32_engine.format.relocations[0].object_type==1);
 printf("%s: %lu bytes, allocations=%u frees=%u peak=%lu\n",path,(unsigned long)size,memory.allocs,memory.frees,(unsigned long)memory.peak);
}
int main(int argc,char **argv) {
 XhEngineIrFunction named_functions[3],named_definition=callee_functions[0];
 XhEngineIrModule named_caller=caller,named_callee=callee;
 REQUIRE(argc==5 || argc==9);
 build(argv[1],"simple32-base",&caller);build(argv[2],"simple32-base",&callee);
 build(argv[3],"simple32-fast",&caller);build(argv[4],"simple32-fast",&callee);
 if(argc==9){
  memcpy(named_functions,caller_functions,sizeof(named_functions));
  named_functions[0].name="entry";named_functions[1].name="bridge";named_functions[2].name="increment";
  named_definition.symbol_id=77;named_definition.name="increment";
  named_caller.functions=named_functions;named_callee.functions=&named_definition;
  build(argv[5],"simple32-base",&named_caller);build(argv[6],"simple32-base",&named_callee);
  build(argv[7],"simple32-fast",&named_caller);build(argv[8],"simple32-fast",&named_callee);
 }
 return 0;
}
