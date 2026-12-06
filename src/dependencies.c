#include "preproc.h"
#include "xh_package.h"
#include "xh_dependencies.h"
#include "flash_fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* A normal TU owns one closed spool. Only private multi-TU IPO retains more;
 * cap metadata growth rather than allocating a permanent array of 1 KiB paths.
 * Like the compiler/PP globals, this scope is serial and non-reentrant. */
#define DEP_PENDING_MAX 64
typedef struct DependencyPending {
  struct DependencyPending *next;
  FsSpool spool;
  char destination[];
} DependencyPending;
static DependencyPending *pending, **pending_tail;
static int scope_active, pending_count;
static int snapshot_active, snapshot_ready;
static char **snapshot_headers;
static size_t snapshot_count;
void xh_dependency_snapshot_clear(void) {
  size_t i;
  for(i=0;i<snapshot_count;++i)free(snapshot_headers[i]);
  free(snapshot_headers);snapshot_headers=NULL;snapshot_count=0;
  snapshot_active=snapshot_ready=0;
}
void xh_dependency_snapshot_begin(void) {
  xh_dependency_snapshot_clear();snapshot_active=1;
}
int xh_dependency_snapshot_get(const char *const **headers, size_t *count) {
  if(!snapshot_ready)return 1;
  *headers=(const char *const *)snapshot_headers;*count=snapshot_count;return 0;
}
static int capture_snapshot(const ArkOptions *o) {
  const char **names;int n,i;size_t bytes=0;
  if(!snapshot_active)return 0;
  if(snapshot_ready)return 1; /* receipt mode supports exactly one TU */
  names=(const char **)malloc(sizeof(*names)*ARKCC_MAX_INC_FILES);
  if(!names)return 1;
  n=preproc_get_included_files(names,ARKCC_MAX_INC_FILES);
  if(n<0||n>=2048){free(names);return 1;}
  snapshot_headers=(char **)calloc(n?n:1,sizeof(*snapshot_headers));
  if(!snapshot_headers){free(names);return 1;}
  for(i=0;i<n;++i) {
    size_t j,len;
    if(!strcmp(names[i],o->input_path))continue;
    for(j=0;j<snapshot_count;++j)if(!strcmp(snapshot_headers[j],names[i]))break;
    if(j<snapshot_count)continue;
    len=strlen(names[i]);
    if(len>511||len+1>128u*1024u-bytes){free(names);return 1;}
    bytes+=len+1;
    snapshot_headers[snapshot_count]=(char *)malloc(len+1);
    if(!snapshot_headers[snapshot_count]){free(names);return 1;}
    memcpy(snapshot_headers[snapshot_count++],names[i],len+1);
  }
  free(names);snapshot_ready=1;return 0;
}

typedef struct { FsSpool *spool; FILE *file; } DependencySink;
static int put(DependencySink *sink, const char *s, size_t n) {
  if (sink->spool)
    return fs_spool_append(sink->spool, (const unsigned char *)s, (uint32_t)n);
  return fwrite(s, 1, n, sink->file) == n ? 0 : -1;
}
static int text(DependencySink *sink, const char *s) { return put(sink,s,strlen(s)); }
static int escaped(DependencySink *sink, const char *s) {
  for (; *s; ++s) {
    if (*s == '\n' || *s == '\r') return -1;
    if (*s == '$') {
      if (text(sink,"$")) return -1;
    } else if (*s == ' ' || *s == '\t' || *s == '#' || *s == ':' || *s == '\\') {
      if (text(sink,"\\")) return -1;
    }
    if (put(sink,s,1)) return -1;
  }
  return 0;
}
static int destination(const ArkOptions *o, char path[512], const char **dest) {
  *dest=o->depend_file;
  if (!*dest) {
    const char *base=o->output_path?o->output_path:o->input_path;
    const char *dot=strrchr(base,'.'), *slash=strrchr(base,'/');
    size_t len=dot&&(!slash||dot>slash)?(size_t)(dot-base):strlen(base);
    if (len+3>512) return 1;
    memcpy(path,base,len);strcpy(path+len,".d");*dest=path;
  }
  return strlen(*dest)>=512;
}
static int render(const ArkOptions *o, DependencySink *sink) {
  char target[512];
  const char *obj=o->depend_target, *incs[ARKCC_MAX_INC_FILES];
  int n,i,rc=0;
  if (!obj) {
    if (o->output_path) obj=o->output_path;
    else {
      const char *base=o->input_path,*slash=strrchr(base,'/'),*dot;
      size_t len;
      if(slash)base=slash+1;
      dot=strrchr(base,'.');len=dot?(size_t)(dot-base):strlen(base);
      if(len+3>sizeof(target))return 1;
      memcpy(target,base,len);strcpy(target+len,o->emit_asm?".s":".o");obj=target;
    }
  }
  rc=o->depend_target&&!o->dep_quote_target?text(sink,obj):escaped(sink,obj);
  if(text(sink,": ")||escaped(sink,o->input_path))rc=-1;
  n=preproc_get_included_files(incs,ARKCC_MAX_INC_FILES);
  for(i=0;i<n;++i) {
    if(!o->include_system_deps&&preproc_dependency_is_system(i))continue;
    if(text(sink," ")||escaped(sink,incs[i]))rc=-1;
  }
  if(text(sink,"\n"))rc=-1;
  if(o->dep_phony) for(i=0;i<n;++i) {
    int j;
    if(!o->include_system_deps&&preproc_dependency_is_system(i))continue;
    for(j=0;j<i;++j)if(!strcmp(incs[j],incs[i]))break;
    if(j<i)continue;
    if(escaped(sink,incs[i])||text(sink,":\n"))rc=-1;
  }
  return rc?1:0;
}
void xh_dependencies_begin(void) {
  /* Callers check active before entering; never discard another owner's work. */
  if(scope_active)return;
  scope_active=1;pending_tail=&pending;pending_count=0;
}
int xh_dependencies_active(void) { return scope_active; }
int xh_dependencies_finish(int result) {
  DependencyPending *entry=pending;
  while(entry) {
    DependencyPending *next=entry->next;
    if(!result&&fs_spool_publish(&entry->spool,entry->destination)) {
      fprintf(stderr,"xhcc: dependency publication failed: %s: %s; compilation output may already exist; recover that output before retry (no paired atomic guarantee)\n",entry->destination,fs_last_error());
      result=ARK_ERR_IO;
    }
    fs_spool_destroy(&entry->spool);free(entry);entry=next;
  }
  pending=NULL;pending_tail=NULL;pending_count=0;scope_active=0;
  return result;
}
int xh_prepare_dependencies(const ArkOptions *o) {
  char path[512];const char *dest;DependencyPending *entry;DependencySink sink;
  if(destination(o,path,&dest)||capture_snapshot(o))return 1;
  /* stdout retains its synchronous PP-time behavior; it cannot roll back. */
  if(!strcmp(dest,"-")) {
    int rc;
    sink.spool=NULL;sink.file=stdout;
    rc=render(o,&sink);
    if(fflush(stdout))rc=1;
    return rc;
  }
  if(!scope_active||pending_count>=DEP_PENDING_MAX) {
    fprintf(stderr,"xhcc: dependency scope unavailable or exceeds %d translation units\n",DEP_PENDING_MAX);return 1;
  }
  entry=(DependencyPending *)calloc(1,sizeof(*entry)+strlen(dest)+1);
  if(!entry)return 1;
  strcpy(entry->destination,dest);
  sink.spool=&entry->spool;sink.file=NULL;
  if(fs_spool_create(&entry->spool,o->input_path,dest)||render(o,&sink)||fs_spool_finish(&entry->spool)) {
    fprintf(stderr,"xhcc: dependency preparation failed: %s\n",dest);
    fs_spool_destroy(&entry->spool);free(entry);return 1;
  }
  *pending_tail=entry;pending_tail=&entry->next;++pending_count;
  return 0;
}
int xh_write_dependencies(const ArkOptions *o) {
  int rc;
  /* -M/-MM publish at the PP point even inside a compile scope. */
  DependencyPending *saved=pending, **saved_tail=pending_tail;
  int saved_active=scope_active,saved_count=pending_count;
  pending=NULL;scope_active=0;xh_dependencies_begin();
  rc=xh_prepare_dependencies(o);
  rc=xh_dependencies_finish(rc?ARK_ERR_IO:ARK_OK);
  pending=saved;pending_tail=saved_tail;scope_active=saved_active;pending_count=saved_count;
  return rc;
}
