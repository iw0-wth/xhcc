/* Standalone consumer of the frozen SDK; no compiler-private headers. */
#include "simple32_engine.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define REQUIRE(x) do { if(!(x)){fprintf(stderr,"simple32 check failed line %d: %s\n",__LINE__,#x);exit(1);} } while(0)
typedef struct {uint32_t id,offset,size,defined,binding,visibility,type,origin;char name[65];} Sym;
typedef struct {uint32_t offset,id;} Rel;
typedef struct {
 uint8_t text[65536];uint32_t size,ns,nr,committed,begins,aborts,fail_emit;
 Sym syms[128];Rel rels[256];
} Object;
typedef struct {uint32_t attempts,allocs,frees,live,budget;size_t bytes;} Memory;
static void *allocate(void *u,size_t n,size_t align){Memory *m=u;void *p;(void)align;m->attempts++;
 if(n>m->budget)return NULL;
 p=malloc(n);if(p){m->allocs++;m->live++;m->bytes=n;}return p;}
static void release(void *u,void *p,size_t n,size_t align){Memory *m=u;(void)align;
 REQUIRE(m->live==1 && n==m->bytes);m->frees++;m->live--;free(p);}
static void diag(void *u,uint32_t code,const char *message){(void)u;(void)code;(void)message;}
static int begin(void *u){Object *o=u;o->begins++;return 0;}
static int emit(void *u,const XhEngineEvent *e){Object *o=u;Sym *s;Rel *r;
 if(o->fail_emit)return -1;

 switch(e->kind){
 case XH_ENGINE_SECTION:REQUIRE(e->as.section.id==1 && !strcmp(e->as.section.name,".text"));
  REQUIRE(e->as.section.type==XH_ENGINE_SECTION_PROGBITS);
  REQUIRE(e->as.section.flags==(XH_ENGINE_SECTION_ALLOC|XH_ENGINE_SECTION_EXEC));
  REQUIRE(e->as.section.size<=sizeof(o->text));o->size=e->as.section.size;break;
 case XH_ENGINE_BYTES:REQUIRE(e->as.bytes.offset+e->as.bytes.size<=o->size);
  memcpy(o->text+e->as.bytes.offset,e->as.bytes.data,e->as.bytes.size);break;
 case XH_ENGINE_SYMBOL:REQUIRE(o->ns<128);s=&o->syms[o->ns++];s->id=e->as.symbol.id;
  s->offset=e->as.symbol.offset;s->size=e->as.symbol.size;s->defined=e->as.symbol.section_id!=0;
  s->binding=e->as.symbol.binding;s->visibility=e->as.symbol.visibility;s->type=e->as.symbol.type;s->origin=0;
  REQUIRE(s->visibility==XH_ENGINE_VIS_DEFAULT && s->type==XH_ENGINE_SYMBOL_FUNC);
  strcpy(s->name,e->as.symbol.name);break;
 case XH_ENGINE_RELOC:REQUIRE(e->as.reloc.kind==1 && e->as.reloc.width==4 && !e->as.reloc.addend);
  REQUIRE(o->nr<256);r=&o->rels[o->nr++];r->offset=e->as.reloc.offset;r->id=e->as.reloc.symbol_id;break;
 default:return -1;

 }return 0;
}
static int commit(void *u){((Object*)u)->committed=1;return 0;}
static void abort_object(void *u){Object *o=u;o->aborts++;o->size=o->ns=o->nr=o->committed=0;}
static XhEngineStatus build(Object *o,Memory *mem,const char *cpu,const XhEngineIrModule *m){
 XhEngineConfig c;memset(&c,0,sizeof(c));c.struct_size=sizeof(c);c.api_version=XH_ENGINE_API_VERSION;
 c.target_model=simple32_engine.model;c.cpu_id=cpu;c.output_profile=XH_ENGINE_OUTPUT_OBJECT;
 c.services.user=mem;c.services.alloc=allocate;c.services.free=release;c.services.diag=diag;
 c.sink.user=o;c.sink.begin=begin;c.sink.emit=emit;c.sink.commit=commit;c.sink.abort=abort_object;
 {XhEngineStatus status=xh_engine_compile(&simple32_engine,&c,m);
  if(status!=XH_ENGINE_OK && !o->fail_emit && mem->budget>1 && strcmp(cpu,"unknown-cpu")){
   XhEngineIrError error;fprintf(stderr,"compile status %u IR status %u",(unsigned)status,(unsigned)xh_engine_ir_validate(m,&error));
   fprintf(stderr," function %u block %u instruction %u\n",(unsigned)error.function,(unsigned)error.block,(unsigned)error.instruction);
  }
  return status;
 }
}
static uint32_t get32(const uint8_t *p){return (uint32_t)p[0]|((uint32_t)p[1]<<8)|((uint32_t)p[2]<<16)|((uint32_t)p[3]<<24);}
static void put32(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);}
typedef struct {uint8_t text[131072];uint32_t size,ns;Sym syms[256];} Image;
/* This bounded static RAW demonstration publishes only a completely linked image.
 * IDs and LOCAL definitions belong to one object; GLOBAL/WEAK names span objects.
 * Visibility is preserved; hidden globals still participate in this static link. */
static int link_raw(Image *im,Object **objects,uint32_t count){
 Image staged;Image *work=&staged;uint32_t bases[8],i,j,k,t;
 memset(work,0,sizeof(*work));if(count>8)return -1;
 for(i=0;i<count;i++){Object *o=objects[i];
  if(!o->committed || work->size+o->size>sizeof(work->text))return -1;
  bases[i]=work->size;memcpy(work->text+work->size,o->text,o->size);work->size+=o->size;
  for(j=0;j<o->ns;j++)if(o->syms[j].defined){Sym *s;
   if(work->ns==256)return -1;
   if(o->syms[j].binding==XH_ENGINE_BIND_GLOBAL){
    for(k=0;k<work->ns;k++)if(work->syms[k].binding==XH_ENGINE_BIND_GLOBAL &&
       !strcmp(work->syms[k].name,o->syms[j].name))return -1;
   }
   s=&work->syms[work->ns++];*s=o->syms[j];s->offset+=bases[i];s->origin=i;
  }
 }
 for(i=0;i<count;i++){Object *o=objects[i];for(j=0;j<o->nr;j++){
  Rel *r=&o->rels[j];const Sym *ref,*definition=NULL;
  if(r->offset>o->size || o->size-r->offset<4 || get32(o->text+r->offset)!=0)return -1;
  for(k=0;k<o->ns && o->syms[k].id!=r->id;k++){}if(k==o->ns)return -1;
  ref=&o->syms[k];
  if(ref->binding==XH_ENGINE_BIND_LOCAL){
   if(!ref->defined)return -1;
   for(t=0;t<work->ns;t++)if(work->syms[t].origin==i && work->syms[t].id==ref->id){definition=&work->syms[t];break;}
  }else{
   for(t=0;t<work->ns;t++){const Sym *s=&work->syms[t];
    if(s->binding==XH_ENGINE_BIND_LOCAL || strcmp(s->name,ref->name))continue;
    if(!definition || s->binding==XH_ENGINE_BIND_GLOBAL)definition=s;
    if(s->binding==XH_ENGINE_BIND_GLOBAL)break;
   }
  }
  if(!definition){
   /* Undefined weak references have the conventional zero value. */
   if(ref->binding!=XH_ENGINE_BIND_WEAK)return -1;
  }else put32(work->text+bases[i]+r->offset,definition->offset);
 }}
 *im=*work;return 0;
}
static const Sym *at(const Image *im,uint32_t address){uint32_t i;for(i=0;i<im->ns;i++)if(im->syms[i].offset==address)return &im->syms[i];return NULL;}
static uint32_t address(const Image *im,const char *name){uint32_t i;for(i=0;i<im->ns;i++)if(!strcmp(im->syms[i].name,name))return im->syms[i].offset;REQUIRE(0);return 0;}
/* Explicit bounded frames avoid unbounded C recursion. Decode only inside function extents. */
typedef struct {uint32_t start,end,pc,sp,locals[32],stack[256],ret;uint8_t types[32],boundary[2048];} Frame;
static int decode_boundaries(Frame *f,const Image *im,int fast){
 uint32_t pc=f->pc,n; if(f->end-f->start>sizeof(f->boundary))return -1;
 while(pc<f->end){uint8_t op=im->text[pc];f->boundary[pc-f->start]=1;
  switch(op){
  case S32_CONST_BASE:if(fast)return -1;n=8;break;
  case S32_CONST_FAST:if(!fast)return -1;n=5;break;
  case S32_GET:case S32_SET:n=2;break;
  case S32_BRANCH:case S32_BRANCH_IF:case S32_CALL:n=5;break;
  case S32_ADD:case S32_SUB:case S32_MUL:case S32_EQ:case S32_LT_I:case S32_LT_U:
  case S32_DROP:case S32_RETURN:n=1;break;
  default:return -1;
  }
  if(n>f->end-pc)return -1;
  pc+=n;
 }
 return 0;
}
static int run(const Image *im,uint32_t entry,int fast,uint32_t *result){
 Frame frames[64];uint32_t depth=0,fuel=100000,target=entry,args[8],argc=0;int entering=1;
 memset(frames,0,sizeof(frames));
 while(fuel--){Frame *f=&frames[depth];uint8_t op;uint32_t a,b,v=0,n=0;
  if(entering){const Sym *s=at(im,target);uint32_t p,l,i;
   if(!s || s->size<4 || s->offset>im->size || s->size>im->size-s->offset)return -1;

   memset(f,0,sizeof(*f));f->start=s->offset;f->end=s->offset+s->size;f->pc=s->offset;
   if(im->text[f->pc++]!=0xa3)return -1;

   p=im->text[f->pc++];l=im->text[f->pc++];f->ret=im->text[f->pc++];
   if(p!=argc || p>8 || l<p || l>32 || l>f->end-f->pc || f->ret>2)return -1;

   for(i=0;i<l;i++){f->types[i]=im->text[f->pc++];if(f->types[i]<1 || f->types[i]>2)return -1;
}
   for(i=0;i<p;i++)f->locals[i]=args[i];
   if(decode_boundaries(f,im,fast))return -1;
   entering=0;
  }
  if(f->pc>=f->end)return -1;
op=im->text[f->pc++];
  if(op==S32_CONST_BASE || op==S32_CONST_FAST){
   n=op==S32_CONST_BASE?7:4;if((op==S32_CONST_FAST)!=fast || n>f->end-f->pc)return -1;

   if(op==S32_CONST_BASE){if(im->text[f->pc]!=4 || im->text[f->pc+1] || im->text[f->pc+2])return -1;
v=get32(im->text+f->pc+3);}else v=get32(im->text+f->pc);
   f->pc+=n;goto push;

  }
  switch(op){
  case S32_GET:case S32_SET:
   if(f->pc==f->end)return -1;
n=im->text[f->pc++];
   if(n>=32 || !f->types[n])return -1;

   if(op==S32_GET){v=f->locals[n];goto push;
}
   if(!f->sp)return -1;
f->locals[n]=f->stack[--f->sp];break;
  case S32_ADD:case S32_SUB:case S32_MUL:case S32_EQ:case S32_LT_I:case S32_LT_U:
   if(f->sp<2)return -1;
b=f->stack[--f->sp];a=f->stack[--f->sp];
   if(op==S32_ADD)v=a+b;else if(op==S32_SUB)v=a-b;else if(op==S32_MUL)v=a*b;
   else if(op==S32_EQ)v=a==b;else if(op==S32_LT_U)v=a<b;
   else v=(a^UINT32_C(0x80000000))<(b^UINT32_C(0x80000000));
   goto push;

  case S32_DROP:if(!f->sp)return -1;
f->sp--;break;
  case S32_BRANCH:case S32_BRANCH_IF:
   if(f->end-f->pc<4)return -1;
n=get32(im->text+f->pc);f->pc+=4;
   if(op==S32_BRANCH_IF){if(!f->sp)return -1;
v=f->stack[--f->sp];}else v=1;
   if(f->sp || n>=f->end-f->start || !f->boundary[n])return -1;
if(v)f->pc=f->start+n;
   break;
  case S32_CALL:{const Sym *s;uint32_t i,p;
   if(f->end-f->pc<4 || depth==63)return -1;
target=get32(im->text+f->pc);f->pc+=4;
   s=at(im,target);if(!s || s->size<4 || target+4>im->size)return -1;

   p=im->text[target+1];if(p>8 || f->sp<p)return -1;

   for(i=0;i<p;i++)args[i]=f->stack[f->sp-p+i];
   f->sp-=p;argc=p;depth++;entering=1;break;
  }
  case S32_RETURN:
   if(f->sp!=(f->ret?1u:0u))return -1;
v=f->ret?f->stack[0]:0;n=f->ret;
   if(!depth){*result=v;return 0;}depth--;f=&frames[depth];if(n)goto push;
break;
  default:return -1;

  }continue;
 push:if(f->sp==256)return -1;
f->stack[f->sp++]=v;
 }
 return -1;
 /* fuel exhausted */
}
#define I(op,t,x) {XH_ENGINE_IR_##op,XH_ENGINE_IR_##t,x}
#define T XH_ENGINE_IR_I32
#define U XH_ENGINE_IR_U32
static const uint32_t one_local[]={T},two_locals[]={T,T};
static const XhEngineIrInstruction entry_code[]={
 I(LOCAL_GET,I32,0),I(CONST,I32,0),I(BINARY,I32,XH_ENGINE_IR_EQ),I(BRANCH_IF,VOID,2),
 I(CONST,I32,99),I(RETURN,I32,0),
 I(CONST,I32,20),I(DIRECT_CALL,I32,2),I(LOCAL_SET,I32,0),I(BRANCH,VOID,3),
 I(LOCAL_GET,I32,0),I(RETURN,I32,0)};
static const XhEngineIrBlock entry_blocks[]={{0,0,4},{1,4,2},{2,6,4},{3,10,2}};
static const XhEngineIrInstruction twice_code[]={I(LOCAL_GET,I32,0),I(CONST,I32,2),I(BINARY,I32,XH_ENGINE_IR_MUL),I(DIRECT_CALL,I32,3),I(RETURN,I32,0)};
static const XhEngineIrBlock twice_block={0,0,5};
static const XhEngineIrInstruction add_code[]={I(LOCAL_GET,I32,0),I(CONST,I32,2),I(BINARY,I32,XH_ENGINE_IR_ADD),I(RETURN,I32,0)};
static const XhEngineIrBlock add_block={0,0,4};
static const XhEngineIrFunction functions[]={
 {1,XH_ENGINE_IR_FUNCTION_EXPORT,T,0,1,one_local,12,entry_code,4,entry_blocks,NULL},
 {2,0,T,1,2,two_locals,5,twice_code,1,&twice_block,NULL},
 {3,0,T,1,1,one_local,4,add_code,1,&add_block,NULL}};
static const XhEngineIrModule module={XH_ENGINE_IR_VERSION,0,XH_ENGINE_IR_MODULE_HAS_ENTRY,1,3,functions};
static void scalar_cases(const char *cpu,int fast){
 /* Both signed/unsigned LT boundaries, modulo arithmetic, SUB and DROP. */
 static const struct {uint32_t type,a,b,op,result;} cases[]={
 {T,0x80000000u,1,XH_ENGINE_IR_LT,1},{U,0x80000000u,1,XH_ENGINE_IR_LT,0},
 {T,0xffffffffu,1,XH_ENGINE_IR_ADD,0},{U,0,1,XH_ENGINE_IR_SUB,0xffffffffu},
 {T,0x80000000u,2,XH_ENGINE_IR_MUL,0},{U,42,42,XH_ENGINE_IR_EQ,1}};
 uint32_t k;
 for(k=0;k<sizeof(cases)/sizeof(cases[0]);k++){
  uint32_t out,rt=(cases[k].op==XH_ENGINE_IR_EQ || cases[k].op==XH_ENGINE_IR_LT)?U:cases[k].type;
  XhEngineIrInstruction code[]={{XH_ENGINE_IR_CONST,U,123},{XH_ENGINE_IR_DROP,U,0},
   {XH_ENGINE_IR_CONST,cases[k].type,cases[k].a},{XH_ENGINE_IR_CONST,cases[k].type,cases[k].b},
   {XH_ENGINE_IR_BINARY,cases[k].type,cases[k].op},{XH_ENGINE_IR_RETURN,rt,0}};
  XhEngineIrBlock block={0,0,6};XhEngineIrFunction f={70,0,rt,0,0,NULL,6,code,1,&block,NULL};
  XhEngineIrModule m={XH_ENGINE_IR_VERSION,0,0,0,1,&f};Object o={0};Object *objects[]={&o};Image im;Memory mem={0};mem.budget=100000;
  REQUIRE(build(&o,&mem,cpu,&m)==XH_ENGINE_OK);REQUIRE(!mem.live && mem.frees==1);
  REQUIRE(link_raw(&im,objects,1)==0);REQUIRE(run(&im,address(&im,"f_70"),fast,&out)==0 && out==cases[k].result);
 }
}
int main(void){
 static Object base,fast,caller,callee;static Image im,saved;Memory mem={0};Object *objects[3];uint32_t out;
 const char *cpus[]={"simple32-base","simple32-fast"};uint32_t k;
 mem.budget=100000;
 REQUIRE(build(&base,&mem,cpus[0],&module)==XH_ENGINE_OK);
 REQUIRE(build(&fast,&mem,cpus[1],&module)==XH_ENGINE_OK);
 REQUIRE(base.size==93 && fast.size==78 && base.nr==2 && fast.nr==2);
 REQUIRE(base.syms[0].binding==XH_ENGINE_BIND_GLOBAL && base.syms[1].binding==XH_ENGINE_BIND_LOCAL && base.syms[2].binding==XH_ENGINE_BIND_LOCAL);
 for(k=0;k<2;k++){objects[0]=k?&fast:&base;REQUIRE(link_raw(&im,objects,1)==0);
  REQUIRE(run(&im,address(&im,"f_1"),(int)k,&out)==0 && out==42);
  REQUIRE(run(&im,address(&im,"f_1"),!(int)k,&out)!=0);scalar_cases(cpus[k],(int)k);
 }
 /* Separate objects deliberately reuse symbol ID 3 for import and definition. */
 {XhEngineIrFunction fs[]={functions[0],functions[1],{3,XH_ENGINE_IR_FUNCTION_IMPORT,T,1,1,one_local,0,NULL,0,NULL,NULL}};
  XhEngineIrFunction exported=functions[2];XhEngineIrModule cm={XH_ENGINE_IR_VERSION,0,1,1,3,fs},em={XH_ENGINE_IR_VERSION,0,0,0,1,&exported};
  exported.flags=XH_ENGINE_IR_FUNCTION_EXPORT;
  REQUIRE(build(&caller,&mem,cpus[1],&cm)==XH_ENGINE_OK);REQUIRE(build(&callee,&mem,cpus[1],&em)==XH_ENGINE_OK);
  objects[0]=&caller;REQUIRE(link_raw(&im,objects,1)!=0);objects[1]=&callee;
  REQUIRE(link_raw(&im,objects,2)==0);REQUIRE(run(&im,address(&im,"f_1"),1,&out)==0 && out==42);
  saved=im;
  /* A definition without EXPORT cannot satisfy the other object's import. */
  {Object local={0};exported.flags=0;
   REQUIRE(build(&local,&mem,cpus[1],&em)==XH_ENGINE_OK);objects[1]=&local;
   REQUIRE(link_raw(&im,objects,2)!=0 && !memcmp(&im,&saved,sizeof(im)));
  }
  objects[1]=&callee;
  /* Strong duplicate exports fail; the already published image survives. */
  objects[2]=&callee;REQUIRE(link_raw(&im,objects,3)!=0 && !memcmp(&im,&saved,sizeof(im)));
  /* Synthetic binding variants exercise precedence in both input orders. */
  {Object weak=callee;weak.syms[0].binding=XH_ENGINE_BIND_WEAK;
   objects[1]=&weak;objects[2]=&callee;REQUIRE(link_raw(&im,objects,3)==0);
   REQUIRE(get32(im.text+caller.rels[1].offset)==caller.size+weak.size);
   objects[1]=&callee;objects[2]=&weak;REQUIRE(link_raw(&im,objects,3)==0);
   REQUIRE(get32(im.text+caller.rels[1].offset)==caller.size);
  }
 }
 /* Names resolve separate translation units even when their numeric IDs differ. */
 {XhEngineIrFunction fs[]={functions[0],functions[1],{3,XH_ENGINE_IR_FUNCTION_IMPORT,T,1,1,one_local,0,NULL,0,NULL,"increment"}};
  XhEngineIrFunction exported=functions[2];XhEngineIrModule cm={XH_ENGINE_IR_VERSION,0,1,1,3,fs},em={XH_ENGINE_IR_VERSION,0,0,0,1,&exported};
  Object a={0},b={0};fs[0].name="entry";fs[1].name="twice";exported.name="increment";exported.symbol_id=77;exported.flags=XH_ENGINE_IR_FUNCTION_EXPORT;
  REQUIRE(build(&a,&mem,cpus[1],&cm)==XH_ENGINE_OK);REQUIRE(build(&b,&mem,cpus[1],&em)==XH_ENGINE_OK);
  REQUIRE(!strcmp(a.syms[2].name,"increment") && !strcmp(b.syms[0].name,"increment"));
  objects[0]=&a;objects[1]=&b;REQUIRE(link_raw(&im,objects,2)==0);REQUIRE(run(&im,address(&im,"entry"),1,&out)==0 && out==42);
 }
 /* Identical LOCAL names in two objects remain distinct, including self refs. */
 {Object a={0},b={0};XhEngineIrFunction fs[]={functions[0],functions[1],functions[2]};
  XhEngineIrModule m=module;fs[0].flags=0;fs[0].name="local_entry";fs[1].name="local_twice";fs[2].name="local_add";m.flags=0;m.entry_symbol_id=0;m.functions=fs;
  REQUIRE(build(&a,&mem,cpus[1],&m)==XH_ENGINE_OK);
  REQUIRE(build(&b,&mem,cpus[1],&m)==XH_ENGINE_OK);objects[0]=&a;objects[1]=&b;
  REQUIRE(link_raw(&im,objects,2)==0 && im.ns==6);
  REQUIRE(run(&im,0,1,&out)==0 && out==42);
  REQUIRE(run(&im,a.size,1,&out)==0 && out==42);
  REQUIRE(get32(im.text+a.size+b.rels[0].offset)==a.size+b.syms[1].offset);
 }
 {Object o={0};Memory failed={0};failed.budget=1;
  REQUIRE(build(&o,&failed,cpus[0],&module)==XH_ENGINE_FAILED);
  REQUIRE(failed.attempts==1 && !failed.allocs && !failed.live && !o.committed && o.aborts==1);
 }
 {Object o={0};uint32_t frees=mem.frees;o.fail_emit=1;
  REQUIRE(build(&o,&mem,cpus[0],&module)!=XH_ENGINE_OK);
  REQUIRE(!o.committed && o.aborts==1 && !mem.live && mem.frees==frees+1);
 }
 {Object o={0};uint32_t attempts=mem.attempts;
  REQUIRE(build(&o,&mem,"unknown-cpu",&module)==XH_ENGINE_UNSUPPORTED);
  REQUIRE(mem.attempts==attempts && !o.begins && !o.committed && !o.aborts);
 }
 /* Recursion is legal IR: execution must fail at the documented frame bound. */
 {XhEngineIrInstruction code[]={I(DIRECT_CALL,I32,9),I(RETURN,I32,0)};
  XhEngineIrBlock block={0,0,2};XhEngineIrFunction f={9,0,T,0,0,NULL,2,code,1,&block,NULL};
  XhEngineIrModule m={XH_ENGINE_IR_VERSION,0,0,0,1,&f};Object o={0};objects[0]=&o;
  REQUIRE(build(&o,&mem,cpus[0],&m)==XH_ENGINE_OK);REQUIRE(link_raw(&im,objects,1)==0);
  REQUIRE(run(&im,address(&im,"f_9"),0,&out)!=0);
 }
 /* VOID calls, extreme IR IDs, parameter consumption and false branch path. */
 {XhEngineIrInstruction acode[]={I(CONST,I32,17),I(DIRECT_CALL,VOID,UINT32_MAX),
    I(CONST,U32,0),I(BRANCH_IF,VOID,2),I(CONST,I32,42),I(RETURN,I32,0),I(CONST,I32,99),I(RETURN,I32,0)};
  XhEngineIrInstruction vcode[]={I(LOCAL_GET,I32,0),I(DROP,I32,0),I(RETURN,VOID,0)};
  XhEngineIrBlock ablocks[]={{0,0,4},{1,4,2},{2,6,2}},vb={0,0,3};
  XhEngineIrFunction fs[]={{0,0,T,0,0,NULL,8,acode,3,ablocks,NULL},
   {UINT32_MAX,0,XH_ENGINE_IR_VOID,1,1,one_local,3,vcode,1,&vb,NULL}};
  XhEngineIrModule m={XH_ENGINE_IR_VERSION,0,0,0,2,fs};Object o={0};objects[0]=&o;
  REQUIRE(build(&o,&mem,cpus[1],&m)==XH_ENGINE_OK);REQUIRE(link_raw(&im,objects,1)==0);
  REQUIRE(run(&im,address(&im,"f_0"),1,&out)==0 && out==42);
 }
 /* A valid infinite IR loop is stopped by fuel, without allocating frames. */
 {XhEngineIrInstruction code[]={I(BRANCH,VOID,0)};XhEngineIrBlock b={0,0,1};
  XhEngineIrFunction f={8,0,XH_ENGINE_IR_VOID,0,0,NULL,1,code,1,&b,NULL};
  XhEngineIrModule m={XH_ENGINE_IR_VERSION,0,0,0,1,&f};Object o={0};objects[0]=&o;
  REQUIRE(build(&o,&mem,cpus[0],&m)==XH_ENGINE_OK);REQUIRE(link_raw(&im,objects,1)==0);
  REQUIRE(run(&im,address(&im,"f_8"),0,&out)!=0);
 }
 REQUIRE(mem.allocs==mem.frees && !mem.live);
 printf("simple32 source SDK: result=42 base=%lu fast=%lu; cross-object relocation=42; local collision=42; missing export unresolved; weak precedence and atomic link failure OK; CPU preflight OK; scalar edges and allocation cleanup OK\n",(unsigned long)base.size,(unsigned long)fast.size);
 return 0;
}
