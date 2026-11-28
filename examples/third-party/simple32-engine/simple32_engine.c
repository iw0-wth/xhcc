#include "simple32_engine.h"
#include <string.h>
#include <stdio.h>

typedef struct { uint32_t id, offset, size; } Symbol;
typedef struct { uint32_t offset, id; } Reloc;
typedef struct {
 XhEngineServices services; XhEngineSink sink;
 uint8_t text[65536]; uint32_t used, nsym, nrel, fast;
 Symbol symbols[XH_ENGINE_IR_MAX_FUNCTIONS];
 Reloc relocs[XH_ENGINE_MAX_RELOCS];
 const XhEngineIrModule *module;
} Context;
static void put32(uint8_t *p,uint32_t v) {
 p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);p[2]=(uint8_t)(v>>16);p[3]=(uint8_t)(v>>24);
}
static uint32_t width(const Context *c,const XhEngineIrInstruction *i) {
 switch(i->opcode){
 case XH_ENGINE_IR_CONST:return c->fast?5:8;
 case XH_ENGINE_IR_LOCAL_GET:case XH_ENGINE_IR_LOCAL_SET:return 2;
 case XH_ENGINE_IR_BRANCH:case XH_ENGINE_IR_BRANCH_IF:case XH_ENGINE_IR_DIRECT_CALL:return 5;
 default:return 1;
 }
}
static int open_engine(const XhEngineDesc *desc,const XhEngineConfig *cfg,void **out) {
 Context *c; int fast;
 /* Native implementation is borrowed and may be NULL; no binder state is needed. */
 (void)desc;
 *out=NULL;
 if(!strcmp(cfg->cpu_id,"simple32-base"))fast=0;
 else if(!strcmp(cfg->cpu_id,"simple32-fast"))fast=1;
 else return -1;
 c=(Context*)cfg->services.alloc(cfg->services.user,sizeof(*c),8);
 if(!c)return -1;
 memset(c,0,sizeof(*c));c->services=cfg->services;c->sink=cfg->sink;c->fast=(uint32_t)fast;*out=c;return 0;
}
static int compile_function(void *ctx,const XhEngineIrModule *m,const XhEngineIrFunction *f) {
 Context *c=(Context*)ctx; uint32_t offsets[256],blocks[32],n,start,k;
 Symbol *s;
 if(c->module && c->module!=m)return -1;
 c->module=m;
 if(c->nsym>=XH_ENGINE_IR_MAX_FUNCTIONS)return -1;
 start=c->used;n=start+4+f->local_count;
 for(k=0;k<f->code_count;k++){offsets[k]=n;n+=width(c,&f->code[k]);}
 if(n>sizeof(c->text))return -1;
 for(k=0;k<f->block_count;k++)blocks[k]=offsets[f->blocks[k].first_instruction];
 s=&c->symbols[c->nsym++];s->id=f->symbol_id;s->offset=start;s->size=n-start;
 c->text[start]=0xa3;c->text[start+1]=(uint8_t)f->param_count;
 c->text[start+2]=(uint8_t)f->local_count;c->text[start+3]=(uint8_t)f->return_type;
 for(k=0;k<f->local_count;k++)c->text[start+4+k]=(uint8_t)f->local_types[k];
 for(k=0;k<f->code_count;k++){
  const XhEngineIrInstruction *i=&f->code[k];uint8_t *p=c->text+offsets[k];
  switch(i->opcode){
  case XH_ENGINE_IR_CONST:
   p[0]=(uint8_t)(c->fast?S32_CONST_FAST:S32_CONST_BASE);
   if(c->fast)put32(p+1,i->operand);
   else {p[1]=4;p[2]=0;p[3]=0;put32(p+4,i->operand);}break;
  case XH_ENGINE_IR_LOCAL_GET:p[0]=S32_GET;p[1]=(uint8_t)i->operand;break;
  case XH_ENGINE_IR_LOCAL_SET:p[0]=S32_SET;p[1]=(uint8_t)i->operand;break;
  case XH_ENGINE_IR_BINARY:
   switch(i->operand){
   case XH_ENGINE_IR_ADD:p[0]=S32_ADD;break;case XH_ENGINE_IR_SUB:p[0]=S32_SUB;break;
   case XH_ENGINE_IR_MUL:p[0]=S32_MUL;break;case XH_ENGINE_IR_EQ:p[0]=S32_EQ;break;
   case XH_ENGINE_IR_LT:p[0]=(uint8_t)(i->type==XH_ENGINE_IR_I32?S32_LT_I:S32_LT_U);break;
   default:return -1;}break;
  case XH_ENGINE_IR_DROP:p[0]=S32_DROP;break;
  case XH_ENGINE_IR_BRANCH:case XH_ENGINE_IR_BRANCH_IF:
   p[0]=(uint8_t)(i->opcode==XH_ENGINE_IR_BRANCH?S32_BRANCH:S32_BRANCH_IF);
   /* Function-relative offsets survive concatenating independently linked objects. */
   put32(p+1,blocks[i->operand]-start);break;
  case XH_ENGINE_IR_DIRECT_CALL:
   if(c->nrel>=XH_ENGINE_MAX_RELOCS)return -1;
   p[0]=S32_CALL;put32(p+1,0);
   c->relocs[c->nrel].offset=offsets[k]+1;c->relocs[c->nrel++].id=i->operand;break;
  case XH_ENGINE_IR_RETURN:p[0]=S32_RETURN;break;
  default:return -1;
  }
 }
 c->used=n;return 0;
}
static int finalize(void *ctx) {
 Context *c=(Context*)ctx;XhEngineEvent e;uint32_t k,j;char name[32];
 if(!c->module)return -1;
 memset(&e,0,sizeof(e));e.kind=XH_ENGINE_SECTION;e.as.section.id=1;
 e.as.section.name=".text";e.as.section.size=c->used;e.as.section.alignment=1;
 e.as.section.type=XH_ENGINE_SECTION_PROGBITS;e.as.section.flags=XH_ENGINE_SECTION_ALLOC|XH_ENGINE_SECTION_EXEC;
 if(c->sink.emit(c->sink.user,&e))return -1;
 e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=1;e.as.bytes.offset=0;
 e.as.bytes.size=c->used;e.as.bytes.data=c->text;
 if(c->used && c->sink.emit(c->sink.user,&e))return -1;
 for(k=0;k<c->module->function_count;k++){
  const XhEngineIrFunction *f=&c->module->functions[k];
  memset(&e,0,sizeof(e));e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=k+1; /* Event IDs are nonzero; IR symbol IDs may be zero/UINT32_MAX. */
  (void)snprintf(name,sizeof(name),"f_%lu",(unsigned long)f->symbol_id);e.as.symbol.name=f->name?f->name:name;
  e.as.symbol.binding=(f->flags&(XH_ENGINE_IR_FUNCTION_IMPORT|XH_ENGINE_IR_FUNCTION_EXPORT))?XH_ENGINE_BIND_GLOBAL:XH_ENGINE_BIND_LOCAL;
  e.as.symbol.visibility=XH_ENGINE_VIS_DEFAULT;e.as.symbol.type=XH_ENGINE_SYMBOL_FUNC;
  if(!(f->flags&XH_ENGINE_IR_FUNCTION_IMPORT)){
   for(j=0;j<c->nsym && c->symbols[j].id!=f->symbol_id;j++){}
   if(j==c->nsym)return -1;
   e.as.symbol.section_id=1;e.as.symbol.offset=c->symbols[j].offset;e.as.symbol.size=c->symbols[j].size;
  }
  if(c->sink.emit(c->sink.user,&e))return -1;
 }
 for(k=0;k<c->nrel;k++){
  memset(&e,0,sizeof(e));e.kind=XH_ENGINE_RELOC;e.as.reloc.section_id=1;
  e.as.reloc.offset=c->relocs[k].offset;
  for(j=0;j<c->module->function_count && c->module->functions[j].symbol_id!=c->relocs[k].id;j++){}
  if(j==c->module->function_count)return -1;
  e.as.reloc.symbol_id=j+1;
  e.as.reloc.kind=1;e.as.reloc.width=4;
  if(c->sink.emit(c->sink.user,&e))return -1;
 }
 return 0;
}
static void close_engine(void *ctx,int success) {
 Context *c=(Context*)ctx;XhEngineServices s=c->services;(void)success;
 s.free(s.user,c,sizeof(*c),8);
}
static const XhEngineCpu cpus[]={
 {"simple32-base",{8,4,32,4,1,8}},
 {"simple32-fast",{8,4,32,4,1,8}}
};
static const XhEngineRelocKind relocations[]={{1,1,4}};
const XhEngineDesc simple32_engine={sizeof(XhEngineDesc),XH_ENGINE_API_VERSION,0x533332,
 "third-party-simple32",XH_ENGINE_IR_VERSION,{8,4,32,4,1,8},
 0x3fe,0x3e,7,XH_ENGINE_CAP_IMPORT|XH_ENGINE_CAP_EXPORT|XH_ENGINE_CAP_ENTRY,
 XH_ENGINE_BIT(XH_ENGINE_OUTPUT_OBJECT),NULL,cpus,2,
 {XH_ENGINE_FORMAT_RAW,XH_ENGINE_CLASS32,XH_ENGINE_ENDIAN_LITTLE,0xff00,0,relocations,1},
 open_engine,compile_function,finalize,close_engine,NULL};
