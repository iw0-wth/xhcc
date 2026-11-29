/* Reusable bounded ELF32 linker CLI. No compiler registry/frontend. */
#include "xh_linker_cli.h"
#include "xh_elf_link.h"
#include "xh_relocation.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <limits.h>
static int number(const char*s,uint32_t*out){char*end;unsigned long long value;if(!s||!*s||*s=='-'||*s=='+')return -1;errno=0;value=strtoull(s,&end,0);if(*end||errno||value>UINT32_MAX)return -1;*out=(uint32_t)value;return 0;}
static void usage(void){puts("xhlinker - bounded ELF32 linker (built-in ARM/RV32; external link-target models)\nUsage: xhlinker [--target arm|riscv32] [-o image.elf] [-e entry]\n                [--text ADDRESS] [--data ADDRESS] [--data-lma ADDRESS]\n                [--oformat elf|binary] [--max-memory BYTES] [--memory-report]\n                [-T linker.ld] [--package-root PATH] [--relocation-rules PATH] object.o ...\n                [--link-target descriptor.link] (exclusive with --target)\nDefault target: arm. Package root contains arm/ and riscv32/ resource directories.\nAliases: --text-address, --data-address, --data-load-address.\nAn explicit descriptor selects ELF32LE RELA machine/flags and relocation rules.");}
int xh_linker_main(int argc,char**argv){
 const char*inputs[XH_ELF_LINK_MAX_OBJECTS],*root=getenv("XHCC_PACKAGE_ROOT"),*rules=0,*target="arm";
 unsigned count=0;XhElfLinkOptions options;XhLinkTarget model;const char *model_path=0;char error[512],path[512];int i,memory_report=0,target_seen=0;
 memset(&options,0,sizeof(options));options.output_path="a.elf";
 for(i=1;i<argc;i++){
  const char*a=argv[i],*value=0;uint32_t n;
  if(!strcmp(a,"--memory-report")){memory_report=1;continue;}
  if(!strncmp(a,"--target=",9)){value=a+9;a="--target";}
  else if(!strncmp(a,"--link-target=",14)){value=a+14;a="--link-target";}
   else if(!strncmp(a,"--oformat=",10)){value=a+10;a="--oformat";}
  if(!strcmp(a,"--script"))a="-T";
  if(!strcmp(a,"--text-address"))a="--text";else if(!strcmp(a,"--data-address"))a="--data";else if(!strcmp(a,"--data-load-address"))a="--data-lma";
  if(!strcmp(a,"--help")||!strcmp(a,"-h")){usage();return 0;}
  if(!strcmp(a,"--version")){puts("xhlinker 1.2 (bounded ELF32 linker; ARM/RV32 and external link-target models)");return 0;}
  if(!strcmp(a,"-o")||!strcmp(a,"-e")||!strcmp(a,"--entry")||!strcmp(a,"--target")||!strcmp(a,"--text")||!strcmp(a,"--data")||!strcmp(a,"--data-lma")||!strcmp(a,"--oformat")||!strcmp(a,"--max-memory")||!strcmp(a,"--package-root")||!strcmp(a,"--relocation-rules")||!strcmp(a,"--link-target")||!strcmp(a,"-T")){
   if(!value){if(++i>=argc){fprintf(stderr,"xhlinker: missing value for %s\n",a);return 2;}value=argv[i];}
   if(!*value){fprintf(stderr,"xhlinker: empty value for %s\n",a);return 2;}
  }
  if(!strcmp(a,"-o"))options.output_path=value;
  else if(!strcmp(a,"-e")||!strcmp(a,"--entry"))options.entry_name=value;
  else if(!strcmp(a,"--target")){target=value;target_seen=1;}
   else if(!strcmp(a,"--link-target"))model_path=value;
  else if(!strcmp(a,"--package-root"))root=value;
  else if(!strcmp(a,"--relocation-rules"))rules=value;
  else if(!strcmp(a,"-T"))options.script_path=value;
  else if(!strcmp(a,"--oformat")){if(!strcmp(value,"elf"))options.output_format=0;else if(!strcmp(value,"bin")||!strcmp(value,"binary"))options.output_format=1;else{fprintf(stderr,"xhlinker: invalid output format\n");return 2;}}
  else if(value){if(number(value,&n)){fprintf(stderr,"xhlinker: invalid numeric value for %s\n",a);return 2;}if(!strcmp(a,"--text"))options.text_addr=n;else if(!strcmp(a,"--data"))options.data_addr=n;else if(!strcmp(a,"--data-lma"))options.data_lma=n;else options.max_memory=n;}
  else if(a[0]=='-'){fprintf(stderr,"xhlinker: unsupported option %s\n",a);return 2;}
  else{if(count==XH_ELF_LINK_MAX_OBJECTS){fprintf(stderr,"xhlinker: too many objects\n");return 2;}inputs[count++]=a;}
 }
 if(model_path && target_seen){fprintf(stderr,"xhlinker: --target and --link-target are mutually exclusive\n");return 2;}
 if(!model_path && strcmp(target,"arm")&&strcmp(target,"riscv32")){fprintf(stderr,"xhlinker: only arm and riscv32 targets are supported\n");return 2;}
 if(!count){usage();return 2;}
 if(model_path) {
  if(xh_link_target_load(model_path,&model,error,sizeof(error))){fprintf(stderr,"xhlinker: %s\n",error);return 2;}
  if(!rules && model.rule_path[0]) {
   const char *slash=strrchr(model_path,'/'),*back=strrchr(model_path,'\\');size_t prefix;
   if(back && (!slash || back>slash))slash=back;prefix=slash?(size_t)(slash-model_path)+1u:0u;
   if(prefix>=sizeof(path) || strlen(model.rule_path)>=sizeof(path)-prefix){fprintf(stderr,"xhlinker: relocation rules path too long\n");return 2;}
   memcpy(path,model_path,prefix);strcpy(path+prefix,model.rule_path);rules=path;
  }
  if(model.relocation_count && (!rules || !*rules)){fprintf(stderr,"xhlinker: model requires --relocation-rules or descriptor relocation_rules\n");return 2;}
  if(rules){if(strlen(rules)>=sizeof(model.rule_path)){fprintf(stderr,"xhlinker: relocation rules path too long\n");return 2;}strcpy(model.rule_path,rules);}
  options.generic_target=&model;
 } else {
  if(!rules){int n=snprintf(path,sizeof(path),"%s/%s/relocation.rules",root&&*root?root:"packages",target);if(n<0||n>=(int)sizeof(path))return 2;rules=path;}
  if(xh_relocation_set_path(target,rules))return 2;
 }
 error[0]=0;
 {XhElfLinkReport report;int rc=model_path?xh_elf_link_model_report(inputs,count,&options,error,sizeof(error),&report):xh_elf_link_report(!strcmp(target,"arm")?XH_ELF_TARGET_ARM:XH_ELF_TARGET_RISCV32,inputs,count,&options,error,sizeof(error),&report);
  if(memory_report)fprintf(stderr,"[xhlinker] core link requested heap peak %lu/%lu B (excludes relocation rule tables, allocator overhead, runtime, stack and filesystem caches); objects=%u sections=%u symbols=%u output=%lu B\n",(unsigned long)report.peak_requested_bytes,(unsigned long)(options.max_memory?options.max_memory:XH_ELF_LINK_MAX_MEMORY),report.objects,report.sections,report.symbols,(unsigned long)report.output_bytes);
  if(rc){fprintf(stderr,"xhlinker: %s\n",error);return 1;}return 0;
 }
}
