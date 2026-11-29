/* XHLINKTARGET 1: bounded line-oriented data, never executable engine code.
 * Required: name, machine, flags, format ELF32LE, relocation_format RELA,
 * func_align, entry_align, entry_bias 0, relocation_count; optional:
 * relocation_rules SAFE_RELATIVE_PATH. Rows: relocation TYPE RULE WIDTH.
 * Blank lines and # comments are allowed; no duplicate or unknown fields.
 * Numeric fields are decimal or 0x hexadecimal (no signs or octal). */
#include "xh_link_target.h"
#include <stdio.h>
#include <string.h>

static int fail(XhLinkTarget *out,char *err,size_t cap,const char *message) {
    if(out) memset(out,0,sizeof(*out));
    if(err && cap) { size_t n=strlen(message); if(n>=cap)n=cap-1;
        memcpy(err,message,n);err[n]=0; }
    return -1;
}
static int number(const char *s,uint32_t *out) {
    uint32_t n=0,base=10;unsigned d;
    if(!s || !*s)return -1;
    if(s[0]=='0' && s[1]=='x'){s+=2;base=16;if(!*s)return -1;}
    for(;*s;s++) {
        if(*s>='0' && *s<='9')d=(unsigned)(*s-'0');
        else if(*s>='a' && *s<='f')d=(unsigned)(*s-'a'+10);
        else if(*s>='A' && *s<='F')d=(unsigned)(*s-'A'+10);
        else return -1;
        if(d>=base || n>(UINT32_MAX-d)/base)return -1;
        n=n*base+d;
    }
    *out=n;return 0;
}
static int identifier(const char *s) {
    size_t n=0;
    for(;*s;s++,n++)if(!((*s>='a'&&*s<='z')||(*s>='A'&&*s<='Z')||
        (*s>='0'&&*s<='9')||*s=='_'||*s=='-'||*s=='.'))return 0;
    return n && n<=XH_LINK_TARGET_NAME_MAX;
}
static int resource(const char *s) {
    const char *p=s,*start=s;
    if(!*s || strlen(s)>=XH_LINK_TARGET_PATH_CAP || *s=='/')return 0;
    for(;;p++) {
        if(*p=='\\'||*p==':'||((unsigned char)*p<32 && *p))return 0;
        if(*p=='/' || !*p) {
            size_t n=(size_t)(p-start);
            if(!n || (n==1 && start[0]=='.') ||
               (n==2 && start[0]=='.' && start[1]=='.'))return 0;
            if(!*p)return 1;
            start=p+1;
        }
    }
}
static unsigned words(char *p,char **w) {
    unsigned n=0;
    while(*p) {
        while(*p==' '||*p=='\t'||*p=='\r')p++;
        if(!*p||*p=='#')break;
        if(n==5)return 5;
        w[n++]=p;
        while(*p && *p!=' ' && *p!='\t' && *p!='\r' && *p!='#')p++;
        if(*p=='#'){*p=0;break;}
        if(*p)*p++=0;
    }
    return n;
}
const XhLinkRelocation *xh_link_target_relocation(const XhLinkTarget *t,unsigned type) {
    unsigned i;
    if(!t || type>255 || t->relocation_count>XH_LINK_TARGET_MAX_RELOCATIONS)return 0;
    for(i=0;i<t->relocation_count;i++)if(t->relocations[i].type==type)return &t->relocations[i];
    return 0;
}
int xh_link_target_load(const char *path,XhLinkTarget *out,char *err,size_t cap) {
    FILE *fp;char line[1024],*w[5];unsigned total=0,used=0,header=0,seen=0;
    uint32_t expected=0;int c,rc=-1;size_t len=0;
    const char *message="invalid link target syntax, duplicate field or bounds";
    if(err && cap)err[0]=0;
    if(!out || !path || !*path)return fail(out,err,cap,"invalid link target arguments");
    memset(out,0,sizeof(*out));
    fp=fopen(path,"rb");
    if(!fp)return fail(out,err,cap,"cannot open link target descriptor");
    for(;;) {
        unsigned n,bit=0;uint32_t value=0;
        c=fgetc(fp);
        if(c!=EOF) {
            if(++total>XH_LINK_TARGET_MAX_BYTES || !c ||
               (c!='\n' && len+1>=sizeof(line)))goto done;
            if(c!='\n'){line[len++]=(char)c;continue;}
        } else if(ferror(fp)){message="cannot read link target descriptor";goto done;}
        line[len]=0;n=words(line,w);len=0;
        if(n) {
            if(!header) {
                if(n!=2 || strcmp(w[0],"XHLINKTARGET") || strcmp(w[1],"1"))goto done;
                header=1;
            } else if(!strcmp(w[0],"relocation")) {
                unsigned i;uint32_t width;
                if(n!=4 || used==XH_LINK_TARGET_MAX_RELOCATIONS ||
                   number(w[1],&value)||value>255 || !identifier(w[2]) ||
                   number(w[3],&width)||(width!=1&&width!=2&&width!=4&&width!=8))goto done;
                for(i=0;i<used;i++)if(out->relocations[i].type==value)goto done;
                out->relocations[used].type=(uint8_t)value;
                out->relocations[used].width=(uint8_t)width;
                strcpy(out->relocations[used++].rule_name,w[2]);
            } else {
                if(n!=2)goto done;
                if(!strcmp(w[0],"name")){bit=1;if(!identifier(w[1]))goto done;strcpy(out->name,w[1]);}
                else if(!strcmp(w[0],"format")){bit=2;if(strcmp(w[1],"ELF32LE"))goto done;}
                else if(!strcmp(w[0],"relocation_format")){bit=4;if(strcmp(w[1],"RELA"))goto done;}
                else if(!strcmp(w[0],"relocation_rules")){bit=512;if(!resource(w[1]))goto done;strcpy(out->rule_path,w[1]);}
                else {
                    if(number(w[1],&value))goto done;
                    if(!strcmp(w[0],"machine")){bit=8;if(!value||value>65535)goto done;out->machine=(uint16_t)value;}
                    else if(!strcmp(w[0],"flags")){bit=16;out->flags=value;}
                    else if(!strcmp(w[0],"func_align")||!strcmp(w[0],"entry_align")) {
                        if(!value||value>65536||(value&(value-1)))goto done;
                        if(w[0][0]=='f'){bit=32;out->func_align=value;}
                        else {bit=64;out->entry_align=value;}
                    } else if(!strcmp(w[0],"entry_bias")){bit=128;if(value)goto done;}
                    else if(!strcmp(w[0],"relocation_count")){bit=256;if(value>32)goto done;expected=value;}
                    else goto done;
                }
                if(seen&bit)goto done;
                seen|=bit;
            }
        }
        if(c==EOF)break;
    }
    if(!header || (seen&511)!=511 || used!=expected)goto done;
    out->relocation_count=used;rc=0;
 done:
    if(fclose(fp) && !rc){rc=-1;message="cannot close link target descriptor";}
    return rc?fail(out,err,cap,message):0;
}
