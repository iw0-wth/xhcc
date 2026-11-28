#include "xh_engine_program_internal.h"
#include <string.h>

/* C99 alignment query: includes any padding needed by the decoded struct. */
typedef struct ProgramAlignment { char prefix; XhEngineProgram value; } ProgramAlignment;
#define PROGRAM_ALIGNMENT offsetof(ProgramAlignment, value)

static const uint32_t ceilings[24] = {
 65536,32,65536,1024,1024,32,128,256,65536,65536,1024,1048576,
 16,16,8,32,256,32,4096,512,512,131072,524288,131072
};
static int span(uint32_t off, uint32_t len, uint32_t size) {
 return off <= size && len <= size-off && (len || !off);
}
static uint32_t word(const uint8_t *p, uint32_t i) { return xh_ep_u32(p+4*i); }
static int start(const XhEngineProgram *p, uint32_t x) {
 uint32_t i; for(i=0;i<p->procedure_count;i++) if(p->procedures[i].start==x) return 1;
 return 0;
}
static int name(const uint8_t *s, uint32_t size, uint32_t off, uint32_t len,
                char *out, uint8_t *coverage) {
 uint32_t i=0,j,n,c,v,min;
 if(!len || len>64 || !span(off,len,size)) return 0;
 while(i<len) {
  c=s[off+i++]; if(!c) return 0;
  if(c<128) continue;
  if(c>=0xc2 && c<=0xdf) { n=1;v=c&31;min=128; }
  else if(c>=0xe0 && c<=0xef) { n=2;v=c&15;min=2048; }
  else if(c>=0xf0 && c<=0xf4) { n=3;v=c&7;min=65536; }
  else return 0;
  if(n>len-i) return 0;
  for(j=0;j<n;j++) { c=s[off+i++];if((c&0xc0)!=0x80)return 0;v=(v<<6)|(c&63); }
  if(v<min || v>0x10ffff || (v>=0xd800 && v<=0xdfff))return 0;
 }
 memcpy(out,s+off,len);out[len]=0;
 for(i=0;i<len;i++)coverage[off+i]=1;
 return 1;
}
static int property(uint32_t x) {
 return (x>=1&&x<=5)||(x>=16&&x<=23)||x==32||(x>=40&&x<=42)||
        (x>=48&&x<=50)||(x>=56&&x<=59);
}
static int instruction(const XhEngineProgram *p, uint32_t pc, uint32_t lo, uint32_t hi) {
 const uint8_t *q=p->code+16*pc;
 uint32_t op=word(q,0),a=word(q,1),b=word(q,2),v=word(q,3),effect=0;
 if(!op || op>27 || !(p->required_ops&(UINT32_C(1)<<(op-1))))return 0;
 if(a>=16)return 0;
 switch(op) {
 case 1: if(b)return 0;
  break;
 case 2: if(b>=16||v)return 0;
  break;
 case 3:case 4:case 5:case 6:case 7:case 8:case 9:
 case 10:case 11:
  if((b&65535)>=16||(b>>16)>=16)return 0;
  if(op<=9 ? v!=0 : op==10 ? v>1 : v>5)return 0;
  break;
 case 12: if(a||b||v<lo||v>=hi)return 0;
  break;
 case 13: if(b>1||v<lo||v>=hi)return 0;
  break;
 case 14: if(a||b||!start(p,v))return 0;
  break;
 case 15: if(b||v)return 0;
  break;
 case 16: if(a||b||!v||v>65535)return 0;
  break;
 case 17:case 18:
  if((b&65535)>=16 || (b>>16)>(op==17?5u:2u))return 0;
  if(op==18)effect=1;
  break;
 case 20:
  if(b || !((v>=1&&v<=11)||(v>=16&&v<=21)||(v>=24&&v<=26)))return 0;
  break;
 default:
  if(a>8||b)return 0;
  if(op==19 && !property(v))return 0;
  if(op==21 && v>10)return 0;
  if(op==22) {if(v>6)return 0;effect=3;}
  if(op==23) {if(v>2)return 0;effect=6;}
  if(op==24) {if(v>1)return 0;effect=7;}
  if(op==25) {if(v<1||v>4)return 0;effect=11;}
  if(op==26) {if(v>1)return 0;effect=1;}
  if(op==27) {if(v)return 0;effect=1;}
 }
 /* Presence in code conservatively marks facilities used, including dead code.
  * RESOLVE remains legal with no labels or fixups. */
 if(op==23 && !p->limits[XH_EP_LABELS])return 0;
 if(op==24 && v==0 && (!p->limits[XH_EP_LABELS] || !p->limits[XH_EP_FIXUPS]))return 0;
 if(op==25 && v==4 && !p->limits[XH_EP_RELOCATIONS])return 0;
 return (p->required_effects&effect)==effect;
}
static XhEngineStatus decode(XhEngineProgram *p) {
 const uint8_t *w=p->wire,*m,*l,*q,*strings;
 uint32_t off[9],len[9],expected[9],i,j,k,pos=256,n,acc=0,model[6];
 uint8_t coverage[4096]={0};
 XhEngineDesc *d=&p->desc;
 if(word(w,0)!=0x50454858 || word(w,1)!=1 || word(w,2)!=256 ||
    word(w,3)!=p->wire_size || word(w,4)!=XH_ENGINE_API_VERSION || word(w,5)!=XH_ENGINE_IR_VERSION ||
    word(w,6)!=XH_ENGINE_PROGRAM_QUERY_EPOCH || word(w,7)||word(w,8)!=16 || word(w,13)!=3 ||
    word(w,17)!=UINT32_MAX || word(w,18)!=UINT32_MAX || word(w,19))return XH_ENGINE_INVALID;
 for(i=38;i<64;i++)if(word(w,i))return XH_ENGINE_INVALID;
 p->instruction_count=word(w,9);p->procedure_count=word(w,10);
 d->cpu_count=word(w,11);d->format.relocation_count=word(w,12);
 if(!p->instruction_count||p->instruction_count>4096||!p->procedure_count||p->procedure_count>64||
    !d->cpu_count||d->cpu_count>8||d->format.relocation_count>32)return XH_ENGINE_LIMIT;
 expected[0]=96;expected[1]=128;expected[2]=d->cpu_count*48;
 expected[3]=d->format.relocation_count*12;expected[4]=word(w,29);
 expected[5]=p->procedure_count*8;expected[6]=24;
 expected[7]=p->instruction_count*16;expected[8]=word(w,37);
 if(!expected[4]||expected[4]>4096||expected[8]>65536)return XH_ENGINE_LIMIT;
 for(i=0;i<9;i++) {
  off[i]=word(w,20+2*i);len[i]=word(w,21+2*i);
  if(len[i]!=expected[i]||!span(off[i],len[i],(uint32_t)p->wire_size))return XH_ENGINE_INVALID;
  if(!len[i])continue;
  n=(pos+3u)&~3u;
  if(off[i]!=n)return XH_ENGINE_INVALID;
  for(j=pos;j<n;j++)if(w[j])return XH_ENGINE_INVALID;
  pos=n+len[i];
 }
 if(pos!=p->wire_size)return XH_ENGINE_INVALID;
 m=w+off[0];l=w+off[1];strings=w+off[4];
 for(i=0;i<32;i++) {
  p->limits[i]=word(l,i);
  if(i>=24) {if(p->limits[i])return XH_ENGINE_INVALID;}
  else if(p->limits[i]>ceilings[i] || (!p->limits[i]&&i!=3&&i!=4&&i!=7))return XH_ENGINE_LIMIT;
 }
 if(p->allocation_bytes>p->limits[21]||p->allocation_bytes>p->limits[22])return XH_ENGINE_LIMIT;
 if(!name(strings,len[4],word(m,1),word(m,2),p->engine_name,coverage))return XH_ENGINE_INVALID;
 d->engine_id=word(m,0);d->name=p->engine_name;
 for(i=0;i<6;i++)model[i]=word(m,3+i);
 d->model.byte_bits=model[0];d->model.pointer_bytes=model[1];d->model.scalar_bits=model[2];
 d->model.word_bytes=model[3];d->model.little_endian=model[4];d->model.stack_alignment=model[5];
 if(!model[5]||model[5]>65536||(model[5]&(model[5]-1)))return XH_ENGINE_INVALID;
 d->opcode_mask=word(m,9);d->binary_mask=word(m,10);d->type_mask=word(m,11);
 d->flags=word(m,12);d->output_profiles=word(m,13);
 if((d->opcode_mask&~1022u)||(d->binary_mask&~62u)||(d->type_mask&~7u)||
    (d->flags&~7u)||d->output_profiles!=2)return XH_ENGINE_INVALID;
 d->format.kind=word(m,14);d->format.object_class=word(m,15);d->format.endian=word(m,16);
 if(!word(m,17)||word(m,17)>65535)return XH_ENGINE_INVALID;
 d->format.machine=(uint16_t)word(m,17);d->format.flags=word(m,18);p->abi_id=word(m,19);
 p->required_ops=word(m,20);p->required_effects=word(m,22);
 if(!p->abi_id||word(m,21)||(p->required_ops&~0x07ffffffu)||(p->required_effects&~15u)||word(m,23))return XH_ENGINE_INVALID;
 p->ro=len[8]?w+off[8]:NULL;p->ro_length=len[8];p->code=w+off[7];
 for(i=0;i<d->cpu_count;i++) {
  q=w+off[2]+i*48;
  if(!name(strings,len[4],word(q,0),word(q,1),p->cpu_names[i],coverage)||word(q,11))return XH_ENGINE_INVALID;
  for(j=0;j<6;j++)if(word(q,2+j)!=model[j])return XH_ENGINE_INVALID;
  p->cpus[i].cpu_id=p->cpu_names[i];p->cpus[i].model=d->model;
  p->cpu_metadata[i].features=word(q,8);p->cpu_metadata[i].ro_offset=word(q,9);p->cpu_metadata[i].ro_length=word(q,10);
  if(!span(word(q,9),word(q,10),len[8]))return XH_ENGINE_INVALID;
 }
 for(i=0;i<len[4];i++)if(!coverage[i])return XH_ENGINE_INVALID;
 for(i=0;i<d->format.relocation_count;i++) {
  q=w+off[3]+i*12;p->relocations[i].kind_id=word(q,0);
  p->relocations[i].object_type=word(q,1);p->relocations[i].width=word(q,2);
 }
 for(i=0;i<p->procedure_count;i++) {
  q=w+off[5]+i*8;n=word(q,1);
  if(word(q,0)!=acc||!n||n>p->instruction_count-acc)return XH_ENGINE_INVALID;
  p->procedures[i].start=acc;p->procedures[i].count=n;acc+=n;
 }
 if(acc!=p->instruction_count)return XH_ENGINE_INVALID;
 for(i=0;i<3;i++) {
  p->entries[i]=word(w,14+i);q=w+off[6]+i*8;
  p->abi_roles[i]=word(q,1);
  if(!start(p,p->entries[i])||word(q,0)!=i+1||!start(p,p->abi_roles[i]))return XH_ENGINE_INVALID;
 }
 for(i=0;i<p->procedure_count;i++) {
  j=p->procedures[i].start;n=j+p->procedures[i].count;
  for(k=j;k<n;k++)if(!instruction(p,k,j,n))return XH_ENGINE_INVALID;
  k=word(p->code+16*(n-1),0);if(k!=12&&k!=15&&k!=16)return XH_ENGINE_INVALID;
 }
 d->struct_size=sizeof(*d);d->api_version=XH_ENGINE_API_VERSION;d->ir_version=XH_ENGINE_IR_VERSION;
 d->preflight=xh_engine_program_vm_preflight;
 d->cpus=p->cpus;d->format.relocations=p->relocations;
 d->implementation=p;d->open=xh_engine_program_vm_open;
 d->compile_function=xh_engine_program_vm_compile_function;
 d->finalize=xh_engine_program_vm_finalize;d->close=xh_engine_program_vm_close;
 return xh_engine_desc_validate(d);
}
XhEngineStatus xh_engine_program_load(const void *wire,size_t size,
 const XhEngineServices *services,XhEngineProgram **out) {
 XhEngineProgram *p;XhEngineStatus status;size_t bytes;
 if(!out)return XH_ENGINE_INVALID;
 *out=NULL;
 if(!wire||!services||!services->alloc||!services->free||size<256)return XH_ENGINE_INVALID;
 if(size>262144 || size>131072 || sizeof(*p)>131072-size)return XH_ENGINE_LIMIT;
 bytes=sizeof(*p)+size;
 p=(XhEngineProgram *)services->alloc(services->user,bytes,PROGRAM_ALIGNMENT);
 if(!p)return XH_ENGINE_FAILED;
 memset(p,0,sizeof(*p));p->services=*services;p->allocation_bytes=bytes;
 p->wire=(uint8_t *)(p+1);p->wire_size=size;memcpy(p->wire,wire,size);
 status=decode(p);
 if(status!=XH_ENGINE_OK) {xh_engine_program_release(p);return status;}
 *out=p;return XH_ENGINE_OK;
}
const XhEngineDesc *xh_engine_program_descriptor(const XhEngineProgram *p) {return p?&p->desc:NULL;}
uint32_t xh_engine_program_abi_id(const XhEngineProgram *p) { return p ? p->abi_id : 0; }
size_t xh_engine_program_object_capacity(const XhEngineProgram *p) {
 return p ? p->limits[XH_EP_OBJECT_BYTES] : 0;
}
void xh_engine_program_release(XhEngineProgram *p) {
 if(p) {XhEngineServices s=p->services;size_t n=p->allocation_bytes;
 s.free(s.user,p,n,PROGRAM_ALIGNMENT);}
}
