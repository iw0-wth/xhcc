#include "xh_engine_object.h"
#include <string.h>

/* ELF numbers are format constants, never target/ISA selections. */
#define OBJ_ALIGN 8u
#define SHNUM (4u + XH_ENGINE_MAX_SECTIONS * 2u)
typedef struct ObjSection {
    uint32_t id, size, alignment, type, flags, data, elf, relocs;
    char name[XH_ENGINE_NAME_MAX + 1u];
} ObjSection;
typedef struct ObjSymbol {
    uint32_t id, section_id, offset, size, binding, visibility, type, elf;
    char name[XH_ENGINE_NAME_MAX + 1u];
} ObjSymbol;
typedef struct ObjReloc {
    uint32_t section_id, offset, symbol_id, object_type;
    int32_t addend;
} ObjReloc;
typedef struct ObjSh {
    uint32_t name, type, flags, offset, size, link, info, align, entsize;
} ObjSh;
struct XhEngineObject {
    XhEngineServices services;
    XhEngineFormat format;
    XhEngineRelocKind kinds[XH_ENGINE_MAX_RELOC_KINDS];
    uint8_t *output;
    size_t capacity, published;
    uint32_t sections, symbols, relocs, extent, emitted;
    int active, failed;
    ObjSection section[XH_ENGINE_MAX_SECTIONS];
    ObjSymbol symbol[XH_ENGINE_MAX_SYMBOLS];
    ObjReloc reloc[XH_ENGINE_MAX_RELOCS];
    uint8_t bytes[XH_ENGINE_MAX_BYTES];
    ObjSh sh[SHNUM];
    uint8_t names[3u*16u+XH_ENGINE_MAX_SECTIONS*(2u*XH_ENGINE_NAME_MAX+9u)];
    uint8_t strings[1u+XH_ENGINE_MAX_SYMBOLS*(XH_ENGINE_NAME_MAX+1u)];
    uint32_t symnames[XH_ENGINE_MAX_SYMBOLS];
};
static int power2(uint32_t n) { return n && !(n & (n - 1u)); }
static int name_copy(char *out, const char *in) {
    uint32_t n;
    if (!in) return -1;
    for (n=0;n<=XH_ENGINE_NAME_MAX;n++) {
        out[n]=in[n];
        if (!in[n]) return n ? 0 : -1;
    }
    return -1;
}
static ObjSection *section_find(XhEngineObject *o, uint32_t id) {
    uint32_t i; for(i=0;i<o->sections;i++) if(o->section[i].id==id)return &o->section[i];
    return NULL;
}
static ObjSymbol *symbol_find(XhEngineObject *o, uint32_t id) {
    uint32_t i; for(i=0;i<o->symbols;i++) if(o->symbol[i].id==id)return &o->symbol[i];
    return NULL;
}
static int fail(XhEngineObject *o) { o->failed=1; return -1; }
static int begin_object(void *user) {
    XhEngineObject *o=(XhEngineObject*)user;
    o->sections=o->symbols=o->relocs=o->extent=o->emitted=0;
    o->active=1;o->failed=0;return 0;
}
static void abort_object(void *user) {
    XhEngineObject *o=(XhEngineObject*)user;
    o->active=0;o->failed=0;
}
static int emit_object(void *user,const XhEngineEvent *e) {
    XhEngineObject *o=(XhEngineObject*)user;
    ObjSection *s; uint32_t i;
    if(!o->active || o->failed || !e)return fail(o);
    switch(e->kind) {
    case XH_ENGINE_SECTION: {
        ObjSection v;
        memset(&v,0,sizeof(v));
        if(!e->as.section.id || section_find(o,e->as.section.id) ||
           o->sections==XH_ENGINE_MAX_SECTIONS ||
           e->as.section.size>XH_ENGINE_MAX_BYTES-o->extent ||
           !power2(e->as.section.alignment) || e->as.section.alignment>XH_ENGINE_MAX_ALIGNMENT ||
           (e->as.section.type!=XH_ENGINE_SECTION_PROGBITS && e->as.section.type!=XH_ENGINE_SECTION_NOBITS) ||
           (e->as.section.flags & ~(XH_ENGINE_SECTION_ALLOC|XH_ENGINE_SECTION_WRITE|XH_ENGINE_SECTION_EXEC)) ||
           name_copy(v.name,e->as.section.name))return fail(o);
        /* Duplicate section names are rejected: relocation section names would
         * otherwise be ambiguous to ordinary object consumers. */
        for(i=0;i<o->sections;i++)if(!strcmp(v.name,o->section[i].name))return fail(o);
        if(!strcmp(v.name,".shstrtab") || !strcmp(v.name,".strtab") || !strcmp(v.name,".symtab"))return fail(o);
        v.id=e->as.section.id;v.size=e->as.section.size;v.alignment=e->as.section.alignment;
        v.type=e->as.section.type;v.flags=e->as.section.flags;v.data=o->extent;
        memset(o->bytes+v.data,0,v.size);o->extent+=v.size;
        o->section[o->sections++]=v;return 0;
    }
    case XH_ENGINE_BYTES:
        s=section_find(o,e->as.bytes.section_id);
        if(!s || s->type==XH_ENGINE_SECTION_NOBITS || e->as.bytes.offset>s->size ||
           e->as.bytes.size>s->size-e->as.bytes.offset ||
           e->as.bytes.size>XH_ENGINE_MAX_BYTES-o->emitted ||
           (e->as.bytes.size && !e->as.bytes.data))return fail(o);
        if(e->as.bytes.size)memcpy(o->bytes+s->data+e->as.bytes.offset,e->as.bytes.data,e->as.bytes.size);
        o->emitted+=e->as.bytes.size;return 0;
    case XH_ENGINE_SYMBOL: {
        ObjSymbol v;
        memset(&v,0,sizeof(v));s=section_find(o,e->as.symbol.section_id);
        if(!e->as.symbol.id || symbol_find(o,e->as.symbol.id) || o->symbols==XH_ENGINE_MAX_SYMBOLS ||
           e->as.symbol.binding>XH_ENGINE_BIND_WEAK || e->as.symbol.visibility>XH_ENGINE_VIS_HIDDEN ||
           e->as.symbol.type>XH_ENGINE_SYMBOL_FUNC || name_copy(v.name,e->as.symbol.name))return fail(o);
        if(e->as.symbol.section_id) {
            if(!s || e->as.symbol.offset>s->size || e->as.symbol.size>s->size-e->as.symbol.offset)return fail(o);
        } else if(e->as.symbol.binding==XH_ENGINE_BIND_LOCAL || e->as.symbol.offset || e->as.symbol.size)return fail(o);
        v.id=e->as.symbol.id;v.section_id=e->as.symbol.section_id;v.offset=e->as.symbol.offset;
        v.size=e->as.symbol.size;v.binding=e->as.symbol.binding;v.visibility=e->as.symbol.visibility;v.type=e->as.symbol.type;
        o->symbol[o->symbols++]=v;return 0;
    }
    case XH_ENGINE_RELOC: {
        ObjReloc v;const XhEngineRelocKind *k=NULL;
        s=section_find(o,e->as.reloc.section_id);
        for(i=0;i<o->format.relocation_count;i++)if(o->kinds[i].kind_id==e->as.reloc.kind)k=&o->kinds[i];
        if(!s || s->type==XH_ENGINE_SECTION_NOBITS || !k || e->as.reloc.width!=k->width ||
           !e->as.reloc.symbol_id || e->as.reloc.offset>s->size ||
           e->as.reloc.width>s->size-e->as.reloc.offset || o->relocs==XH_ENGINE_MAX_RELOCS)return fail(o);
        v.section_id=s->id;v.offset=e->as.reloc.offset;v.symbol_id=e->as.reloc.symbol_id;
        v.object_type=k->object_type;v.addend=e->as.reloc.addend;
        o->reloc[o->relocs++]=v;s->relocs++;return 0;
    }
    default:return fail(o);
    }
}
static void put16(uint8_t *p,uint32_t v){p[0]=(uint8_t)v;p[1]=(uint8_t)(v>>8);}
static void put32(uint8_t *p,uint32_t v){put16(p,v);put16(p+2,v>>16);}
static uint32_t str_add(uint8_t *p,uint32_t *n,const char *s) {
    uint32_t at=*n,z=(uint32_t)strlen(s)+1u;
    memcpy(p+at,s,z);*n+=z;return at;
}
static int reserve(uint32_t *at,uint32_t align,uint32_t size,uint32_t *offset) {
    uint32_t n;
    if(*at>XH_ENGINE_OBJECT_MAX_OUTPUT-(align-1u))return -1;
    n=(*at+align-1u)&~(align-1u);
    if(size>XH_ENGINE_OBJECT_MAX_OUTPUT-n)return -1;
    *offset=n;*at=n+size;return 0;
}
static int commit_object(void *user) {
    XhEngineObject *o=(XhEngineObject*)user;
    ObjSh *sh=o->sh;
    uint8_t *names=o->names,*strings=o->strings;
    uint32_t *symnames=o->symnames,si=1,local=1,i,j,n=4,nn=1,sn=1,at=52,shoff,total;
    uint8_t *out;
    if(!o->active || o->failed)return fail(o);
    for(i=0;i<o->relocs;i++)if(!symbol_find(o,o->reloc[i].symbol_id))return fail(o);
    memset(sh,0,sizeof(o->sh));names[0]=strings[0]=0;
    sh[1].name=str_add(names,&nn,".shstrtab");sh[1].type=3;sh[1].align=1;
    sh[2].name=str_add(names,&nn,".strtab");sh[2].type=3;sh[2].align=1;
    sh[3].name=str_add(names,&nn,".symtab");sh[3].type=2;sh[3].align=4;sh[3].entsize=16;sh[3].link=2;
    for(i=0;i<o->sections;i++) {
        ObjSection *s=&o->section[i];ObjSh *h=&sh[n];
        s->elf=n++;h->name=str_add(names,&nn,s->name);h->type=s->type==XH_ENGINE_SECTION_NOBITS?8u:1u;
        h->flags=((s->flags&XH_ENGINE_SECTION_WRITE)?1u:0u)|((s->flags&XH_ENGINE_SECTION_ALLOC)?2u:0u)|((s->flags&XH_ENGINE_SECTION_EXEC)?4u:0u);
        h->size=s->size;h->align=s->alignment;
    }
    for(i=0;i<o->sections;i++)if(o->section[i].relocs) {
        ObjSh *h=&sh[n++];char name[XH_ENGINE_NAME_MAX+6u];
        memcpy(name,".rela",5);strcpy(name+5,o->section[i].name);
        /* Reject a collision with any explicit section name. */
        for(j=0;j<o->sections;j++)if(!strcmp(name,o->section[j].name))return fail(o);
        h->name=str_add(names,&nn,name);h->type=4;h->align=4;h->entsize=12;
        h->link=3;h->info=o->section[i].elf;h->size=o->section[i].relocs*12u;
    }
    for(j=0;j<2;j++)for(i=0;i<o->symbols;i++) {
        ObjSymbol *s=&o->symbol[i];
        if((s->binding==XH_ENGINE_BIND_LOCAL)!=(j==0))continue;
        s->elf=si++;if(j==0)local++;
        symnames[i]=str_add(strings,&sn,s->name);
    }
    sh[1].size=nn;sh[2].size=sn;sh[3].size=si*16u;sh[3].info=local;
    for(i=1;i<n;i++) {
        uint32_t size=sh[i].type==8?0u:sh[i].size;
        if(reserve(&at,sh[i].align,size,&sh[i].offset))return fail(o);
    }
    if(reserve(&at,4,n*40u,&shoff))return fail(o);
    total=at;if(total>o->capacity)return fail(o);
    out=(uint8_t*)o->services.alloc(o->services.user,total,OBJ_ALIGN);
    if(!out)return fail(o);
    memset(out,0,total);
    out[0]=0x7f;out[1]='E';out[2]='L';out[3]='F';out[4]=1;out[5]=1;out[6]=1;
    put16(out+16,1);put16(out+18,o->format.machine);put32(out+20,1);
    put32(out+32,shoff);put32(out+36,o->format.flags);put16(out+40,52);put16(out+46,40);put16(out+48,n);put16(out+50,1);
    memcpy(out+sh[1].offset,names,nn);memcpy(out+sh[2].offset,strings,sn);
    for(i=0;i<o->sections;i++) {
        ObjSection *s=&o->section[i];if(s->type!=XH_ENGINE_SECTION_NOBITS)memcpy(out+sh[s->elf].offset,o->bytes+s->data,s->size);
    }
    for(i=0;i<o->symbols;i++) {
        ObjSymbol *s=&o->symbol[i];uint8_t *p=out+sh[3].offset+s->elf*16u;
        put32(p,symnames[i]);put32(p+4,s->offset);put32(p+8,s->size);
        p[12]=(uint8_t)((s->binding<<4)|s->type);p[13]=(uint8_t)(s->visibility==XH_ENGINE_VIS_HIDDEN?2u:0u);
        put16(p+14,s->section_id?section_find(o,s->section_id)->elf:0u);
    }
    for(i=4+o->sections;i<n;i++) {
        uint32_t pos=sh[i].offset;
        for(j=0;j<o->relocs;j++) {
            ObjReloc *r=&o->reloc[j];
            if(section_find(o,r->section_id)->elf!=sh[i].info)continue;
            put32(out+pos,r->offset);put32(out+pos+4,(symbol_find(o,r->symbol_id)->elf<<8)|r->object_type);
            put32(out+pos+8,(uint32_t)r->addend);pos+=12;
        }
    }
    for(i=1;i<n;i++) {
        ObjSh *h=&sh[i];uint8_t *p=out+shoff+i*40u;
        put32(p,h->name);put32(p+4,h->type);put32(p+8,h->flags);put32(p+16,h->offset);
        put32(p+20,h->size);put32(p+24,h->link);put32(p+28,h->info);put32(p+32,h->align);put32(p+36,h->entsize);
    }
    memcpy(o->output,out,total);o->published=total;o->active=0;
    o->services.free(o->services.user,out,total,OBJ_ALIGN);return 0;
}
XhEngineStatus xh_engine_object_open(const XhEngineFormat *f,const XhEngineServices *services,
                                    uint8_t *output,size_t capacity,XhEngineObject **object) {
    XhEngineObject *o;uint32_t i,j;
    if(!object)return XH_ENGINE_INVALID;
    *object=NULL;
    if(!f || !services || !services->alloc || !services->free || !output)return XH_ENGINE_INVALID;
    if(f->kind!=XH_ENGINE_FORMAT_ELF32_RELA || f->object_class!=XH_ENGINE_CLASS32 || f->endian!=XH_ENGINE_ENDIAN_LITTLE)return XH_ENGINE_UNSUPPORTED;
    if(!f->machine || f->relocation_count>XH_ENGINE_MAX_RELOC_KINDS || (f->relocation_count && !f->relocations))return XH_ENGINE_INVALID;
    for(i=0;i<f->relocation_count;i++) {
        const XhEngineRelocKind *k=&f->relocations[i];
        if(!k->kind_id || k->object_type>255u || !power2(k->width) || k->width>8)return XH_ENGINE_INVALID;
        for(j=0;j<i;j++)if(f->relocations[j].kind_id==k->kind_id)return XH_ENGINE_DUPLICATE;
    }
    o=(XhEngineObject*)services->alloc(services->user,sizeof(*o),OBJ_ALIGN);
    if(!o)return XH_ENGINE_FAILED;
    memset(o,0,sizeof(*o));o->services=*services;o->format=*f;
    if(f->relocation_count)memcpy(o->kinds,f->relocations,f->relocation_count*sizeof(o->kinds[0]));
    o->format.relocations=o->kinds;o->output=output;o->capacity=capacity;*object=o;return XH_ENGINE_OK;
}
XhEngineSink xh_engine_object_sink(XhEngineObject *o) {
    XhEngineSink s;memset(&s,0,sizeof(s));
    if(o){s.user=o;s.begin=begin_object;s.emit=emit_object;s.commit=commit_object;s.abort=abort_object;}return s;
}
size_t xh_engine_object_size(const XhEngineObject *o){return o?o->published:0;}
void xh_engine_object_close(XhEngineObject *o) {
    if(o){XhEngineServices s=o->services;s.free(s.user,o,sizeof(*o),OBJ_ALIGN);}
}
