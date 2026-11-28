/* One architecture-neutral host. Target programs and CPU rules arrive as data. */
#include "xh_engine_program.h"
#include "xh_engine_object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static size_t live,peak;static unsigned calls,failcall;
static void *allocate(void*u,size_t n,size_t a){void*p;(void)u;(void)a;if(++calls==failcall)return NULL;p=malloc(n);if(p){live+=n;if(live>peak)peak=live;}return p;}
static void release(void*u,void*p,size_t n,size_t a){(void)u;(void)a;if(n>live)abort();live-=n;free(p);}
static void diagnostic(void*u,uint32_t c,const char*s){(void)u;fprintf(stderr,"diag %u %s\n",(unsigned)c,s);}
#define I(op,t,x) {XH_ENGINE_IR_##op,XH_ENGINE_IR_##t,x}
#define T XH_ENGINE_IR_I32
static const uint32_t one[]={T},two[]={T,T};
static const XhEngineIrInstruction entry[]={I(LOCAL_GET,I32,0),I(CONST,I32,0),I(BINARY,I32,XH_ENGINE_IR_EQ),I(BRANCH_IF,VOID,2),I(CONST,I32,99),I(RETURN,I32,0),I(CONST,I32,20),I(DIRECT_CALL,I32,2),I(LOCAL_SET,I32,0),I(BRANCH,VOID,3),I(LOCAL_GET,I32,0),I(RETURN,I32,0)};
static const XhEngineIrBlock eb[]={{0,0,4},{1,4,2},{2,6,4},{3,10,2}};
static const XhEngineIrInstruction twice[]={I(LOCAL_GET,I32,0),I(CONST,I32,2),I(BINARY,I32,XH_ENGINE_IR_MUL),I(DIRECT_CALL,I32,3),I(RETURN,I32,0)};
static const XhEngineIrInstruction add[]={I(LOCAL_GET,I32,0),I(CONST,I32,2),I(BINARY,I32,XH_ENGINE_IR_ADD),I(RETURN,I32,0)};
static const XhEngineIrBlock tb={0,0,5},ab={0,0,4};
static const XhEngineIrFunction fs[]={ {1,XH_ENGINE_IR_FUNCTION_EXPORT,T,0,1,one,12,entry,4,eb,NULL},{2,0,T,1,2,two,5,twice,1,&tb,NULL},{3,0,T,1,1,one,4,add,1,&ab,NULL}};
int main(int argc,char**argv){
 static unsigned char wire[262144],output[XH_ENGINE_OBJECT_MAX_OUTPUT];FILE*f;size_t n;int result=1;XhEngineProgram*p=NULL;XhEngineObject*o=NULL;const XhEngineDesc*d;XhEngineConfig cfg={0};XhEngineServices svc={NULL,allocate,release,diagnostic};XhEngineIrFunction selected[3];XhEngineIrModule m={XH_ENGINE_IR_VERSION,0,1,1,3,selected};XhEngineStatus st;
 if(argc<5){fprintf(stderr,"usage: host package cpu full|caller|callee|named-caller|named-callee output [fail-allocation]\n");return 2;}
 if(argc>5)failcall=(unsigned)strtoul(argv[5],NULL,10);
 f=fopen(argv[1],"rb");if(!f)return 2;n=fread(wire,1,sizeof(wire),f);if(fgetc(f)!=EOF){fclose(f);return 2;}fclose(f);
 st=xh_engine_program_load(wire,n,&svc,&p);if(st)goto done;d=xh_engine_program_descriptor(p);
 memcpy(selected,fs,sizeof(selected));if(!strcmp(argv[3],"caller")||!strcmp(argv[3],"named-caller")){selected[2].flags=XH_ENGINE_IR_FUNCTION_IMPORT;selected[2].code_count=selected[2].block_count=0;selected[2].code=NULL;selected[2].blocks=NULL;}else if(!strcmp(argv[3],"callee")||!strcmp(argv[3],"named-callee")){selected[0]=fs[2];selected[0].flags=XH_ENGINE_IR_FUNCTION_EXPORT;m.function_count=1;m.flags=0;m.entry_symbol_id=0;}
 /* TU-local numeric identities differ; external linkage uses the copied IR name. */
 if(!strcmp(argv[3],"named-caller")){selected[0].name="entry";selected[1].name="twice";selected[2].name="increment";}
 else if(!strcmp(argv[3],"named-callee")){selected[0].symbol_id=77;selected[0].name="increment";}
 n=xh_engine_program_object_capacity(p);if(n>sizeof(output))n=sizeof(output);
 st=xh_engine_object_open(&d->format,&svc,output,n,&o);if(st)goto done;
 cfg.struct_size=sizeof(cfg);cfg.api_version=XH_ENGINE_API_VERSION;cfg.target_model=d->model;cfg.cpu_id=argv[2];cfg.output_profile=1;cfg.services=svc;cfg.sink=xh_engine_object_sink(o);
 st=xh_engine_compile(d,&cfg,&m);if(st)goto done;
 n=xh_engine_object_size(o);f=fopen(argv[4],"wb");if(!f)goto done;if(fwrite(output,1,n,f)!=n){fclose(f);goto done;}fclose(f);result=0;
 done:xh_engine_object_close(o);xh_engine_program_release(p);printf("status=%u allocations=%u live=%lu peak=%lu\n",(unsigned)st,calls,(unsigned long)live,(unsigned long)peak);if(live)return 3;return result;
}
