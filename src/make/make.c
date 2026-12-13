/* Deliberately small make language. Commands run in-process, never via a shell. */
#include "xh_make.h"
#include "xh_driver.h"
#include "xh_linker_cli.h"
#include "xh_relocation.h"
#include "xh_rule_cache.h"
#include "xh_package.h"
#include "xh_resource_manifest.h"
#include "xh_build_receipt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>
#include <dirent.h>
#ifdef _WIN32
#include <direct.h>
#define chdir _chdir
#define getcwd _getcwd
#endif
#ifndef XH_MAKE_MEMORY
#define XH_MAKE_MEMORY (64u * 1024u)
#endif
#define TEXT_LIMIT 262144u
#define PATH_LIMIT 2048u
#define WORD_LIMIT 8192
#define PATTERN_LIMIT 128
#define DEPTH 32
/* Actual positional arguments, excluding the function name $(0). */
#define XH_MAKE_CALL_ARGS 64

typedef struct Mem { struct Mem *next; size_t size, serial; int temporary; } Mem;
typedef struct Var { struct Var *next; char *name,*value; int simple,command,is_default,local,overridden; } Var;
typedef struct Recipe { struct Recipe *next; char *text; } Recipe;
typedef struct Binding {struct Binding *next;char *name,*value;int op,forced;} Binding;
typedef struct Rule { struct Rule *next; char *target,*deps,*normal_raw; Recipe *recipes,*last; Binding *bindings,*last_binding;} Rule;
typedef struct Node { struct Node *next; char *name,*resolved; int state,failed,changed; } Node;
typedef struct VPath {struct VPath *next;char *pattern,*dirs;} VPath;
typedef struct Make {
    Mem *mem; size_t used, serial; Var *vars; Rule *rules,*last,*current;
    Node *nodes; VPath *vpaths; char *search_path; char *first,*phony,*precious; int error,dry,force,silent,keep,recipe_conflict,multi_rule,delete_on_error,command_failed,call_args;
    XhResourceSet *resources;
    int progress; unsigned commands_started,succeeded,ignored_failures,planned;
} Make;
/* Opt-in diagnostics only: per-invocation state, no clock or target assumptions. */
static void progress_path(const char *key,const char *value) {
    const unsigned char *p=(const unsigned char *)value;
    fprintf(stderr," %s=\"",key);
    for(;*p;p++) {if(*p=='\\'||*p=='\"')fputc('\\',stderr);
        if(*p<32||*p==127)fprintf(stderr,"\\x%02x",(unsigned)*p);else fputc(*p,stderr);}
    fputc('"',stderr);
}
static void progress_command(Make *m,int n,char **args,int builtin,const char *target,const char *status,int code) {
    int i;const char *format="elf",*input=0,*output=0;
    if(!m->progress)return;
    for(i=2;i<=n;i++) {
        if(!strcmp(args[i],"--oformat")&&i<n)format=args[++i];
        else if(!strncmp(args[i],"--oformat=",10))format=args[i]+10;
        else if(!strcmp(args[i],"-o")&&i<n)output=args[++i];
        else if(!strcmp(args[i],"-c")&&i<n&&args[i+1][0]!='-')input=args[i+1];
    }
    fprintf(stderr,"xhccm progress: tool=%s phase=%s",args[1],builtin?"builtin":!strcmp(args[1],"xhlinker")?"link":"tool");
    if(!strcmp(args[1],"xhlinker"))fprintf(stderr," format=%s",!strcmp(format,"bin")?"binary":!strcmp(format,"elf")?"elf":!strcmp(format,"binary")?"binary":"unknown");
    fprintf(stderr," status=%s code=%d",status,code);
    if(target)progress_path("target",target);
    if(input)progress_path("input",input);if(output)progress_path("output",output);
    fputc('\n',stderr);fflush(stderr);
}
static int progress_overall(Make *m,int code) {
    if(m->progress) {
        fprintf(stderr,"xhccm progress: overall code=%d commands_started=%u succeeded=%u failed=%u ignored_failures=%u planned=%u\n",
                code,m->commands_started,m->succeeded,m->commands_started-m->succeeded,m->ignored_failures,m->planned);
        fflush(stderr);
    }return code;
}
typedef struct Auto { const char *target,*first,*all,*stem,*newer,*order,*plus; } Auto;
static void progress_begin(Make *m,int n,char **args,int builtin,const Auto *a) {
    if(m->progress){m->commands_started++;progress_command(m,n,args,builtin,a?a->target:0,"begin",0);}
}
static int fail(Make *m,const char *what,const char *detail) {
    fprintf(stderr,"xhccm make: %s%s%s\n",what,detail?": ":"",detail?detail:"");
    m->error=1; return -1;
}
static void *alloc(Make *m,size_t n) {
    Mem *p;
    if(n > XH_MAKE_MEMORY || n + sizeof(Mem) > XH_MAKE_MEMORY - m->used) {
        fail(m,"make memory budget exceeded",0); return 0;
    }
    p=(Mem *)calloc(1,sizeof(Mem)+n);
    if(!p) { fail(m,"out of memory",0); return 0; }
    p->size=n;p->serial=++m->serial;p->next=m->mem;m->mem=p;m->used+=sizeof(Mem)+n;return p+1;
}
static void release(Make *m,void *ptr,size_t n) {
    Mem **p=&m->mem,*entry;if(!ptr)return;
    entry=((Mem *)ptr)-1;while(*p&&*p!=entry)p=&(*p)->next;
    if(*p){*p=entry->next;m->used-=sizeof(Mem)+entry->size;free(entry);}(void)n;
}
static char *copy(Make *m,const char *s) {
    size_t n=strlen(s)+1; char *p;
    if(n>TEXT_LIMIT+1){fail(m,"expanded text limit (262144 bytes)",0);return 0;}
    p=(char *)alloc(m,n); if(p)memcpy(p,s,n);return p;
}
static char *trim(char *s) {
    char *e;while(isspace((unsigned char)*s))s++;e=s+strlen(s);
    while(e>s&&isspace((unsigned char)e[-1]))*--e=0;return s;
}
/* Temporary values are tracked by the same budget as the persistent graph.
 * A scope frees its own temporaries only; persistent variables survive it. */
static void *temporary(Make *m,size_t n) {
    void *p=alloc(m,n);if(p)(((Mem *)p)-1)->temporary=1;return p;
}
static void scope_end(Make *m,size_t mark,const void *keep) {
    Mem **link=&m->mem,*p;
    while((p=*link)!=0) {
        if(p->temporary&&p->serial>mark&&(void *)(p+1)!=keep) {
            *link=p->next;m->used-=sizeof(Mem)+p->size;free(p);
        }else link=&p->next;
    }
}
static int reserve(Make *m,char **text,size_t length) {
    size_t cap,old=0;char *next;
    if(m->error)return -1;
    if(length>TEXT_LIMIT)return fail(m,"expanded text limit (262144 bytes)",0);
    if(*text)old=(((Mem *)*text)-1)->size;
    if(length+1<=old)return 0;
    cap=old?old:64;
    while(cap<length+1){if(cap>(TEXT_LIMIT+1)/2){cap=TEXT_LIMIT+1;break;}cap*=2;}
    next=(char *)temporary(m,cap);if(!next)return -1;
    if(*text){memcpy(next,*text,old);release(m,*text,old);}
    *text=next;return 0;
}
static int put_value(Make *m,char **out,size_t *n,const char *s) {
    size_t len=strlen(s),offset=0;int alias=*out&&(uintptr_t)s>=(uintptr_t)*out&&(uintptr_t)s<(uintptr_t)*out+(((Mem *)*out)-1)->size;
    if(alias)offset=(size_t)(s-*out);
    if(m->error)return -1;
    if(len>TEXT_LIMIT-*n)return fail(m,"expanded text limit (262144 bytes)",0);
    if(reserve(m,out,*n+len))return -1;
    if(alias)s=*out+offset;memmove(*out+*n,s,len+1);*n+=len;return 0;
}
#define put(m,out,n,s) put_value((m),&(out),(n),(s))
#define expand(m,s,a,out,d) expand_value((m),(s),(a),&(out),(d))
static char *temp_copy(Make *m,const char *s) {
    char *p=0;size_t n=0;if(put(m,p,&n,s))return 0;return p;
}
static int word_push(Make *m,char ***items,int count,char *word) {
    size_t old=*items?(((Mem *)*items)-1)->size/sizeof(char *):0,cap;char **next;
    if(count>=WORD_LIMIT)return fail(m,"word list limit (8192 words)",0);
    if((size_t)count+2>old){cap=old?old*2:16;if(cap>WORD_LIMIT+1)cap=WORD_LIMIT+1;
        next=(char **)temporary(m,cap*sizeof(char *));if(!next)return -1;
        if(*items){memcpy(next,*items,old*sizeof(char *));release(m,*items,0);}*items=next;}
    (*items)[count]=word;(*items)[count+1]=0;return 0;
}
static Var *variable(Make *m,const char *name) {
    Var *v;for(v=m->vars;v;v=v->next)if(!strcmp(v->name,name))return v;return 0;
}
static int expand_value(Make *m,const char *s,const Auto *a,char **outp,int depth);
static int replacement_value(Make *m,char **outp,size_t *used,const char *to,const char *stem,size_t length);
#define replacement(m,out,used,to,stem,length) replacement_value(m,&(out),used,to,stem,length)
static int transform_value(Make *m,int kind,char *values[3],char **outp);
#define transform(m,kind,values,out) transform_value(m,kind,values,&(out))
static int wildcard_value(Make *m,char *patterns,char **outp);
#define wildcard(m,patterns,out) wildcard_value(m,patterns,&(out))
static int absolute_path_value(Make *m,const char *path,char **outp,char **scratchp);
#define absolute_path(m,path,out,scratch) absolute_path_value(m,path,&(out),&(scratch))
static int function_inner_value(Make *m,char *expr,const Auto *a,char **outp,int depth,char *values[3]);
#define function_inner(m,expr,a,out,depth,values) function_inner_value(m,expr,a,&(out),depth,values)
static int function_value(Make *m,char *expr,const Auto *a,char **outp,int depth);
#define function(m,expr,a,out,depth) function_value(m,expr,a,&(out),depth)
static int substitution_ref_value(Make *m,char *expr,const Auto *a,char **outp,int depth);
#define substitution_ref(m,expr,a,out,depth) substitution_ref_value(m,expr,a,&(out),depth)
static int expand_value(Make *m,const char *s,const Auto *a,char **outp,int depth);
static int substitute_value(Make *m,const char *s,const char *stem,char **outp);
#define substitute(m,s,stem,out) substitute_value(m,s,stem,&(out))
/* Find separators only at the outer level of nested make references. */
static char *separator(char *s,char wanted) {
    char close[16];int level=0;
    for(;*s;s++) {
        if(*s=='$'&&(s[1]=='('||s[1]=='{')) {if(level==16)return 0;close[level++]=s[1]=='('?')':'}';s++;}
        else if(*s=='('){if(level==16)return 0;close[level++]=')';}
        else if(level&&*s==close[level-1])level--;
        else if(!level&&*s==wanted)return s;
    }return 0;
}
static int matchword(const char *pat,const char *word,const char **stem,size_t *length) {
    const char *percent=strchr(pat,'%');size_t pre,post,n=strlen(word);
    if(!percent){*stem=word;*length=0;return !strcmp(pat,word);}
    pre=(size_t)(percent-pat);post=strlen(percent+1);
    if(n<pre+post||strncmp(pat,word,pre)||strcmp(percent+1,word+n-post))return 0;
    *stem=word+pre;*length=n-pre-post;return 1;
}
static int replacement_impl(Make *m,char **outp,size_t *used,const char *to,const char *stem,size_t length) {
    const char *p=strchr(to,'%');char *piece=temp_copy(m,"");
    if(!p)return put(m,(*outp),used,to);
    if(reserve(m,&piece,(size_t)(p-to)>length?(size_t)(p-to):length))return -1;memcpy(piece,to,(size_t)(p-to));piece[p-to]=0;
    if(put(m,(*outp),used,piece))return -1;
    memcpy(piece,stem,length);piece[length]=0;
    return put(m,(*outp),used,piece)||put(m,(*outp),used,p+1)?-1:0;
}
static int wordlist(Make *m,char *s,char ***list) {
    int count=0;while(*s){while(isspace((unsigned char)*s))s++;if(!*s)break;
        if(word_push(m,list,count,s))return -1;count++;
        while(*s&&!isspace((unsigned char)*s))s++;if(*s)*s++=0;}return count;
}
static int comparewords(const void *a,const void *b) {return strcmp(*(const char *const *)a,*(const char *const *)b);}
static int transform_impl(Make *m,int kind,char *values[3],char **outp) {
    char **items=0,**patterns=0;int count,np=0,i,j;size_t used=0;(*outp)[0]=0;
    count=wordlist(m,values[kind==10?2:kind==9?0:1],&items);if(count<0)return -1;
    if(kind==7||kind==8){np=wordlist(m,values[0],&patterns);if(np<0)return -1;}
    if(kind==9)qsort(items,(size_t)count,sizeof(*items),comparewords);
    for(i=0;i<count;i++) {
        const char *stem="";size_t length=0;int match=0;
        if(kind==9&&i&&!strcmp(items[i],items[i-1]))continue;
        if(kind==7||kind==8){for(j=0;j<np;j++)if(matchword(patterns[j],items[i],&stem,&length)){match=1;break;}if((kind==7&&!match)||(kind==8&&match))continue;}
        if(used&&put(m,(*outp),&used," "))return -1;
        if(kind==10&&matchword(values[0],items[i],&stem,&length)) {if(replacement(m,(*outp),&used,values[1],stem,length))return -1;}
        else if(put(m,(*outp),&used,items[i]))return -1;
    }return 0;
}
static int globmatch(const char *pat,const char *name) {
    const char *star=0,*retry=0;
    while(*name){if(*pat=='?'||*pat==*name){pat++;name++;}
        else if(*pat=='*'){star=pat++;retry=name;}
        else if(star){pat=star+1;name=++retry;}else return 0;}
    while(*pat=='*')pat++;return !*pat;
}
typedef struct Matches {char *storage;char **paths;size_t used;int count;} Matches;
static int addmatch(Make *m,Matches *matches,const char *path) {
    int i;size_t n=strlen(path)+1;
    for(i=0;i<matches->count;i++)if(!strcmp(matches->paths[i],path))return 0;
    (void)n;{char *saved=temp_copy(m,path);if(!saved||word_push(m,&matches->paths,matches->count,saved))return -1;}
    matches->count++;return m->error?-1:0;
}
static int wildcard_impl(Make *m,char *patterns,char **outp) {
    Matches *matches=(Matches *)alloc(m,sizeof(*matches));char **list=0;int count,i,rc=-1;size_t used=0;
    if(!matches)return -1;(*outp)[0]=0;count=wordlist(m,patterns,&list);if(count<0)goto done;
    for(i=0;i<count;i++) {
        char *pat=list[i],*slash=strrchr(pat,'/'),*base=slash?slash+1:pat;
        char *dir=temp_copy(m,""),*path=temp_copy(m,"");DIR *d;struct dirent *entry;struct stat st;
        size_t prefix=slash?(size_t)(slash-pat+1):0;
        if(!dir||!path)goto done;
        if(strpbrk(pat,"[]\\")){fail(m,"unsupported wildcard pattern",pat);goto done;}
        if(slash){if(reserve(m,&dir,prefix))goto done;memcpy(dir,pat,prefix);dir[prefix]=0;if(strpbrk(dir,"*?")){fail(m,"wildcards in directory components unsupported",pat);goto done;}}
        else strcpy(dir,".");
        if(!strpbrk(base,"*?")){if(!stat(pat,&st)&&addmatch(m,matches,pat))goto done;continue;}
        d=opendir(dir);if(!d){if(errno==ENOENT||errno==ENOTDIR)continue;fail(m,"cannot enumerate wildcard directory",dir);goto done;}
        for(;;) {
            size_t len;errno=0;entry=readdir(d);
            if(!entry){if(errno)fail(m,"error enumerating wildcard directory",dir);break;}
            if(entry->d_name[0]=='.'&&base[0]!='.')continue;
            if(!strcmp(entry->d_name,".")||!strcmp(entry->d_name,".."))continue;
            if(!globmatch(base,entry->d_name))continue;len=strlen(entry->d_name);
            if(prefix+len>=TEXT_LIMIT){fail(m,"wildcard path exceeds text limit",0);break;}
            if(reserve(m,&path,prefix+len))break;memcpy(path,pat,prefix);memcpy(path+prefix,entry->d_name,len+1);
            if(strpbrk(path," \t\r\n")){fail(m,"wildcard path with whitespace unsupported",path);break;}
            if(addmatch(m,matches,path))break;
        }
        closedir(d);if(m->error)goto done;
    }
    qsort(matches->paths,(size_t)matches->count,sizeof(char *),comparewords);
    for(i=0;i<matches->count;i++){if(i&&put(m,(*outp),&used," "))goto done;if(put(m,(*outp),&used,matches->paths[i]))goto done;}
    rc=0;
done:release(m,matches,sizeof(*matches));return rc;
}
/* Lexical absolute paths: no filesystem existence or host-only path API. */
static int absolute_path_impl(Make *m,const char *path,char **outp,char **scratchp) {
#define scratch (*scratchp)
    size_t used=0;char *p,**parts=0;int count=0,i;(*outp)[0]=0;
    if(path[0]=='/') {if(strlen(path)>=TEXT_LIMIT)return fail(m,"absolute path exceeds limit",0);if(reserve(m,&scratch,strlen(path)))return -1;strcpy(scratch,path);}
    else {if(!(reserve(m,&scratch,PATH_LIMIT-1)?0:getcwd(scratch,PATH_LIMIT)))return fail(m,"cannot read current directory",0);used=strlen(scratch);
        if(put(m,scratch,&used,"/")||put(m,scratch,&used,path))return -1;}
    for(p=scratch;*p;p++)if(*p=='\\')*p='/';
    p=scratch;while(*p){char *start;while(*p=='/')p++;if(!*p)break;start=p;while(*p&&*p!='/')p++;if(*p)*p++=0;
        if(!strcmp(start,"."))continue;if(!strcmp(start,"..")){if(count)count--;continue;}
        if(count==WORD_LIMIT)return fail(m,"too many absolute path components",0);if(word_push(m,&parts,count,start))return -1;count++;}
    used=0;if(put(m,(*outp),&used,"/"))return -1;
    for(i=0;i<count;i++){if(i&&put(m,(*outp),&used,"/"))return -1;if(put(m,(*outp),&used,parts[i]))return -1;}return 0;
}
#undef scratch
/* Builtin names take precedence in GNU call. This subset rejects them explicitly. */
static int builtin_name(const char *name) {
    const char *names[]={"strip","addprefix","addsuffix","notdir","basename","subst","filter","filter-out","sort","patsubst","wildcard","origin","error","warning","dir","suffix","word","words","if","foreach","findstring","join","value","flavor","lastword","abspath","info","call","shell","eval","file","wordlist","firstword","realpath","and","or","intcmp","let"};
    size_t i;for(i=0;i<sizeof(names)/sizeof(names[0]);i++)if(!strcmp(name,names[i]))return 1;return 0;
}
static int call_value(Make *m,char *raw,const Auto *a,char **outp,int depth) {
    char **parts,**values,*comma,*name;
    Var *locals=0,*saved=m->vars,*v;int count=0,i,slots,previous=m->call_args,rc=-1;
    if(depth>=DEPTH)return fail(m,"recursive variable expansion",raw);
    parts=(char **)temporary(m,2*(XH_MAKE_CALL_ARGS+1)*sizeof(char *));if(!parts)return -1;
    values=parts+XH_MAKE_CALL_ARGS+1;parts[0]=raw;
    while((comma=separator(parts[count],','))!=0) {
        if(count==XH_MAKE_CALL_ARGS)return fail(m,"call argument limit (64 arguments)",0);
        *comma=0;parts[++count]=comma+1;
    }
    /* Eager expansion happens before installing any of this call's bindings. */
    for(i=0;i<=count;i++){values[i]=temp_copy(m,"");if(!values[i]||expand(m,parts[i],a,values[i],depth+1))goto done;}
    name=trim(values[0]);
    if(builtin_name(name)){fail(m,"builtin call target unsupported",name);goto done;}
    slots=count>previous?count:previous;
    locals=(Var *)temporary(m,(slots+1)*sizeof(*locals));if(!locals)goto done;
    for(i=0;i<=slots;i++) {
        char number[16];snprintf(number,sizeof(number),"%d",i);
        locals[i].name=temp_copy(m,number);if(!locals[i].name)goto done;
        locals[i].value=i==0?name:i<=count?values[i]:"";
        locals[i].simple=1;locals[i].local=1;locals[i].next=m->vars;m->vars=&locals[i];
    }
    m->call_args=slots;v=variable(m,name);
    (*outp)[0]=0;
    if(!v)rc=0;
    else if(v->simple){size_t used=0;rc=put(m,(*outp),&used,v->value);}
    else rc=expand(m,v->value,a,(*outp),depth+1);
done:
    m->vars=saved;m->call_args=previous;return rc? -1:1;
}
static int function_inner_impl(Make *m,char *expr,const Auto *a,char **outp,int depth,char *values[3]) {
    char *rest=expr,*raw[3],*p;int argc=1,i,kind;size_t used=0;
    while(*rest&&!isspace((unsigned char)*rest))rest++;
    if(!*rest)return 0;*rest++=0;while(isspace((unsigned char)*rest))rest++;
    if(!strcmp(expr,"strip"))kind=1;else if(!strcmp(expr,"addprefix"))kind=2;
    else if(!strcmp(expr,"addsuffix"))kind=3;else if(!strcmp(expr,"notdir"))kind=4;
    else if(!strcmp(expr,"basename"))kind=5;else if(!strcmp(expr,"subst"))kind=6;
    else if(!strcmp(expr,"filter"))kind=7;else if(!strcmp(expr,"filter-out"))kind=8;
    else if(!strcmp(expr,"sort"))kind=9;else if(!strcmp(expr,"patsubst"))kind=10;
    else if(!strcmp(expr,"wildcard"))kind=11;else if(!strcmp(expr,"origin"))kind=12;
    else if(!strcmp(expr,"error"))kind=13;else if(!strcmp(expr,"warning"))kind=14;
    else if(!strcmp(expr,"dir"))kind=15;else if(!strcmp(expr,"suffix"))kind=16;
    else if(!strcmp(expr,"word"))kind=17;else if(!strcmp(expr,"words"))kind=18;
    else if(!strcmp(expr,"if"))kind=19;else if(!strcmp(expr,"foreach"))kind=20;
    else if(!strcmp(expr,"findstring"))kind=21;else if(!strcmp(expr,"join"))kind=22;
    else if(!strcmp(expr,"value"))kind=23;else if(!strcmp(expr,"flavor"))kind=24;
    else if(!strcmp(expr,"lastword"))kind=25;else if(!strcmp(expr,"abspath"))kind=26;
    else if(!strcmp(expr,"info"))kind=27;
    else if(!strcmp(expr,"call"))kind=28;
    else return fail(m,"unsupported make function",expr);
    if(!strcmp(expr,"call"))return call_value(m,rest,a,outp,depth);
    raw[0]=rest;
    if(kind==2||kind==3||kind==6||kind==7||kind==8||kind==10||kind==17||(kind>=19&&kind<=22)) {
        int required=kind==6||kind==10||kind==20?3:2;
        while(argc<required) {p=separator(raw[argc-1],',');if(!p)return fail(m,"missing function argument",expr);*p=0;raw[argc++]=p+1;}
    }
    if(kind==23||kind==24) {
        Var *v;(*outp)[0]=0;
        if(expand(m,raw[0],a,values[0],depth+1))return -1;
        v=variable(m,trim(values[0]));
        return put(m,(*outp),&used,kind==23?(v?v->value:""):!v?"undefined":v->simple?"simple":"recursive")?-1:1;
    }
    if(kind==19) {
        char *other=separator(raw[1],',');if(other)*other++=0;
        if(expand(m,trim(raw[0]),a,values[0],depth+1))return -1;
        (*outp)[0]=0;return expand(m,*trim(values[0])?raw[1]:other?other:"",a,(*outp),depth+1)?-1:1;
    }
    if(kind==20) {
        char **items=0,*name;Var local;int count,rc=1;
        if(expand(m,raw[0],a,values[0],depth+1)||expand(m,raw[1],a,values[1],depth+1))return -1;
        name=trim(values[0]);if(!*name||strpbrk(name," \t\r\n"))return fail(m,"foreach expects one variable name",name);
        count=wordlist(m,values[1],&items);if(count<0)return -1;
        memset(&local,0,sizeof(local));local.name=name;local.simple=1;local.local=1;local.next=m->vars;m->vars=&local;(*outp)[0]=0;
        for(i=0;i<count;i++) {
            local.value=items[i];
            if(expand(m,raw[2],a,values[2],depth+1)||(i&&put(m,(*outp),&used," "))||put(m,(*outp),&used,values[2])){rc=-1;break;}
        }
        m->vars=local.next;return rc;
    }
    for(i=0;i<argc;i++)if(expand(m,raw[i],a,values[i],depth+1))return -1;
    (*outp)[0]=0;
    if(kind==21)return put(m,(*outp),&used,strstr(values[1],values[0])?values[0]:"")?-1:1;
    if(kind==22) {
        char **left=0,**right=0;int nl=wordlist(m,values[0],&left),nr=wordlist(m,values[1],&right),count;
        if(nl<0||nr<0)return -1;count=nl>nr?nl:nr;
        for(i=0;i<count;i++){if(i&&put(m,(*outp),&used," "))return -1;if(i<nl&&put(m,(*outp),&used,left[i]))return -1;if(i<nr&&put(m,(*outp),&used,right[i]))return -1;}return 1;
    }
    if(kind==25||kind==26){char **items=0;int count=wordlist(m,values[0],&items);if(count<0)return -1;
        if(kind==25){if(count&&put(m,(*outp),&used,items[count-1]))return -1;}
        else for(i=0;i<count;i++){if(absolute_path(m,items[i],values[1],values[2]))return -1;if(i&&put(m,(*outp),&used," "))return -1;if(put(m,(*outp),&used,values[1]))return -1;}return 1;}
    if(kind==27){puts(values[0]);return 1;}
    if(kind==11)return wildcard(m,values[0],(*outp))?-1:1;
    if(kind==12){char *name=trim(values[0]);Var *v=variable(m,name);const char *origin=!v?"undefined":v->local?"automatic":v->overridden?"override":v->command?"command line":v->is_default?"default":"file";
        if(a&&*name&&!name[1]&&strchr("@<^*?|",*name))origin="automatic";
        return put(m,(*outp),&used,origin)?-1:1;}
    if(kind==13)return fail(m,"error",values[0]);
    if(kind==14){fprintf(stderr,"xhccm make: warning: %s\n",values[0]);return 1;}
    if(kind>=15) {
        char **items=0;int count=wordlist(m,values[kind==17?1:0],&items);
        if(count<0)return -1;
        if(kind==17){char *end,*index=trim(values[0]);unsigned long word;
            if(!isdigit((unsigned char)*index))return fail(m,"word index must be positive integer",index);
            errno=0;word=strtoul(index,&end,10);if(errno||*end||!word)return fail(m,"word index must be positive integer",index);
            if(word<=(unsigned long)count&&put(m,(*outp),&used,items[word-1]))return -1;
        } else if(kind==18){char number[24];snprintf(number,sizeof(number),"%d",count);if(put(m,(*outp),&used,number))return -1;}
        else for(i=0;i<count;i++) {
            char *base=strrchr(items[i],'/'),*part;
            if(kind==15){if(base){base[1]=0;part=items[i];}else part="./";}
            else {char *dot=strrchr(items[i],'.');if(!dot||(base&&dot<base))continue;part=dot;}
            if(used&&put(m,(*outp),&used," "))return -1;if(put(m,(*outp),&used,part))return -1;
        }return 1;
    }
    if(kind>=7)return transform(m,kind,values,(*outp))?-1:1;
    if(kind==6) {
        size_t from=strlen(values[0]);p=values[2];
        while(*p){char c[2]={*p,0};if(from&&!strncmp(p,values[0],from)){if(put(m,(*outp),&used,values[1]))return -1;p+=from;}else{if(put(m,(*outp),&used,c))return -1;p++;}}
        if(!from&&put(m,(*outp),&used,values[1]))return -1;
    } else {
        p=values[kind==2||kind==3?1:0];i=0;
        while(*p) {
            char *word,*end,*base,*dot;while(isspace((unsigned char)*p))p++;if(!*p)break;
            if(i++==WORD_LIMIT)return fail(m,"word list limit (8192 words)",0);
            word=p;while(*p&&!isspace((unsigned char)*p))p++;end=p;if(*p)*p++=0;
            if(kind==4){base=strrchr(word,'/');if(base)word=base+1;}
            if(kind==5){base=strrchr(word,'/');dot=strrchr(word,'.');if(dot&&(!base||dot>base))*dot=0;}
            if(used&&put(m,(*outp),&used," "))return -1;
            if(kind==2&&put(m,(*outp),&used,values[0]))return -1;
            if(put(m,(*outp),&used,word))return -1;
            if(kind==3&&put(m,(*outp),&used,values[0]))return -1;
            (void)end;
        }
    }return 1;
}
static int function_impl(Make *m,char *expr,const Auto *a,char **outp,int depth) {
    char **values;int rc;
    if(!strpbrk(expr," \t\r\n"))return 0;
    values=(char **)temporary(m,3*sizeof(char *));if(!values)return -1;values[0]=temp_copy(m,"");values[1]=temp_copy(m,"");values[2]=temp_copy(m,"");if(m->error)return -1;
    rc=function_inner(m,expr,a,(*outp),depth,values);release(m,values,3*sizeof(char *));return rc;
}
static const char *auto_value(const Auto *a,const char *name) {
    const char *value;
    if(!a||!name[0]||name[1])return 0;
    switch(name[0]) {
    case '@':value=a->target;break;case '<':value=a->first;break;
    case '^':value=a->all;break;case '*':value=a->stem;break;
    case '?':value=a->newer;break;case '|':value=a->order;break;
    case '+':value=a->plus;break;default:return 0;
    }
    return value?value:"";
}
static int substitution_ref_impl(Make *m,char *expr,const Auto *a,char **outp,int depth) {
    char *colon=separator(expr,':'),*equal;char **values;Var *v;const char *automatic;int rc=-1;
    if(!colon)return 0;*colon++=0;equal=separator(colon,'=');
    if(!equal)return fail(m,"substitution reference missing equals",0);*equal++=0;
    values=(char **)temporary(m,3*sizeof(char *));if(!values)return -1;values[0]=temp_copy(m,"");values[1]=temp_copy(m,"");values[2]=temp_copy(m,"");if(m->error)return -1;
    if(expand(m,expr,a,values[2],depth+1))goto done;
    automatic=auto_value(a,values[2]);v=automatic?0:variable(m,values[2]);
    /* Automatic paths are already expanded; literal dollars must survive. */
    if(automatic){if(reserve(m,&values[2],strlen(automatic)))goto done;strcpy(values[2],automatic);}
    else if(!v)values[2][0]=0;
    else if(v->simple){if(strlen(v->value)>TEXT_LIMIT){fail(m,"variable text exceeds limit",0);goto done;}if(reserve(m,&values[2],strlen(v->value)))goto done;strcpy(values[2],v->value);}
    else if(expand(m,v->value,a,values[2],depth+1))goto done;
    if(expand(m,colon,a,values[0],depth+1)||expand(m,equal,a,values[1],depth+1))goto done;
    if(!strchr(values[0],'%')) {
        size_t n=strlen(values[0]),r=strlen(values[1]);
        if(n+1>TEXT_LIMIT||r+1>TEXT_LIMIT){fail(m,"substitution text exceeds limit",0);goto done;}
        if(reserve(m,&values[0],n+1)||reserve(m,&values[1],r+1))goto done;memmove(values[0]+1,values[0],n+1);values[0][0]='%';
        memmove(values[1]+1,values[1],r+1);values[1][0]='%';
    }
    rc=transform(m,10,values,(*outp))?-1:1;
done:release(m,values,3*sizeof(char *));return rc;
}
static int expand_impl(Make *m,const char *s,const Auto *a,char **outp,int depth) {
    size_t n=0,iteration=m->serial;(*outp)[0]=0;
    if(depth>DEPTH)return fail(m,"recursive variable expansion",s);
    while(*s) {
        scope_end(m,iteration,*outp);
        char one[2]={0,0}; const char *value="";
        if(*s!='$') {one[0]=*s++;if(put(m,(*outp),&n,one))return -1;continue;}
        s++;
        if(*s=='$'){one[0]='$';s++;if(put(m,(*outp),&n,one))return -1;continue;}
        if(*s=='('||*s=='{') {
            char *name=temp_copy(m,""),*nested=temp_copy(m,""),close[16];size_t k=0;int level=1,fr;Var *v;
            if(!name||!nested)return -1;close[0]=*s++=='('?')':'}';
            while(*s&&level) {
                if(*s==close[level-1]){level--;if(!level){s++;break;}}
                else if(*s=='('&&close[level-1]==')') {if(level==16)return fail(m,"variable nesting limit",0);close[level++]=')';}
                else if(*s=='$'&&(s[1]=='('||s[1]=='{')) {
                    if(level==16)return fail(m,"variable nesting limit",0);
                    if(k+2>=TEXT_LIMIT+1)return fail(m,"variable expression too long",0);
                    if(reserve(m,&name,k+2))return -1;name[k++]=*s++;close[level++]=*s=='('?')':'}';
                }
                if(k+1>=TEXT_LIMIT+1)return fail(m,"variable expression too long",0);if(reserve(m,&name,k+2))return -1;name[k++]=*s++;
            }
            if(level)return fail(m,"unterminated variable reference",0);name[k]=0;
            if(a&&strlen(name)==1&&strchr("?|+",name[0])){if(put(m,(*outp),&n,name[0]=='?'?a->newer:name[0]=='|'?a->order:a->plus))return -1;continue;}
            if(a&&strlen(name)==2&&(name[0]=='@'||name[0]=='<')&&(name[1]=='D'||name[1]=='F')) {
                const char *path=name[0]=='@'?a->target:a->first,*slash=strrchr(path,'/');
                if(name[1]=='F')value=slash?slash+1:path;
                else if(!slash)value=".";
                else {size_t len=(size_t)(slash-path);if(!len)len=1;if(reserve(m,&nested,len))return -1;memcpy(nested,path,len);nested[len]=0;value=nested;}
                if(put(m,(*outp),&n,value))return -1;continue;
            }
            fr=function(m,name,a,nested,depth);if(fr<0)return -1;
            if(fr){if(put(m,(*outp),&n,nested))return -1;continue;}
            fr=substitution_ref(m,name,a,nested,depth);if(fr<0)return -1;
            if(fr){if(put(m,(*outp),&n,nested))return -1;continue;}
            if(strchr(name,':'))return fail(m,"unsupported variable expression",name);
            if(strchr(name,'$')){if(expand(m,name,a,nested,depth+1))return -1;v=variable(m,nested);}else v=variable(m,name);
            if(v) {if(v->simple)value=v->value;else {if(expand(m,v->value,a,nested,depth+1))return -1;value=nested;}}
            if(put(m,(*outp),&n,value))return -1;
        } else {
            char name[2]={*s,0};Var *v;
            switch(*s) {
            case '@':value=a?a->target:"";break;case '<':value=a?a->first:"";break;
            case '^':value=a?a->all:"";break;case '*':value=a?a->stem:"";break;
            case '?':value=a?a->newer:"";break;case '|':value=a?a->order:"";break;
            case '+':value=a?a->plus:"";break;
            case 0:return fail(m,"trailing dollar",0);
            default:v=variable(m,name);if(v) {char *nested=temp_copy(m,"");if(v->simple){if(put(m,(*outp),&n,v->value))return -1;}else {if(expand(m,v->value,a,nested,depth+1))return -1;if(put(m,(*outp),&n,nested))return -1;}}s++;continue;
            }
            s++;if(put(m,(*outp),&n,value))return -1;
        }
    }return 0;
}
static int setvar_scoped(Make *m,char *name,const char *value,int op,int command);
static int setvar(Make *m,char *name,const char *value,int op,int command) {size_t mark=m->serial;int rc=setvar_scoped(m,name,value,op,command);scope_end(m,mark,0);return rc;}
static int setvar_scoped(Make *m,char *name,const char *value,int op,int command) {
    int forced=command==2;if(forced)command=0;
    Var *v=variable(m,name);char *text=temp_copy(m,"");size_t n=0;
    if(!*name)return fail(m,"empty variable name",0);
    if(v&&(op=='?'||(!forced&&(v->overridden||(v->command&&!command)))))return 0;
    if(op==':'||(op=='+'&&v&&v->simple)) {if(expand(m,value,0,text,0))return -1;value=text;}
    {char *next,*old=v?v->value:0;
     if(op=='+'&&v) {char *joined=temp_copy(m,"");if(!joined)return -1;joined[0]=0;if(put(m,joined,&n,v->value)||(*v->value&&put(m,joined,&n," "))||put(m,joined,&n,value))return -1;next=copy(m,joined);}
     else next=copy(m,value);
     if(!next)return -1;
     if(!v){v=(Var *)alloc(m,sizeof(*v));if(!v){release(m,next,strlen(next)+1);return -1;}
        v->name=copy(m,name);if(!v->name){release(m,v,sizeof(*v));release(m,next,strlen(next)+1);return -1;}v->next=m->vars;m->vars=v;}
     v->value=next;if(op!='+'||!old)v->simple=op==':';
     if(old)release(m,old,strlen(old)+1);
    }
    v->command=command;v->is_default=0;v->overridden=forced;return v->value&&v->name?0:-1;
}
/* Split shell-like quoting only. No expansion, shell syntax, or subprocess. */
static int words(Make *m,char *s,char ***v,int commands) {
    int n=0;char *p=s,*w=s;
    while(*p) {
        int quote=0;while(isspace((unsigned char)*p))p++;if(!*p)break;
        if(word_push(m,v,n,w))return -1;n++;
        while(*p&&(quote||!isspace((unsigned char)*p))) {
            char c=*p++;
            if(c=='\\'&&*p) {*w++=*p++;continue;}
            if(c=='\''||c=='"') {if(!quote){quote=c;continue;}if(quote==c){quote=0;continue;}}
            if(commands&&strchr(";&|<>`",c))return fail(m,"unsupported shell operator",0);
            *w++=c;
        }
        if(quote)return fail(m,"unterminated quote",0);
        while(isspace((unsigned char)*p))p++;*w++=0;
    }
    return n;
}
/* Search lists deliberately use POSIX colon/whitespace separators, not shell quoting. */
static int search_dirs(Make *m,char *text,char ***dirs) {
    char *p=text;int n=0;
    while(*p){char *start;while(*p==':'||isspace((unsigned char)*p))p++;if(!*p)break;
        start=p;while(*p&&*p!=':'&&!isspace((unsigned char)*p)) {
            if(*p=='\\'||*p=='\''||*p=='"')return fail(m,"quoted or escaped search directories unsupported",text);p++;
        }
        if(*p)*p++=0;if(word_push(m,dirs,n++,start))return -1;
    }return n;
}
static int vpath_directive(Make *m,const char *text) {
    char *expanded=temp_copy(m,""),*pat,*dirs,*p,**items=0;VPath **link=&m->vpaths,*entry;int count;
    if(expand(m,text,0,expanded,0))return -1;
    pat=trim(expanded);p=pat;while(*p&&!isspace((unsigned char)*p))p++;if(*p)*p++=0;dirs=trim(p);
    if(strchr(pat,'\\')||(strchr(pat,'%')&&strchr(strchr(pat,'%')+1,'%')))return fail(m,"unsupported vpath pattern",pat);
    if(!*pat||!*dirs) {
        while((entry=*link)!=0){if(!*pat||!strcmp(entry->pattern,pat)){*link=entry->next;release(m,entry->pattern,0);release(m,entry->dirs,0);release(m,entry,0);}else link=&entry->next;}
        return 0;
    }
    {char *check=temp_copy(m,dirs);if(!check)return -1;count=search_dirs(m,check,&items);if(count<0)return -1;}
    entry=(VPath *)alloc(m,sizeof(*entry));if(!entry)return -1;entry->pattern=copy(m,pat);entry->dirs=copy(m,dirs);if(m->error)return -1;
    while(*link)link=&(*link)->next;*link=entry;return 0;
}
static int assignment(Make *m,char *s,int command) {
    char *eq=strchr(s,'='),*name,*val;int op='=';
    if(!eq)return 0;
    /* An equals in prerequisites/recipe text is not a variable definition. */
    if(strchr(s,':')&&strchr(s,':')<eq&&strchr(s,':')!=eq-1)return 0;
    if(eq>s&&strchr(":?+",eq[-1]))op=*--eq;
    val=strchr(eq,'=')+1;*eq=0;name=trim(s);
    if(strchr(name,' ')||strchr(name,'\t'))return fail(m,"unsupported assignment",name);
    if(setvar(m,name,trim(val),op,command))return -1;return 1;
}
static int undefine_scoped(Make *m,char *name,int forced);
static int undefine(Make *m,char *name,int forced) {size_t mark=m->serial;int rc=undefine_scoped(m,name,forced);scope_end(m,mark,0);return rc;}
static int undefine_scoped(Make *m,char *name,int forced) {
    char *expanded=temp_copy(m,"");Var **link=&m->vars,*v;
    if(expand(m,trim(name),0,expanded,0))return -1;
    name=trim(expanded);if(!*name||strpbrk(name," \t\r\n"))return fail(m,"undefine expects one variable name",name);
    while(*link&&strcmp((*link)->name,name))link=&(*link)->next;v=*link;
    if(!v||(!forced&&(v->command||v->overridden)))return 0;
    *link=v->next;release(m,v->name,strlen(v->name)+1);release(m,v->value,strlen(v->value)+1);release(m,v,sizeof(*v));return 0;
}
static int readline_mode(Make *m,char **line,FILE *f,int *line_no,int defining) {
    size_t n=0;int c,any=0,fold=0;if(reserve(m,line,0))return 0;(*line)[0]=0;
    while((c=fgetc(f))!=EOF){char one[2]={(char)c,0};any=1;
        if(c=='\n'){(*line_no)++;if(n&&(*line)[n-1]=='\r')(*line)[--n]=0;
            if(n&&(*line)[n-1]=='\\'){
                if(defining){size_t slashes=0;while(slashes<n&&(*line)[n-slashes-1]=='\\')slashes++;
                    if(!(slashes&1))break;
                    n-=slashes;if(slashes==1)while(n&&((*line)[n-1]==' '||(*line)[n-1]=='\t'))n--;
                    n+=slashes/2;(*line)[n]=0;one[0]=' ';if(put(m,*line,&n,one))return 0;fold=1;}
                else (*line)[n-1]=' ';continue;}break;}
        if(defining&&fold&&(c==' '||c=='\t'))continue;fold=0;
        if(put(m,*line,&n,one))return 0;
    }return any;
}
static int readline(Make *m,char **line,FILE *f,int *line_no) {return readline_mode(m,line,f,line_no,0);}
static int directive(const char *s,const char *name) {
    size_t n=strlen(name);return !strncmp(s,name,n)&&(!s[n]||isspace((unsigned char)s[n]));
}
/* Body input is deliberately not trimmed or comment-stripped. Nested defines
 * remain literal text for a possible future eval implementation. */
static int define_body(Make *m,FILE *f,int *line_no,char *header,int active,int forced) {
    char *body=temp_copy(m,""),*line=temp_copy(m,""),*name=temp_copy(m,""),*eq;
    size_t used=0;int nesting=1,op='=';
    if(!body||!line||!name)return -1;
    header=trim(header);eq=active?separator(header,'='):0;
    if(active&&eq){char *end=eq;if(end>header&&strchr(":+?",end[-1]))op=*--end;*end=0;
        if(*trim(eq+1))return fail(m,"unsupported define operator suffix",eq+1);}
    else if(active&&strpbrk(header,":+?!"))return fail(m,"unsupported define operator",header);
    if(active&&strpbrk(header,"=:!+?"))return fail(m,"unsupported define operator",header);
    if(active&&expand(m,trim(header),0,name,0))return -1;
    while(readline_mode(m,&line,f,line_no,1)) {
        char *start=line;while(*start==' ')start++;
        if(*start!='\t') {
            if(directive(start,"define")) {
                if(++nesting>DEPTH)return fail(m,"define nesting limit (32)",0);
            } else if(directive(start,"endef")) {
                if(!--nesting) {
                    if(*trim(start+5)&&*trim(start+5)!='#')return fail(m,"unexpected endef suffix",start+5);
                    if(used)body[--used]=0;
                    if(!active)return 0;
                    if(op==':') {
                        char *value=temp_copy(m,"");Var *v;int blocked;
                        if(!value||expand(m,body,0,value,0))return -1;
                        v=variable(m,trim(name));blocked=v&&!forced&&(v->overridden||v->command);
                        if(setvar(m,trim(name),value,'=',forced?2:0))return -1;
                        if(!blocked){v=variable(m,trim(name));if(v)v->simple=1;}return 0;
                    }
                    return setvar(m,trim(name),body,op,forced?2:0);
                }
            }
        }
        if(put(m,body,&used,line)||put(m,body,&used,"\n"))return -1;
    }
    return m->error?-1:fail(m,"missing endef",header);
}
typedef struct Condition {int parent,match,had_else;} Condition;
static int condition_scoped(Make *m,char *s,Condition *stack,int *count,int *active);
static int condition(Make *m,char *s,Condition *stack,int *count,int *active) {size_t mark=m->serial;int rc=condition_scoped(m,s,stack,count,active);scope_end(m,mark,0);return rc;}
static int condition_scoped(Make *m,char *s,Condition *stack,int *count,int *active) {
    char *arg=s;int kind=0,match=0;
    {const char *names[]={"ifeq","ifneq","ifdef","ifndef","else","endif"};int j;
     for(j=0;j<6;j++){size_t len=strlen(names[j]);if(!strncmp(s,names[j],len)&&(!s[len]||isspace((unsigned char)s[len])))break;}
     if(j==6)return 0;}
    while(*arg&&!isspace((unsigned char)*arg))arg++;
    if(*arg)*arg++=0;arg=trim(arg);
    if(!strcmp(s,"ifeq"))kind=1;else if(!strcmp(s,"ifneq"))kind=2;
    else if(!strcmp(s,"ifdef"))kind=3;else if(!strcmp(s,"ifndef"))kind=4;
    else if(!strcmp(s,"else"))kind=5;else if(!strcmp(s,"endif"))kind=6;else return 0;
    if(kind>=5) {
        Condition *c;if(!*count)return fail(m,"unmatched conditional",s);
        c=&stack[*count-1];
        if(kind==6){if(*arg)return fail(m,"unsupported conditional suffix",arg);*active=c->parent;(*count)--;return 1;}
        if(c->had_else)return fail(m,"duplicate else",0);
        if(!*arg){c->had_else=1;*active=c->parent&&!c->match;return 1;}
        if((strncmp(arg,"ifeq",4)||!isspace((unsigned char)arg[4]))&&(strncmp(arg,"ifneq",5)||!isspace((unsigned char)arg[5])))return fail(m,"unsupported conditional suffix",arg);
        {int eligible=c->parent&&!c->match,temporary=0,result=eligible;Condition single[8];
         if(condition(m,arg,single,&temporary,&result)<0)return -1;
         *active=result;if(result)c->match=1;}return 1;
    }
    if(*count==8)return fail(m,"conditional nesting limit",0);
    if(*active) {
        char *expanded=temp_copy(m,"");
        if(kind<=2) {
            char *comma,*end;char *lhs=temp_copy(m,""),*rhs=temp_copy(m,"");size_t len=strlen(arg);
            if(*arg=='\''||*arg=='"') {
                char quote=*arg++;end=arg;while(*arg&&*arg!=quote)arg++;
                if(!*arg)return fail(m,"unterminated quoted conditional",s);*arg++=0;arg=trim(arg);
                if(*arg!='\''&&*arg!='"')return fail(m,"conditional expects two quoted arguments",s);
                quote=*arg++;comma=arg;while(*arg&&*arg!=quote)arg++;
                if(!*arg)return fail(m,"unterminated quoted conditional",s);*arg++=0;
                if(*trim(arg))return fail(m,"extra quoted conditional arguments",s);
            } else {
                if(len<3||*arg!='('||arg[len-1]!=')')return fail(m,"conditional expects (left,right) or quoted arguments",s);
                arg[len-1]=0;arg++;comma=separator(arg,',');if(!comma)return fail(m,"conditional missing comma",s);*comma++=0;
                end=trim(arg);comma=trim(comma);
            }
            if(expand(m,end,0,lhs,0)||expand(m,comma,0,rhs,0))return -1;
            match=!strcmp(lhs,rhs);if(kind==2)match=!match;
        } else {
            Var *v;if(expand(m,arg,0,expanded,0))return -1;
            if(!*expanded||strpbrk(expanded," \t"))return fail(m,"conditional expects variable name",arg);
            v=variable(m,expanded);match=v&&*v->value;if(kind==4)match=!match;
        }
    }
    stack[*count].parent=*active;stack[*count].match=match;stack[*count].had_else=0;(*count)++;
    *active=*active&&match;return 1;
}
typedef struct MergeDeps {char *old,*added,*result;char **names;unsigned char normal[WORD_LIMIT];int count;} MergeDeps;
static int append_raw_scoped(Make *m,Rule *rule,const char *text);
static int append_raw(Make *m,Rule *rule,const char *text) {size_t mark=m->serial;int rc=append_raw_scoped(m,rule,text);scope_end(m,mark,0);return rc;}
static int append_raw_scoped(Make *m,Rule *rule,const char *text) {
    char *buffer=temp_copy(m,""),*input=temp_copy(m,""),**args=0,*bar;size_t used=0;int n,i;
    if(!buffer)return -1;buffer[0]=0;if(rule->normal_raw&&put(m,buffer,&used,rule->normal_raw))return -1;
    if(reserve(m,&input,strlen(text)))return -1;strcpy(input,text);bar=separator(input,'|');if(bar)*bar=0;n=words(m,input,&args,0);if(n<0)return -1;
    for(i=0;i<n;i++){const char *p;if(used&&put(m,buffer,&used," "))return -1;if(put(m,buffer,&used,"\""))return -1;
        for(p=args[i];*p;p++){char c[2]={*p,0};if((*p=='"'||*p=='\\')&&put(m,buffer,&used,"\\"))return -1;if(put(m,buffer,&used,c))return -1;}
        if(put(m,buffer,&used,"\""))return -1;}
    {char *raw=copy(m,buffer);if(!raw)return -1;if(rule->normal_raw)release(m,rule->normal_raw,strlen(rule->normal_raw)+1);rule->normal_raw=raw;}return 0;
}
static int merge_dependencies_scoped(Make *m,Rule *rule,const char *text);
static int merge_dependencies(Make *m,Rule *rule,const char *text) {size_t mark=m->serial;int rc=merge_dependencies_scoped(m,rule,text);scope_end(m,mark,0);return rc;}
static int merge_dependencies_scoped(Make *m,Rule *rule,const char *text) {
    MergeDeps *d=(MergeDeps *)alloc(m,sizeof(*d));char *sets[2];int k,i,j,rc=-1;size_t used=0;
    if(!d)return -1;d->old=temp_copy(m,rule->deps?rule->deps:"");d->added=temp_copy(m,text);d->result=temp_copy(m,"");if(!d->old||!d->added||!d->result)goto done;sets[0]=d->old;sets[1]=d->added;
    for(k=0;k<2;k++) {
        char *part=sets[k],*bar=separator(part,'|'),**args=0;int count,phase;
        if(bar){*bar++=0;if(separator(bar,'|')){fail(m,"multiple order-only separators",0);goto done;}}
        for(phase=0;phase<2;phase++) {
            if(phase&&!bar)break;count=words(m,phase?bar:part,&args,0);if(count<0)goto done;
            for(i=0;i<count;i++) {
                for(j=0;j<d->count;j++)if(!strcmp(d->names[j],args[i]))break;
                if(j==d->count){if(j==WORD_LIMIT){fail(m,"too many merged prerequisites",0);goto done;}if(word_push(m,&d->names,d->count,args[i]))goto done;d->count++;}
                if(!phase)d->normal[j]=1;
            }
        }
    }
    for(k=1;k>=0;k--) {
        int any=0;for(i=0;i<d->count;i++)if(d->normal[i]==k)any=1;
        if(!k&&any&&put(m,d->result,&used," |"))goto done;
        for(i=0;i<d->count;i++)if(d->normal[i]==k) {
            if(used&&put(m,d->result,&used," "))goto done;
            /* Canonical quoting keeps prerequisite spaces intact. */
            if(put(m,d->result,&used,"\""))goto done;
            {const char *p=d->names[i];for(;*p;p++){char c[2]={*p,0};if((*p=='"'||*p=='\\')&&put(m,d->result,&used,"\\"))goto done;if(put(m,d->result,&used,c))goto done;}}
            if(put(m,d->result,&used,"\""))goto done;
        }
    }
    {char *merged=copy(m,d->result);if(!merged)goto done;if(rule->deps)release(m,rule->deps,strlen(rule->deps)+1);rule->deps=merged;}
    if(append_raw(m,rule,text))goto done;
    rc=0;
done:release(m,d,sizeof(*d));return rc;
}
static Rule *explicit_rule(Make *m,const char *target) {
    Rule *r;for(r=m->rules;r;r=r->next)if(!strcmp(r->target,target))return r;
    r=(Rule *)alloc(m,sizeof(*r));if(!r)return 0;r->target=copy(m,target);r->deps=copy(m,"");if(!r->target||!r->deps)return 0;
    if(m->last)m->last->next=r;else m->rules=r;m->last=r;return r;
}
static int target_assignment_scoped(Make *m,char *target,char *text);
static int target_assignment(Make *m,char *target,char *text) {size_t mark=m->serial;int rc=target_assignment_scoped(m,target,text);scope_end(m,mark,0);return rc;}
static int target_assignment_scoped(Make *m,char *target,char *text) {
    char *eq=separator(text,'='),*name,*value,**names=0;int forced=0,op='=',n;Rule *r;Binding *b;
    if(!eq)return 0;
    if(!strncmp(text,"override",8)&&isspace((unsigned char)text[8])){forced=1;text=trim(text+8);eq=separator(text,'=');}
    if(!eq)return fail(m,"target assignment needs equals",0);
    if(eq>text&&strchr(":?+",eq[-1]))op=*--eq;
    value=strchr(eq,'=')+1;*eq=0;name=trim(text);value=trim(value);
    if(!*name||strpbrk(name," \t\r\n"))return fail(m,"invalid target variable name",name);
    if(!strcmp(name,"VPATH")||!strcmp(name,"GPATH"))return fail(m,"target-specific directory search unsupported",name);
    n=words(m,target,&names,0);if(n!=1)return fail(m,"target variables require one target",0);
    {char *percent=strchr(names[0],'%');if(percent&&strchr(percent+1,'%'))return fail(m,"multiple percent signs in variable pattern",names[0]);}
    r=explicit_rule(m,names[0]);if(!r)return -1;
    b=(Binding *)alloc(m,sizeof(*b));if(!b)return -1;b->name=copy(m,name);b->op=op;b->forced=forced;
    if(op==':'){char *expanded=temp_copy(m,"");if(expand(m,value,0,expanded,0))return -1;b->value=copy(m,expanded);}else b->value=copy(m,value);
    if(!b->name||!b->value)return -1;
    if(r->last_binding)r->last_binding->next=b;else r->bindings=b;r->last_binding=b;
    m->current=0;m->multi_rule=0;m->recipe_conflict=0;return 1;
}
static int parse_scoped(Make *m,const char *path,int optional,int depth);
static int parse(Make *m,const char *path,int optional,int depth) {size_t mark=m->serial;int rc=parse_scoped(m,path,optional,depth);scope_end(m,mark,0);return rc;}
static int parse_scoped(Make *m,const char *path,int optional,int depth) {
    FILE *f;char *line=temp_copy(m,"");int line_no=0,ncond=0,active=1,group_count=0;Condition conditions[8];Rule **group=0;size_t *group_raw_start=0;int recipe_started=0;
    if(!line)return -1;
    if(depth>8)return fail(m,"include nesting/cycle limit",path);

    f=fopen(path,"r");if(!f){if(optional&&errno==ENOENT)return 0;return fail(m,"cannot read makefile",path);}
    {Var *v=variable(m,"MAKEFILE_LIST");char *list=temp_copy(m,"");size_t used=0;if(!list){fclose(f);return -1;}list[0]=0;
     if((v&&put(m,list,&used,v->value))||(used&&put(m,list,&used," "))||put(m,list,&used,path)){fclose(f);return -1;}
     if(setvar(m,"MAKEFILE_LIST",list,':',2)){fclose(f);return -1;}
     v=variable(m,"MAKEFILE_LIST");v->overridden=0;v->command=0;}
    {size_t line_mark=m->serial;
    while((scope_end(m,line_mark,line),readline(m,&line,f,&line_no))) {
        size_t len=strlen(line);char *s,*colon;int recipe=line[0]=='\t',ar;
        if(m->error)break;
        if(recipe) {
            Recipe *r;int j;if(!active)continue;
            if(m->recipe_conflict){fail(m,"conflicting recipes for target",m->current?m->current->target:path);break;}
            if(!m->current){fail(m,"recipe without a target",path);break;}
            if(!recipe_started){for(j=0;j<group_count;j++) {
                Rule *gr=group[j];size_t start=group_raw_start[j];
                if(start&&gr->normal_raw&&strlen(gr->normal_raw)>start){char *rotated=temp_copy(m,"");size_t z=0;if(!rotated)break;rotated[0]=0;
                    if(put(m,rotated,&z,gr->normal_raw+start+1)||put(m,rotated,&z," "))break;
                    {char saved=gr->normal_raw[start];gr->normal_raw[start]=0;if(put(m,rotated,&z,gr->normal_raw)){gr->normal_raw[start]=saved;break;}gr->normal_raw[start]=saved;}
                    {char *raw=copy(m,rotated);if(!raw)break;release(m,gr->normal_raw,strlen(gr->normal_raw)+1);gr->normal_raw=raw;}
                }
            }recipe_started=1;if(m->error)break;}
            s=line+1;len=strlen(s);while(len&&(s[len-1]=='\n'||s[len-1]=='\r'))s[--len]=0;
            r=(Recipe *)alloc(m,sizeof(*r));if(!r)break;r->text=copy(m,s);if(!r->text)break;
            if(m->current->last)m->current->last->next=r;
            for(j=0;j<group_count;j++){if(!group[j]->recipes)group[j]->recipes=r;group[j]->last=r;}
            continue;
        }
        { char *p=line;int escaped=0;while(*p){if(*p=='#'&&!escaped){*p=0;break;}escaped=*p=='\\'&&!escaped;p++;} }
        s=trim(line);if(!*s)continue;
        {char *head=s;int forced=0;
         if(directive(head,"override")){head=trim(head+8);forced=1;}
         if(directive(head,"define")){if(define_body(m,f,&line_no,head+6,active,forced))break;m->current=0;continue;}
         if(directive(head,"endef")){fail(m,"stray endef",path);break;}}
        ar=condition(m,s,conditions,&ncond,&active);if(ar<0)break;if(ar)continue;
        if(!active)continue;
        if(*s=='$'&&!separator(s,':')&&!separator(s,'=')){char *expanded=temp_copy(m,"");if(expand(m,s,0,expanded,0))break;if(!*trim(expanded))continue;fail(m,"unsupported expanded makefile statement",expanded);break;}
        if(!strncmp(s,"override",8)&&(!s[8]||isspace((unsigned char)s[8]))) {
            s=trim(s+8);
            if(!strncmp(s,"undefine",8)&&(!s[8]||isspace((unsigned char)s[8]))) {if(undefine(m,s+8,1))break;}
            else {ar=assignment(m,s,2);if(ar<0)break;if(!ar){fail(m,"override expects assignment or undefine",s);break;}}
            m->current=0;continue;
        }
        if(!strncmp(s,"undefine",8)&&(!s[8]||isspace((unsigned char)s[8]))) {if(undefine(m,s+8,0))break;m->current=0;continue;}
        if(!strncmp(s,"vpath",5)&&(!s[5]||isspace((unsigned char)s[5]))&&(*trim(s+5)!='=')&&!(strchr(":?+",*trim(s+5))&&trim(s+5)[0]&&trim(s+5)[1]=='=')) {if(vpath_directive(m,s+5))break;m->current=0;m->multi_rule=0;m->recipe_conflict=0;continue;}
        ar=assignment(m,s,0);if(ar<0)break;if(ar){m->current=0;continue;}
        if(!strncmp(s,"include ",8)||!strncmp(s,"-include ",9)||!strncmp(s,"sinclude ",9)) {
            int opt=*s!='i',n,i;char *expanded=temp_copy(m,""),**args=0;s+=opt?9:8;
            if(expand(m,s,0,expanded,0))break;n=words(m,expanded,&args,0);if(n<0)break;
            for(i=0;i<n;i++)if(parse(m,args[i],opt,depth+1))break;
            if(m->error)break;m->current=0;continue;
        }
        colon=separator(s,':');if(!colon){fail(m,"unsupported makefile statement",s);break;}
        *colon++=0;
        {char *target=temp_copy(m,""),*deps=temp_copy(m,""),**ts=0;int n,i;Rule *r;
            if(expand(m,trim(s),0,target,0))break;
            ar=target_assignment(m,target,trim(colon));if(ar<0)break;if(ar)continue;
            if(expand(m,trim(colon),0,deps,0))break;
            if(strchr(deps,';')||strchr(deps,':')){fail(m,"unsupported rule syntax",deps);break;}
            if(!strcmp(target,".DELETE_ON_ERROR")){if(*trim(deps)){fail(m,".DELETE_ON_ERROR requires no prerequisites",0);break;}m->delete_on_error=1;m->current=0;continue;}
            if(!strcmp(target,".PRECIOUS")){char *merged=temp_copy(m,"");size_t z=0;if(!merged)break;merged[0]=0;if(m->precious&&(put(m,merged,&z,m->precious)||put(m,merged,&z," ")))break;if(put(m,merged,&z,deps))break;{char *next=copy(m,merged);if(!next)break;release(m,m->precious,0);m->precious=next;}m->current=0;continue;}
            if(!strcmp(target,".PHONY")) {char *merged=temp_copy(m,"");size_t z=0;if(!merged)break;merged[0]=0;if(m->phony&&(put(m,merged,&z,m->phony)||put(m,merged,&z," ")))break;if(put(m,merged,&z,deps))break;{char *next=copy(m,merged);if(!next)break;release(m,m->phony,0);m->phony=next;}m->current=0;continue;}
            if(strchr(target,'&')){fail(m,"grouped targets unsupported",0);break;}
            n=words(m,target,&ts,0);if(n<=0){fail(m,"rule needs a target",0);break;}
            release(m,group,0);release(m,group_raw_start,0);group=(Rule **)alloc(m,(size_t)n*sizeof(*group));group_raw_start=(size_t *)alloc(m,(size_t)n*sizeof(*group_raw_start));if(!group||!group_raw_start)break;
            m->multi_rule=n>1;m->recipe_conflict=0;m->current=0;group_count=0;recipe_started=0;
            for(i=0;i<n;i++) {
                if(n>1&&strchr(ts[i],'%')){fail(m,"multiple pattern targets unsupported",0);break;}
                r=0;if(!strchr(ts[i],'%'))for(r=m->rules;r;r=r->next)if(!strcmp(r->target,ts[i]))break;
                if(!r){r=(Rule *)alloc(m,sizeof(*r));if(!r)break;r->target=copy(m,ts[i]);if(!r->target)break;
                    if(m->last)m->last->next=r;else m->rules=r;m->last=r;}
                {int j;for(j=0;j<group_count;j++)if(group[j]==r)break;
                 if(j==group_count){group_raw_start[group_count]=r->normal_raw?strlen(r->normal_raw):0;group[group_count++]=r;
                    if(merge_dependencies(m,r,deps))break;}}
                if(!m->current)m->current=r;
                if(r->recipes)m->recipe_conflict=1;
                if(!m->first&&r->target[0]!='.'&&!strchr(r->target,'%'))m->first=r->target;
            }
            if(m->error)break;
        }
    }
    }
    if(ncond&&!m->error)fail(m,"unterminated conditional",path);
    release(m,group,0);release(m,group_raw_start,0);if(ferror(f))fail(m,"error reading makefile",path);fclose(f);(void)line_no;return m->error?-1:0;
}
static int exists(const char *path,struct stat *st){return stat(path,st)==0;}
static int isphony(Make *m,const char *name) {
    const char *p=m->phony?m->phony:"";size_t len=strlen(name);
    while(*p){while(isspace((unsigned char)*p))p++;if(!strncmp(p,name,len)&&(!p[len]||isspace((unsigned char)p[len])))return 1;while(*p&&!isspace((unsigned char)*p))p++;}return 0;
}
static Rule *find_explicit(Make *m,const char *name) {
    Rule *r;for(r=m->rules;r;r=r->next)if(!strchr(r->target,'%')&&!strcmp(r->target,name))return r;return 0;
}
/* Returned paths are temporary; committed Nodes always own their copy. */
static char *resolve_file(Make *m,const char *name,struct stat *st) {
    VPath *v;char *path=0,*list=0,**dirs=0;int pass,n,i;size_t used;const char *stem;size_t length;
    if(isphony(m,name))return 0;
    if(!stat(name,st))return temp_copy(m,name);
    if(errno!=ENOENT&&errno!=ENOTDIR){fail(m,"cannot stat path",name);return 0;}
    if(name[0]=='/')return 0;
    for(pass=0;pass<2;pass++) {
        v=pass?0:m->vpaths;
        do {
            if(!pass){if(!v)break;if(!matchword(v->pattern,name,&stem,&length)){v=v->next;continue;}list=temp_copy(m,v->dirs);}
            else {if(!m->search_path)break;list=temp_copy(m,m->search_path);if(!list)return 0;}
            if(!list)return 0;dirs=0;n=search_dirs(m,list,&dirs);if(n<0)return 0;
            for(i=0;i<n;i++) {used=0;if(put(m,path,&used,dirs[i])||put(m,path,&used,"/")||put(m,path,&used,name))return 0;
                if(!stat(path,st)){if(!S_ISDIR(st->st_mode))return path;}
                else if(errno!=ENOENT&&errno!=ENOTDIR){fail(m,"cannot stat search path",path);return 0;}
            }
            if(!pass)v=v->next;
        }while(!pass&&v);
    }return 0;
}
typedef struct Probe {const char *name;const struct Probe *parent;} Probe;
static int available(Make *m,const char *name,const Probe *parent,int depth) {
    struct stat st;Rule *r;Node *node;const Probe *p;Probe here;char *deps=0,**items=0,*bar;int n,i,ok=1;size_t mark=m->serial;
    if(depth>DEPTH)return 0;
    for(node=m->nodes;node;node=node->next)if(node->state==2&&!node->failed&&!strcmp(node->name,name))return 1;
    for(p=parent;p;p=p->parent)if(!strcmp(p->name,name))return 0;
    if(resolve_file(m,name,&st)){scope_end(m,mark,0);return 1;}
    if(m->error){scope_end(m,mark,0);return 0;}
    if(isphony(m,name)){scope_end(m,mark,0);return 1;}
    r=find_explicit(m,name);if(!r||(!r->recipes&&!r->normal_raw)){scope_end(m,mark,0);return 0;}
    here.name=name;here.parent=parent;deps=temp_copy(m,r->deps?r->deps:"");if(!deps){scope_end(m,mark,0);return 0;}
    bar=separator(deps,'|');if(bar)*bar=' ';n=words(m,deps,&items,0);if(n<0)ok=0;
    for(i=0;i<n&&ok;i++)if(!available(m,items[i],&here,depth+1))ok=0;
    scope_end(m,mark,0);return ok;
}
static int candidate_available(Make *m,char *deps) {
    char *text=temp_copy(m,deps),*bar;char **items=0;int n,i;
    if(!text)return 0;bar=separator(text,'|');if(bar)*bar=' ';n=words(m,text,&items,0);if(n<0)return 0;
    for(i=0;i<n;i++)if(!available(m,items[i],0,0))return 0;return 1;
}
static Node *find_node(Make *m,const char *name) {Node *n;for(n=m->nodes;n;n=n->next)if(!strcmp(n->name,name))return n;return 0;}
static const char *node_path(Make *m,const char *name) {Node *n=find_node(m,name);return n&&n->resolved?n->resolved:name;}
/* Trusted build-plan intent, not authentication: each per-TU contract MUST bind
 * source identity, exact module/ABI, effective flags and codegen resources.
 * Grammar: XHREUSE1 LF, then target TAB contract64 TAB receipt-path LF.
 * POSIX paths <=511 bytes; 512 records; 256 KiB total; no blank/comment lines.
 * All plan storage uses make's live heap ledger. Verification adds at most one
 * core receipt context (256 KiB requested heap) alongside resources + graph;
 * core frees it before returning, and before any compiler recipe can run. */
#define REUSE_RECORD_MAX 512u
#define REUSE_BYTE_MAX (256u * 1024u)
typedef struct Reuse {struct Reuse *next;char *target,*contract,*receipt;} Reuse;
static int reuse_utf8(const unsigned char *p) {
    while(*p) {
        uint32_t c;unsigned n,i;
        if(*p<0x80){p++;continue;}
        if(*p>=0xc2&&*p<=0xdf){c=*p&31;n=1;}
        else if(*p>=0xe0&&*p<=0xef){c=*p&15;n=2;}
        else if(*p>=0xf0&&*p<=0xf4){c=*p&7;n=3;}else return 0;
        p++;for(i=0;i<n;i++){if((*p&0xc0)!=0x80)return 0;c=(c<<6)|(*p++&63);}
        if((n==1&&c<0x80)||(n==2&&c<0x800)||(n==3&&c<0x10000)||c>0x10ffff||(c>=0xd800&&c<=0xdfff))return 0;
    }return 1;
}
static int reuse_path(const char *s) {
    const unsigned char *p=(const unsigned char *)s;
    if(!*s||strlen(s)>XH_RECEIPT_PATH_MAX||!reuse_utf8(p))return 0;
    for(;*p;p++)if(*p<=32||*p==127||*p=='\\'||*p==':'||*p=='$'||*p=='%'||*p=='#'||*p=='|'||*p=='\"'||*p=='\'')return 0;
    return 1;
}
static int apply_reuse(Make *m,const char *path) {
    FILE *f;Reuse *head=0,**tail=&head,*r,*other;char line[1090],*a,*b;size_t bytes=0,count=0,n;int c,rc=-1;
    struct stat st;
    f=fopen(path,"rb");if(!f)return fail(m,"cannot read reuse plan",path);
    /* Bytewise bounded lines also reject embedded NULs and missing final LF. */
    for(;;) {
        n=0;while((c=fgetc(f))!=EOF&&c!='\n') {
            if(++bytes>REUSE_BYTE_MAX||n+1>=sizeof(line)||!c){fail(m,"invalid reuse plan size or line",path);goto done;}line[n++]=(char)c;
        }
        if(c==EOF){if(ferror(f)||n){fail(m,"invalid reuse plan EOF",path);goto done;}break;}
        if(++bytes>REUSE_BYTE_MAX){fail(m,"reuse plan byte limit",path);goto done;}line[n]=0;
        if(bytes==n+1){if(strcmp(line,"XHREUSE1")){fail(m,"invalid reuse plan header",path);goto done;}continue;}
        if(++count>REUSE_RECORD_MAX){fail(m,"reuse plan record limit",path);goto done;}
        a=strchr(line,'\t');if(!a){fail(m,"invalid reuse plan entry",path);goto done;}*a++=0;
        b=strchr(a,'\t');if(!b){fail(m,"invalid reuse plan entry",path);goto done;}*b++=0;
        if(!reuse_path(line)||!reuse_path(b)||strlen(a)!=64){fail(m,"invalid reuse plan path or contract",path);goto done;}
        for(n=0;n<64;n++)if(!((a[n]>='0'&&a[n]<='9')||(a[n]>='a'&&a[n]<='f'))){fail(m,"invalid reuse plan contract",path);goto done;}
        for(other=head;other;other=other->next)if(!strcmp(other->target,line)){fail(m,"duplicate reuse target",line);goto done;}
        if(isphony(m,line)||xh_resources_contains(m->resources,line)){fail(m,"reuse target conflicts with resource or .PHONY",line);goto done;}
#ifdef _WIN32
        c=stat(line,&st);
#else
        c=lstat(line,&st);
#endif
        if(!c){fail(m,"reuse target already exists; choose new generation",line);goto done;}
        if(errno!=ENOENT&&errno!=ENOTDIR){fail(m,"cannot stat reuse target",line);goto done;}
        r=(Reuse *)alloc(m,sizeof(*r));if(!r)goto done;*tail=r;tail=&r->next;
        r->target=copy(m,line);r->contract=copy(m,a);r->receipt=copy(m,b);if(m->error)goto done;
    }
    if(!bytes){fail(m,"empty reuse plan",path);goto done;}
    /* Syntax, duplicates, conflicts and generation collisions ALL precede any
     * receipt I/O. A missing/corrupt/stale/incompatible receipt is a cache miss. */
    for(r=head;r;r=r->next) {
        char object[512],dep[512],error[512];Node *node;
        int verified=xh_build_receipt_verify(r->receipt,r->contract,object,dep,error,sizeof(error));
        fprintf(stderr,"xhccm make: receipt %s: %s%s%s\n",verified?"miss":"reuse",r->target,verified?": ":"",verified?error:"");
        if(verified)continue;
        if(!reuse_path(object)||!reuse_path(dep)){fail(m,"receipt output path cannot be represented in make automatic variables",object);goto done;}
        node=(Node *)alloc(m,sizeof(*node));if(!node)goto done;
        node->name=copy(m,r->target);node->resolved=copy(m,object);if(m->error)goto done;
        node->state=2;node->changed=0;node->next=m->nodes;m->nodes=node;
    }
    rc=0;
done:
    if(fclose(f)&&!rc)rc=fail(m,"cannot close reuse plan",path);
    while((r=head)!=0){head=r->next;release(m,r->target,0);release(m,r->contract,0);release(m,r->receipt,0);release(m,r,0);}
    return rc;
}
static int pattern(Make *m,const char *pat,const char *target,char **stemp) {
    const char *p=strchr(pat,'%');size_t pre,post,n;if(!p)return 0;pre=(size_t)(p-pat);post=strlen(p+1);n=strlen(target);
    if(n<pre+post||strncmp(pat,target,pre)||strcmp(p+1,target+n-post))return 0;
    if(reserve(m,stemp,n-pre-post))return 0;memcpy(*stemp,target+pre,n-pre-post);(*stemp)[n-pre-post]=0;return 1;
}
static int substitute_impl(Make *m,const char *s,const char *stem,char **outp) {
    size_t n=0;(*outp)[0]=0;while(*s){char c[2]={*s++,0};if(put(m,(*outp),&n,c[0]=='%'?stem:c))return -1;}return 0;
}
static int mkdir_one(const char *s) {
#ifdef _WIN32
    return _mkdir(s);
#else
    return mkdir(s,0777);
#endif
}
static int mkdir_p(char *s) {
    char *p;struct stat st;
    for(p=s+1;*p;p++)if(*p=='/'||*p=='\\'){char c=*p;*p=0;if(mkdir_one(s)&&errno!=EEXIST){*p=c;return -1;}*p=c;}
    if(mkdir_one(s)&&errno!=EEXIST)return -1;
    return stat(s,&st)||!S_ISDIR(st.st_mode)?-1:0;
}
static int execute_scoped(Make *m,const char *text,const Auto *a);
static int execute(Make *m,const char *text,const Auto *a) {size_t mark=m->serial;int rc=execute_scoped(m,text,a);scope_end(m,mark,0);return rc;}
static int execute_line(Make *m,char *expanded,int quiet,int ignore,const Auto *a) {
    char **args=0;int n,rc=0,i,started=0,builtin=0;
    while(isspace((unsigned char)*expanded))expanded++;
    while(*expanded=='@'||*expanded=='-'||*expanded=='+'){if(*expanded=='@')quiet=1;else if(*expanded=='-')ignore=1;else return fail(m,"recursive recipe prefix unsupported",0);expanded++;while(*expanded==' '||*expanded=='\t')expanded++;}
    if(!*expanded)return 0;
    if(m->dry||(!quiet&&!m->silent)) {puts(expanded);fflush(stdout);}
    /* Dry-run prints expanded recipes without validating executable syntax. */
    if(m->dry) {
        if(m->progress&&*expanded!='#') {m->planned++;
            fprintf(stderr,"xhccm progress: phase=recipe status=planned");
            if(a&&a->target)progress_path("target",a->target);fputc('\n',stderr);fflush(stderr);}
        return 0;
    }
    if(*expanded=='#')return 0;
    n=words(m,expanded,&args,1);if(n<0)return -1;if(!n)return 0;
    {char **with_tool=(char **)temporary(m,(n+2)*sizeof(char *));if(!with_tool)return -1;memcpy(with_tool+1,args,(n+1)*sizeof(char *));args=with_tool;}
    args[0]="xhccm";
    builtin=!strcmp(args[1],"echo")||!strcmp(args[1],"mkdir")||!strcmp(args[1],"rm")||!strcmp(args[1],"cp");
    if(builtin) {
        if(!strcmp(args[1],"mkdir")&&(n<3||strcmp(args[2],"-p")))return fail(m,"only mkdir -p is supported",0);
        if(!strcmp(args[1],"rm")&&(n<3||strcmp(args[2],"-f")))return fail(m,"only rm -f is supported",0);
        if(!strcmp(args[1],"cp")&&n!=3)return fail(m,"cp requires source and destination",0);
        progress_begin(m,n,args,1,a);started=1;
    }
    if(!strcmp(args[1],"echo")) {for(i=2;i<=n;i++)printf("%s%s",i>2?" ":"",args[i]);putchar('\n');}
    else if(!strcmp(args[1],"mkdir")) {
        for(i=3;i<=n;i++)if(mkdir_p(args[i])){rc=1;break;}
    } else if(!strcmp(args[1],"rm")) {
        for(i=3;i<=n;i++)if(remove(args[i])&&errno!=ENOENT){rc=1;break;}
    } else if(!strcmp(args[1],"cp")) {
        FILE *in,*out;char buf[1024];size_t got;
        in=fopen(args[2],"rb");if(!in)rc=1;else {out=fopen(args[3],"wb");if(!out)rc=1;else {while((got=fread(buf,1,sizeof(buf),in))!=0)if(fwrite(buf,1,got,out)!=got){rc=1;break;}if(ferror(in))rc=1;if(fclose(out))rc=1;}fclose(in);}
    } else if(!strcmp(args[1],"xhlinker")) {
        progress_begin(m,n,args,0,a);started=1;
        xh_rule_caches_release();
        rc=xh_linker_main(n,args+1);xh_relocation_release();
    } else {
        const char *root=getenv("XHCC_PACKAGE_ROOT");if(!root||!*root)root="packages";
        for(i=2;i<=n;i++) {
            if(!strcmp(args[i],"--package-root")&&i<n){root=args[i+1];break;}
            if(!strncmp(args[i],"--package-root=",15)){root=args[i]+15;break;}
        }
        /* Validate the command itself, even when it resembles a C filename. */
        if(xh_package_has_tool(root,args[1])!=1) {
            fprintf(stderr,"xhccm make: unknown compiler/command: %s\n",args[1]);rc=1;
        } else {progress_begin(m,n,args,0,a);started=1;rc=xh_driver_main(n+1,args);xh_relocation_release();}
    }
    if(m->progress&&started) {
        if(!rc)m->succeeded++;else if(ignore)m->ignored_failures++;
        progress_command(m,n,args,builtin,a?a->target:0,rc?(ignore?"ignored":"failed"):"done",rc);
    }
    if(rc){fprintf(stderr,"xhccm make: recipe failed (%d)%s\n",rc,ignore?" (ignored)":"");if(!ignore){m->command_failed=1;return -1;}}
    return 0;
}
static int execute_scoped(Make *m,const char *text,const Auto *a) {
    char *expanded=temp_copy(m,""),*line,*next;int quiet=0,ignore=0;
    while(*text==' '||*text=='\t')text++;
    while(*text=='@'||*text=='-'||*text=='+'){if(*text=='@')quiet=1;else if(*text=='-')ignore=1;else return fail(m,"recursive recipe prefix unsupported",0);text++;while(*text==' '||*text=='\t')text++;}
    if(!expanded||expand(m,text,a,expanded,0))return -1;
    line=expanded;
    do {size_t mark=m->serial;int rc;next=strchr(line,'\n');if(next)*next++=0;
        rc=execute_line(m,line,quiet,ignore,a);scope_end(m,mark,0);if(rc)return -1;line=next;
    }while(line);
    return 0;
}
static void delete_failed_target_scoped(Make *m,const char *name,int had_before,const struct stat *before);
static void delete_failed_target(Make *m,const char *name,int had_before,const struct stat *before) {size_t mark=m->serial;delete_failed_target_scoped(m,name,had_before,before);scope_end(m,mark,0);}
static void delete_failed_target_scoped(Make *m,const char *name,int had_before,const struct stat *before) {
    struct stat after;char *list=temp_copy(m,""),**items=0;int count,i,changed;
    if(!m->delete_on_error||!m->command_failed||m->dry)return;
    if(m->precious){if(reserve(m,&list,strlen(m->precious)))return;strcpy(list,m->precious);count=words(m,list,&items,0);if(count<0)return;
        for(i=0;i<count;i++){const char *stem;size_t length;if(matchword(items[i],name,&stem,&length))return;}}
#ifdef _WIN32
    if(stat(name,&after)||!S_ISREG(after.st_mode))return;
#else
    if(lstat(name,&after)||!S_ISREG(after.st_mode))return;
#endif
    changed=!had_before||after.st_mtime!=before->st_mtime;
#if defined(__wasi__) || defined(__linux__)
    if(had_before&&after.st_mtim.tv_nsec!=before->st_mtim.tv_nsec)changed=1;
#endif
    if(!changed)return;
    if(remove(name))fprintf(stderr,"xhccm make: cannot delete failed target %s: %s\n",name,strerror(errno));
    else fprintf(stderr,"xhccm make: deleted failed target: %s\n",name);
}
typedef struct Frame {char *deps,*all,*stem,*raw;char **dv;Rule combined;char *newer,*order,*plus;} Frame;
static void release_frame(Make *m,Frame *frame) {
    if(!frame)return;
    release(m,frame->newer,0);release(m,frame->order,0);release(m,frame->plus,0);
    if(frame->combined.normal_raw)release(m,frame->combined.normal_raw,strlen(frame->combined.normal_raw)+1);
    if(frame->combined.deps)release(m,frame->combined.deps,strlen(frame->combined.deps)+1);
    release(m,frame,sizeof(*frame));
}
static int build(Make *m,const char *name,int depth);
static int build_impl_scoped(Make *m,const char *name,int depth);
static int build_impl(Make *m,const char *name,int depth) {size_t mark=m->serial;int rc=build_impl_scoped(m,name,depth);scope_end(m,mark,0);return rc;}
static int build_impl_scoped(Make *m,const char *name,int depth) {
    Node *node,*depnode;Rule *r,*chosen=0;Recipe *recipe;struct stat st,depst;
    Frame *frame=0;char *deps,*all,*stem,**dv;int dn,i,present,dirty,phony,normal;size_t used=0,newer_used=0,order_used=0;
    if(strlen(name)>=TEXT_LIMIT)return fail(m,"target path too long",0);
    if(depth>DEPTH)return fail(m,"dependency nesting limit",name);
    for(node=m->nodes;node;node=node->next)if(!strcmp(node->name,name))break;
    if(node){if(node->state==1)return fail(m,"dependency cycle",name);return node->failed?-1:0;}
    node=(Node *)alloc(m,sizeof(*node));if(!node)return -1;node->name=copy(m,name);if(!node->name)return -1;node->next=m->nodes;m->nodes=node;node->state=1;
    /* Explicit, verified outputs are satisfied leaves, even under -B. The
     * caller must keep the workspace exclusive after the entry-time check;
     * this is a stale-resource contract, not a signature or whole-build lock.
     * Phony conflicts are diagnosed on traversal, before this target's recipe;
     * a later conflict does not roll back earlier independent recipes. */
    if(xh_resources_contains(m->resources,name)) {
        if(isphony(m,name)){fail(m,"resource target conflicts with .PHONY",name);goto bad;}
        node->resolved=copy(m,name);if(!node->resolved)goto bad;
        node->state=2;node->changed=0;node->failed=0;return 0;
    }
    frame=(Frame *)alloc(m,sizeof(*frame));if(!frame)goto bad;frame->deps=temp_copy(m,"");frame->all=temp_copy(m,"");frame->stem=temp_copy(m,"");if(m->error)goto bad;
    deps=frame->deps;all=frame->all;stem=frame->stem;dv=frame->dv;
    phony=isphony(m,name);
    {char *found=resolve_file(m,name,&st);present=found!=0;if(found){node->resolved=copy(m,found);if(!node->resolved)goto bad;}if(m->error)goto bad;}
    dirty=m->force||!present||phony;
    chosen=find_explicit(m,name);
    if((!chosen||!chosen->recipes)&&!phony)for(r=m->rules;r;r=r->next)if(r->recipes&&pattern(m,r->target,name,&stem)) {
        size_t mark=m->serial;char *evaluated=temp_copy(m,"");
        if(substitute(m,r->deps,stem,evaluated))goto bad;
        if(!candidate_available(m,evaluated)){scope_end(m,mark,0);if(m->error)goto bad;continue;}
        scope_end(m,mark,evaluated);
        {Rule *combined=&frame->combined;char *raw=temp_copy(m,"");
            if(merge_dependencies(m,combined,evaluated))goto bad;
            if(chosen&&merge_dependencies(m,combined,chosen->deps))goto bad;
            if(combined->normal_raw)release(m,combined->normal_raw,0);combined->normal_raw=0;
            /* Prerequisites were expanded while parsing, including side effects. */
            if(substitute(m,r->normal_raw?r->normal_raw:r->deps,stem,raw)||append_raw(m,combined,raw))goto bad;
            if(chosen&&append_raw(m,combined,chosen->normal_raw?chosen->normal_raw:chosen->deps))goto bad;
            combined->target=(char *)name;combined->recipes=r->recipes;chosen=combined;
        }break;
    }
    if(m->error)goto bad;
    if(chosen) {if(chosen==&frame->combined||!strchr(chosen->target,'%'))deps=temp_copy(m,chosen->deps);else if(substitute(m,chosen->deps,stem,deps))goto bad;if(!deps)goto bad;}
    else {
        size_t len=strlen(name);deps[0]=0;
        if(!phony&&len>2&&!strcmp(name+len-2,".o")) {
            char *source=temp_copy(m,name);if(!source)goto bad;source[len-1]='c';
            if(available(m,source,0,0)) {
                size_t n=0;if(reserve(m,&stem,len))goto bad;memcpy(stem,name,len-2);stem[len-2]=0;
                if(put(m,deps,&n,"\"")||put(m,deps,&n,source)||put(m,deps,&n,"\""))goto bad;
                for(r=m->rules;r;r=r->next)if(!strcmp(r->target,".c.o")){chosen=r;break;}
            }else if(m->error)goto bad;
        }
        if(!*deps&&!present&&!phony){fail(m,"no rule to make target",name);goto bad;}
    }
    {const char *source=chosen&&strcmp(chosen->target,".c.o")&&chosen->normal_raw?chosen->normal_raw:deps;
     frame->raw=temp_copy(m,source);if(!frame->raw)goto bad;}
    frame->plus=temp_copy(m,"");frame->newer=temp_copy(m,"");frame->order=temp_copy(m,"");
    if(m->error)goto bad;
    /* Separate order-only dependencies before tokenization; accept a | with
     * or without adjacent whitespace. Quoted path separators remain literal. */
    {char *p=deps,*bar=0;int quote=0;
     for(;*p;p++){if(*p=='\\'&&p[1]){p++;continue;}if(*p=='\''||*p=='"'){if(!quote)quote=*p;else if(quote==*p)quote=0;continue;}
       if(*p=='|'&&!quote){if(bar){fail(m,"multiple order-only separators",0);goto bad;}bar=p;}}
     if(bar){int more,j;char **ov=0;*bar=0;dn=words(m,deps,&dv,0);if(dn<0)goto bad;normal=dn;
       more=words(m,bar+1,&ov,0);if(more<0)goto bad;if(dn+more>WORD_LIMIT){fail(m,"too many prerequisites",0);goto bad;}for(j=0;j<more;j++)if(word_push(m,&dv,dn+j,ov[j]))goto bad;dn+=more;
     }else {dn=words(m,deps,&dv,0);normal=dn;}}
    if(dn<0)goto bad;
    for(i=0;i<dn;i++) {
        int j,updated=0;if(build(m,dv[i],depth+1)){node->failed=1;if(!m->keep)goto bad;continue;}
        if(i>=normal){for(j=normal;j<i;j++)if(!strcmp(dv[j],dv[i]))break;
            if(j==i){if(order_used&&put(m,frame->order,&order_used," "))goto bad;if(put(m,frame->order,&order_used,node_path(m,dv[i])))goto bad;}continue;}
        if(!exists(node_path(m,dv[i]),&depst)||!present||depst.st_mtime>st.st_mtime||isphony(m,dv[i]))updated=1;
        for(depnode=m->nodes;depnode;depnode=depnode->next)if(!strcmp(depnode->name,dv[i])){if(depnode->changed)updated=1;break;}
        if(updated)dirty=1;
        for(j=0;j<i;j++)if(!strcmp(dv[j],dv[i]))break;
        if(j==i){if(updated){if(newer_used&&put(m,frame->newer,&newer_used," "))goto bad;if(put(m,frame->newer,&newer_used,node_path(m,dv[i])))goto bad;}}
    }
    for(node=m->nodes;node;node=node->next)if(!strcmp(node->name,name))break;
    if(node->failed)goto bad;
    {char **items=0,*bar=separator(frame->raw,'|');int count,j,k;size_t z=0;
        if(bar)*bar=0;count=words(m,frame->raw,&items,0);if(count<0)goto bad;
        for(j=0;j<count;j++) {const char *path=node_path(m,items[j]);
            if(z&&put(m,frame->plus,&z," "))goto bad;if(put(m,frame->plus,&z,path))goto bad;
            for(k=0;k<j;k++)if(!strcmp(node_path(m,items[k]),path))break;
            if(k==j){if(used&&put(m,all,&used," "))goto bad;if(put(m,all,&used,path))goto bad;}
        }
    }
    if(dirty) {
        Auto a;struct stat before;int had_before;
        if((chosen&&chosen->recipes)||(!chosen&&dn)){release(m,node->resolved,0);node->resolved=0;}
        a.target=name;a.first=normal?node_path(m,dv[0]):"";a.all=all;a.stem=stem;a.newer=frame->newer;a.order=frame->order;a.plus=frame->plus;
#ifdef _WIN32
        had_before=stat(name,&before)==0;
#else
        had_before=lstat(name,&before)==0;
#endif
        m->command_failed=0;
        if(chosen)for(recipe=chosen->recipes;recipe;recipe=recipe->next)if(execute(m,recipe->text,&a)){delete_failed_target(m,name,had_before,&before);goto bad;}
        if(!chosen&&dn&&execute(m,"$(CC) $(CPPFLAGS) $(CFLAGS) -c \"$<\" -o \"$@\"",&a)){delete_failed_target(m,name,had_before,&before);goto bad;}
        node->changed=1;
    }
    node->state=2;release_frame(m,frame);return 0;
bad:
    for(node=m->nodes;node;node=node->next)if(!strcmp(node->name,name))break;
    if(node){node->state=2;node->failed=1;}release_frame(m,frame);return -1;
}
static int apply_bindings(Make *m,Binding *bindings) {
    Binding *b;
    for(b=bindings;b;b=b->next) {
        Var *existing=variable(m,b->name),*local;
        if(existing&&(b->op=='?'||(!b->forced&&(existing->command||existing->overridden))))continue;
        local=(Var *)alloc(m,sizeof(*local));if(!local)return -1;
        if(existing){local->simple=existing->simple;local->value=copy(m,existing->value);}else local->value=copy(m,"");
        local->name=copy(m,b->name);if(!local->name||!local->value)return -1;
        local->next=m->vars;m->vars=local;
        if(setvar(m,b->name,b->value,(b->op==':'||b->op=='?')?'=':b->op,b->forced?2:0))return -1;
        if(b->op==':')local->simple=1;
    }return 0;
}
typedef struct PatternBindings {Rule *rules[PATTERN_LIMIT];size_t stems[PATTERN_LIMIT];int count;} PatternBindings;
static int build(Make *m,const char *name,int depth) {
    Rule *rule,*explicit=0;Var *saved=m->vars,*v;PatternBindings *matches=0;int rc=-1,i,j;
    for(rule=m->rules;rule;rule=rule->next)if(rule->bindings) {
        const char *stem;size_t length;
        if(!strchr(rule->target,'%')){if(!strcmp(rule->target,name))explicit=rule;continue;}
        if(!matchword(rule->target,name,&stem,&length))continue;
        if(!matches){matches=(PatternBindings *)alloc(m,sizeof(*matches));if(!matches)goto done;}
        if(matches->count==PATTERN_LIMIT){fail(m,"too many matching variable patterns",name);goto done;}
        i=matches->count++;while(i&&matches->stems[i-1]<length){matches->rules[i]=matches->rules[i-1];matches->stems[i]=matches->stems[i-1];i--;}
        matches->rules[i]=rule;matches->stems[i]=length;
    }
    if(matches)for(j=0;j<matches->count;j++)if(apply_bindings(m,matches->rules[j]->bindings))goto done;
    if(explicit&&apply_bindings(m,explicit->bindings))goto done;
    rc=build_impl(m,name,depth);
done:
    while(m->vars!=saved){v=m->vars;m->vars=v->next;release(m,v->name,strlen(v->name)+1);release(m,v->value,strlen(v->value)+1);release(m,v,sizeof(*v));}
    release(m,matches,sizeof(*matches));return rc;
}
int xh_make_main(int argc,char **argv) {
    Make m;int i,rc=0,nt=0;char **targets=0,*file="Makefile",*manifest=0,*reuse=0,cwd[PATH_LIMIT];Mem *p;
    memset(&m,0,sizeof(m));
    {const char *enabled=getenv("XHCC_MAKE_PROGRESS");if(!enabled)enabled=getenv("XHCC_PROGRESS");m.progress=enabled&&!strcmp(enabled,"1");}
    if(!getcwd(cwd,sizeof(cwd)))return progress_overall(&m,1);
    setvar(&m,"CC","arm-none-eabi-gcc",'=',0);
    if(variable(&m,"CC"))variable(&m,"CC")->is_default=1;
    if(argc&&argv[0][0]!='-'&&!strchr(argv[0],'=')&&
       xh_package_has_tool(getenv("XHCC_PACKAGE_ROOT")?getenv("XHCC_PACKAGE_ROOT"):"packages",argv[0])>0) {
        setvar(&m,"CC",argv[0],'=',0);if(variable(&m,"CC"))variable(&m,"CC")->is_default=1;argv++;argc--;
    }
    for(i=0;i<argc;i++) {
        char *arg=argv[i];
        if(!strcmp(arg,"--resource-manifest")||!strncmp(arg,"--resource-manifest=",20)) {
            char *value=0;
            if(manifest){fail(&m,"only one --resource-manifest is allowed",0);break;}
            if(!strcmp(arg,"--resource-manifest")){if(++i==argc){fail(&m,"option needs value",arg);break;}value=argv[i];}else value=arg+20;
            if(!*value){fail(&m,"option needs value",arg);break;}manifest=value;
        }
        else if(!strcmp(arg,"--reuse-receipts")||!strncmp(arg,"--reuse-receipts=",17)) {
            char *value;
            if(reuse){fail(&m,"only one --reuse-receipts is allowed",0);break;}
            if(!strcmp(arg,"--reuse-receipts")){if(++i==argc){fail(&m,"option needs value",arg);break;}value=argv[i];}else value=arg+17;
            if(!*value){fail(&m,"option needs value",arg);break;}reuse=value;
        }
        else if(!strcmp(arg,"--always-make"))m.force=1;
        else if(!strcmp(arg,"--dry-run"))m.dry=1;
        else if(!strcmp(arg,"--silent"))m.silent=1;
        else if(!strcmp(arg,"--keep-going"))m.keep=1;
        else if(!strncmp(arg,"--file=",7)){if(!arg[7]){fail(&m,"option needs value",arg);break;}file=arg+7;}
        else if(!strncmp(arg,"--directory=",12)){if(!arg[12]||chdir(arg+12)){fail(&m,"cannot change directory",arg+12);break;}}
        else if(!strcmp(arg,"-f")||!strcmp(arg,"-C")||!strcmp(arg,"--file")||!strcmp(arg,"--directory")) {int isfile=!strcmp(arg,"-f")||!strcmp(arg,"--file");if(++i==argc){fail(&m,"option needs value",arg);break;}if(isfile)file=argv[i];else if(chdir(argv[i])){fail(&m,"cannot change directory",argv[i]);break;}}
        else if(!strncmp(arg,"-j",2)) {const char *jobs=arg+2;if(!*jobs&&i+1<argc)jobs=argv[++i];if(strcmp(jobs,"1")){fail(&m,"only serial -j1 is supported",arg);break;}}
        else if(arg[0]=='-'&&arg[1]) {char *c=arg+1;for(;*c;c++){if(*c=='n')m.dry=1;else if(*c=='B')m.force=1;else if(*c=='s')m.silent=1;else if(*c=='k')m.keep=1;else {fail(&m,"unsupported option",arg);break;}}}
        else if(strchr(arg,'=')) {char *s=temp_copy(&m,arg);if(!s||assignment(&m,s,1)<0)break;release(&m,s,0);}
        else if(nt<WORD_LIMIT){if(word_push(&m,&targets,nt,arg))break;nt++;}else {fail(&m,"too many targets",0);break;}
    }
    /* Resolve the manifest against the final -C directory. Do not read any
     * makefile before all declared inputs, outputs and directories validate:
     * parsing itself can emit $(info) or stop at $(error). */
    if(!m.error&&reuse&&m.force)fail(&m,"--reuse-receipts cannot be combined with --always-make or -B",0);
    if(!m.error&&reuse&&!manifest)fail(&m,"--reuse-receipts requires --resource-manifest",0);
    if(!m.error&&manifest) {
        char error[512];error[0]=0;
        if(xh_resources_load(manifest,&m.resources,error,sizeof(error)))
            fail(&m,"resource manifest validation failed",error[0]?error:manifest);
    }
    if(!m.error&&parse(&m,file,0,0)==0) {
        {Var *g=variable(&m,"GPATH"),*v=variable(&m,"VPATH");char *value=temp_copy(&m,"");
         if(g&&*g->value)fail(&m,"GPATH unsupported",0);
         /* GNU constructs the global search list after reading makefiles;
          * target-specific variables must not change it during traversal. */
         if(v&&!m.error){if(v->simple)m.search_path=copy(&m,v->value);else if(!expand(&m,v->value,0,value,0))m.search_path=copy(&m,value);}}
        if(!nt){
            Var *goal=variable(&m,".DEFAULT_GOAL");char *expanded=temp_copy(&m,""),**goals=0;int count=0;
            if(goal&&*goal->value){if(!expand(&m,goal->value,0,expanded,0)){count=words(&m,expanded,&goals,0);if(count!=1)fail(&m,".DEFAULT_GOAL must name one target",0);else {if(!word_push(&m,&targets,nt,copy(&m,goals[0])))nt++;}}}
            else if(m.first){if(!word_push(&m,&targets,nt,m.first))nt++;}else fail(&m,"no default target",0);
        }
        if(!m.error&&reuse)apply_reuse(&m,reuse);
        if(!m.error)for(i=0;i<nt;i++)if(build(&m,targets[i],0)){rc=1;if(!m.keep)break;}
    }
    if(m.error)rc=1;if(chdir(cwd))rc=1;
    xh_resources_free(m.resources);
    while((p=m.mem)!=0){m.mem=p->next;free(p);}return progress_overall(&m,rc);
}

static int replacement_value(Make *m,char **outp,size_t *used,const char *to,const char *stem,size_t length) {if(reserve(m,outp,0))return -1;return replacement_impl(m,outp,used,to,stem,length);}

static int transform_value(Make *m,int kind,char *values[3],char **outp) {if(reserve(m,outp,0))return -1;return transform_impl(m,kind,values,outp);}

static int wildcard_value(Make *m,char *patterns,char **outp) {if(reserve(m,outp,0))return -1;return wildcard_impl(m,patterns,outp);}

static int absolute_path_value(Make *m,const char *path,char **outp,char **scratchp) {if(reserve(m,outp,0))return -1;return absolute_path_impl(m,path,outp,scratchp);}

static int function_inner_value(Make *m,char *expr,const Auto *a,char **outp,int depth,char *values[3]) {if(reserve(m,outp,0))return -1;return function_inner_impl(m,expr,a,outp,depth,values);}

static int function_value(Make *m,char *expr,const Auto *a,char **outp,int depth) {size_t mark=m->serial;int rc;if(reserve(m,outp,0))return -1;rc=function_impl(m,expr,a,outp,depth);scope_end(m,mark,*outp);return rc;}

static int substitution_ref_value(Make *m,char *expr,const Auto *a,char **outp,int depth) {size_t mark=m->serial;int rc;if(reserve(m,outp,0))return -1;rc=substitution_ref_impl(m,expr,a,outp,depth);scope_end(m,mark,*outp);return rc;}

static int expand_value(Make *m,const char *s,const Auto *a,char **outp,int depth) {size_t mark=m->serial;int rc;if(reserve(m,outp,0))return -1;rc=expand_impl(m,s,a,outp,depth);scope_end(m,mark,*outp);return rc;}

static int substitute_value(Make *m,const char *s,const char *stem,char **outp) {if(reserve(m,outp,0))return -1;return substitute_impl(m,s,stem,outp);}
