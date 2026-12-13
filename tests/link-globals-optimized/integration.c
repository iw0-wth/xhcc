/* Native-only public API integration and requested-heap report. */
#include "xh_elf_link.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void ark_log(const char *fmt,...) { (void)fmt; }
void diag_tool(int severity,const char *where,const char *message,
 const char *a,const char *b,const char *c,const char *d,const char *e,const char *f) {
    (void)severity;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;
    fprintf(stderr,"%s: %s\n",where,message);
}
int main(int argc,char **argv) {
    XhElfLinkOptions opt;XhElfLinkReport report;char err[512]={0};int rc;
    if(argc<4)return 2;
    memset(&opt,0,sizeof(opt));opt.output_path=argv[1];opt.script_path=argv[2];
    if(getenv("XH_TEST_MAX_MEMORY"))opt.max_memory=(size_t)strtoull(getenv("XH_TEST_MAX_MEMORY"),NULL,10);
    rc=xh_elf_link_arm_report((const char *const *)(argv+3),(unsigned)(argc-3),&opt,err,sizeof(err),&report);
    printf("rc=%d peak=%llu objects=%u sections=%u symbols=%u output=%llu error=%s\n",rc,
        (unsigned long long)report.peak_requested_bytes,report.objects,report.sections,report.symbols,
        (unsigned long long)report.output_bytes,err);
    return rc?1:0;
}
