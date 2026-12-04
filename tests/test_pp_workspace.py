"""Production PP workspace lifetime/reentry checks in one native/WASI process."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_stream_preproc import HARNESS, ROOT

# Retain the existing minimal platform/allocator stubs. PP, source reader and
# stdio filesystem are production C; no token or preprocessing state is faked.
BASE = HARNESS[:HARNESS.index('static int calls,max_write,fail;')]
BASE = BASE.replace('void diag_set_source_file(const char*a,const char*b){(void)a;(void)b;}\nvoid diag_clear_source_provider(void){}', '''static const char *provider_path;
void diag_set_source_file(const char*a,const char*b){(void)b;provider_path=a;}
void diag_clear_source_provider(void){provider_path=0;}''')
BASE = BASE.replace('static unsigned char pool', 'static void diagnostic_reentry(void);\nstatic unsigned char pool')
BASE = BASE.replace('(void)f;errors++;}', '(void)f;errors++;diagnostic_reentry();}')
BASE = BASE.replace('errors++;fprintf(stderr,"%s:%d: %s\\n",l->file?l->file:"?",l->line,m);', 'errors++;diagnostic_reentry();fprintf(stderr,"%s:%d: %s\\n",l->file?l->file:"?",l->line,m);')
HARNESS_WORKSPACE = BASE + r'''
#define CHECK(x) do {if(!(x)){fprintf(stderr,"check failed line %d: %s\n",__LINE__,#x);exit(5);}}while(0)
static char captured[65536], saved[65536];
static int length, hook, fired, diag_hook, diag_calls, diag_active, fail_sink;
static const char *forced[]={"forced.h"};
static int collect(void *ctx,const char *s,int n);
static void reject_entries(void) {
    char nested[]="int destroyed;\n";
    CHECK(preproc_process(nested)[0]==0);
    CHECK(preproc_process_forced(nested,forced,1)[0]==0);
    CHECK(preproc_stream_file("main.c",0,0,collect,0,0,0)<0);
    preproc_reset();
}
static void diagnostic_reentry(void) {
    if(diag_hook&&!diag_active){diag_active=1;diag_calls++;CHECK(diag_calls<20);reject_entries();diag_active=0;}
}
static void recurse(void) {
    if(!fired){fired=1;reject_entries();}
}
static int collect(void *ctx,const char *s,int n) {
    (void)ctx;if(hook==1)recurse();if(fail_sink)return -1;
    CHECK(length+n<(int)sizeof(captured));memcpy(captured+length,s,n);length+=n;captured[length]=0;return 0;
}
static void mapping(void *ctx,uint32_t off,const char *path,uint32_t raw,int line) {
    (void)ctx;(void)off;(void)raw;(void)line;CHECK(path&&*path);CHECK(provider_path&&*provider_path);
    if(hook==2)recurse();
}
static void put(const char *path,const char *s){FILE*f=fopen(path,"wb");CHECK(f);CHECK(fwrite(s,1,strlen(s),f)==strlen(s));CHECK(!fclose(f));}
static void reset(void){preproc_reset();used=0;gen++;errors=0;preproc_set_main_file("main.c");}
static int stream(int force){int r;length=0;captured[0]=0;r=preproc_stream_file("main.c",force?forced:0,force,collect,0,mapping,0);CHECK(!provider_path);return r;}
static char *memory(int force){static char source[32768];FILE*f=fopen("main.c","rb");size_t n;CHECK(f);n=fread(source,1,sizeof(source)-1,f);source[n]=0;fclose(f);return force?preproc_process_forced(source,forced,1):preproc_process(source);}
static void fixtures(void){
 put("leaf.h","#ifndef LEAF_H\n#define LEAF_H\n#define VALUE 37\nint leaf=VALUE;\n#endif\n");
 put("nested.h","#include \"leaf.h\"\nint parent=VALUE;\n");
 put("forced.h","#define FORCED 11\n#include \"nested.h\"\nint forced_tail=FORCED;\n");
 put("main.c","#include \"nested.h\"\n#define F(x) ((x)+1)\n#define ALIAS F\n#define CAT(a,b) a##b\n#define STR(x) #x\n#define VA(x,...) x+__VA_ARGS__\nint CAT(ma,in)=ALIAS(VA(VALUE,FORCED));\nchar *s=STR(hello world);\nint tail=VALUE;\n");
}
static void sequence(int rewind_pool){char *first;int i;const char *deps[16];
 reset();first=memory(1);strcpy(saved,first);CHECK(strstr(saved,"int tail=37;"));CHECK(strstr(saved,"int main=((37+11)+1);"));
 if(rewind_pool)reset();CHECK(!stream(1));CHECK(!strcmp(first,saved));CHECK(strstr(captured,"int tail=37;"));
 CHECK(preproc_get_included_files(deps,16)>=3);for(i=0;i<preproc_get_included_files(deps,16);i++)CHECK(deps[i]&&*deps[i]);
 CHECK(!preproc_write_macros("macros.txt"));
 if(rewind_pool)reset();CHECK(strstr(memory(1),"int tail=37;"));CHECK(!errors);
}
static void depth(void){int i;char name[32],body[128];
 for(i=0;i<8;i++){sprintf(name,"depth%d.h",i);if(i<7)sprintf(body,"#include \"depth%d.h\"\nint d%d;\n",i+1,i);else strcpy(body,"int deepest;\n");put(name,body);}
 put("main.c","#include \"depth0.h\"\nint after;\n");reset();strcpy(saved,memory(0));CHECK(strstr(saved,"int deepest;"));reset();CHECK(!stream(0));CHECK(!strcmp(saved,captured));
 forced[0]="depth0.h";put("main.c","int after;\n");reset();strcpy(saved,memory(1));reset();CHECK(!stream(1));CHECK(!strcmp(saved,captured));forced[0]="forced.h";
}
static void recover(void){int i;const char *bad[]={"#include \"missing.h\"\n","#define LONG ","int x;"};
 for(i=0;i<4;i++) {reset();if(i==0)put("main.c",bad[0]);if(i==1){FILE*f=fopen("main.c","wb");int k;CHECK(f);fputs(bad[1],f);for(k=0;k<9000;k++)fputc('x',f);fputs("\n",f);fclose(f);}if(i==2){FILE*f=fopen("main.c","wb");CHECK(f);fwrite("int x;\0int y;\n",1,15,f);fclose(f);}if(i==3){put("main.c",bad[2]);fail_sink=1;}
 {int r=stream(0);CHECK(r<0||errors);}fail_sink=0;fixtures();reset();CHECK(strstr(memory(1),"int tail=37;"));reset();CHECK(!stream(1));CHECK(!errors);}
 reset();forced[0]="missing.h";CHECK(stream(1)<0);forced[0]="forced.h";reset();CHECK(!stream(1));
}
int main(int argc,char **argv){int mode;CHECK(argc==2);mode=atoi(argv[1]);fixtures();
 if(mode<2)sequence(mode);
 else if(mode==2)depth();
 else if(mode==3)recover();
 else if(mode==4||mode==5||mode==6){reset();CHECK(!stream(1));strcpy(saved,captured);reset();hook=mode==5?2:1;diag_hook=mode==6;CHECK(!stream(1));CHECK(fired);CHECK(errors>=4);CHECK(!strcmp(saved,captured));CHECK(diag_calls==(mode==6?4:0));diag_hook=0;hook=0;reset();CHECK(strstr(memory(1),"int tail=37;"));}
 else {char invalid[]="bad\"path";const char *bad_force[]={invalid};reset();diag_hook=1;CHECK(preproc_process_forced("int x;\n",bad_force,1)[0]==0);CHECK(diag_calls==1);diag_hook=0;reset();CHECK(strstr(memory(1),"int tail=37;"));reset();CHECK(!stream(1));}
 printf("workspace case %d passed\n",mode);return 0;}
'''


class WorkspaceTests(unittest.TestCase):
    def run_suite(self, native):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        cc = (os.environ.get('XH_NATIVE_CLANG') or shutil.which('clang') or r'D:\msys64\ucrt64\bin\clang.exe') if native else str(sdk/'bin/clang.exe')
        runtime = shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env = os.environ.copy()
        env['PATH'] = os.pathsep.join([str(Path(cc).parent), r'D:\miniconda3\Library\bin', env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='pp-workspace-', dir=ROOT/'build') as tmp:
            d = Path(tmp)
            src, binary = d/'harness.c', d/('pp.exe' if native else 'pp.wasm')
            src.write_text(HARNESS_WORKSPACE, encoding='utf8')
            cmd = [cc] + ([] if native else ['--target=wasm32-wasip1', '-Wl,-z,stack-size=131072']) + ['-std=c99', '-include', str(ROOT/'include/xh_small.h'), '-I'+str(ROOT/'include'), str(src), str(ROOT/'src/frontend/c/preproc.c'), str(ROOT/'src/frontend/c/source_reader.c'), str(ROOT/'src/platform/wasi/flash_fs_host.c'), '-o', str(binary)]
            r = subprocess.run(cmd, env=env, capture_output=True, text=True, timeout=60)
            self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
            for case in range(8):
                with self.subTest(native=native, case=case):
                    args = ([str(binary)] if native else [runtime, 'run', '--dir=.', str(binary)]) + [str(case)]
                    r = subprocess.run(args, cwd=d, env=env, capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.returncode, 0, r.stdout+r.stderr)
            print(('native' if native else 'WASI')+' workspace: executed 8 production C cases')

    def test_native(self): self.run_suite(True)
    def test_wasi(self): self.run_suite(False)


if __name__ == '__main__': unittest.main()
