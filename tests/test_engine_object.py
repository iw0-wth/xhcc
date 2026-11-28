"""Source-neutral generic ELF object sink: native/WASI and independent readers."""
from io import BytesIO
from pathlib import Path
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if (ROOT / 'build/test-deps').is_dir():
    sys.path.insert(0, str(ROOT / 'build/test-deps'))
HARNESS = r'''
#include "xh_engine_object.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static unsigned allocations,frees,live,peak,calls,failcall,slots;
static void *ptrs[32];static size_t sizes[32],alignments[32];
static void *allocate(void *u,size_t n,size_t a){void*p;(void)u;calls++;if(calls==failcall)return NULL;p=malloc(n);if(p){if(slots==32)abort();ptrs[slots]=p;sizes[slots]=n;alignments[slots++]=a;allocations++;live+=(unsigned)n;if(live>peak)peak=live;}return p;}
static void release(void*u,void*p,size_t n,size_t a){unsigned i;(void)u;for(i=0;i<slots;i++)if(ptrs[i]==p)break;if(i==slots || sizes[i]!=n || alignments[i]!=a)abort();ptrs[i]=NULL;frees++;live-=(unsigned)n;free(p);}
#define CHECK(x) do{if(!(x)){fprintf(stderr,"line %d: %s\n",__LINE__,#x);return 1;}}while(0)
static int sec(XhEngineSink s,unsigned id,const char*n,unsigned size,unsigned type,unsigned flags){XhEngineEvent e={0};e.kind=XH_ENGINE_SECTION;e.as.section.id=id;e.as.section.name=n;e.as.section.size=size;e.as.section.alignment=4;e.as.section.type=type;e.as.section.flags=flags;return s.emit(s.user,&e);}
static int sym(XhEngineSink s,unsigned id,unsigned section,const char*n,unsigned bind,unsigned type){XhEngineEvent e={0};e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=id;e.as.symbol.name=n;e.as.symbol.section_id=section;e.as.symbol.binding=bind;e.as.symbol.type=type;e.as.symbol.visibility=XH_ENGINE_VIS_HIDDEN;return s.emit(s.user,&e);}
static int rel(XhEngineSink s,unsigned section,unsigned symbol,unsigned offset,unsigned kind,unsigned width){XhEngineEvent e={0};e.kind=XH_ENGINE_RELOC;e.as.reloc.section_id=section;e.as.reloc.symbol_id=symbol;e.as.reloc.offset=offset;e.as.reloc.kind=kind;e.as.reloc.width=width;e.as.reloc.addend=-123;return s.emit(s.user,&e);}
static int byt(XhEngineSink s,unsigned section,unsigned offset,unsigned size,const unsigned char*p){XhEngineEvent e={0};e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=section;e.as.bytes.offset=offset;e.as.bytes.size=size;e.as.bytes.data=p;return s.emit(s.user,&e);}
int main(int argc,char**argv){
 static unsigned char output[XH_ENGINE_OBJECT_MAX_OUTPUT],snapshot[XH_ENGINE_OBJECT_MAX_OUTPUT],data[65536];
 XhEngineRelocKind kind={1,7,4};XhEngineFormat format={XH_ENGINE_FORMAT_ELF32_RELA,32,1,0xff00,0x12345678,&kind,1};
 XhEngineServices svc={NULL,allocate,release,NULL};XhEngineObject *o=NULL,*small=NULL;XhEngineSink s,t;XhEngineEvent e={0};size_t length;unsigned i;FILE*f;
 memset(output,0xa5,sizeof(output));failcall=1;
 CHECK(xh_engine_object_open(&format,&svc,output,sizeof(output),&o)==XH_ENGINE_FAILED && !o);failcall=0;
 CHECK(xh_engine_object_open(&format,&svc,output,sizeof(output),&o)==XH_ENGINE_OK);s=xh_engine_object_sink(o);
 kind.object_type=99;format.machine=1; /* open copied both descriptor and table */
 CHECK(s.emit(s.user,&e)==-1);CHECK(s.begin(s.user)==0);
 CHECK(sec(s,90,".text",8,1,5)==0);CHECK(sec(s,3,".data",4,1,3)==0);CHECK(sec(s,400,".bss",12,2,3)==0);
 {unsigned char b[8]={0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88};CHECK(byt(s,90,0,8,b)==0);memset(b,0,8);}
 CHECK(byt(s,3,0,4,(const unsigned char*)"DATA")==0);
 CHECK(rel(s,90,77,0,1,4)==0);CHECK(rel(s,3,51,0,1,4)==0);
 CHECK(sym(s,77,0,"weak_external",2,0)==0);
 CHECK(sym(s,11,90,"function_one",1,2)==0);CHECK(sym(s,12,90,"function_two",1,2)==0);
 CHECK(sym(s,51,3,"local_data",0,1)==0);CHECK(sym(s,60,400,"global_bss",1,1)==0);
 for(i=0;i<sizeof(output);i++)CHECK(output[i]==0xa5);
 CHECK(s.commit(s.user)==0);length=xh_engine_object_size(o);CHECK(length>52);memcpy(snapshot,output,sizeof(output));
 if(argc>1){f=fopen(argv[1],"wb");CHECK(f);CHECK(fwrite(output,1,length,f)==length);CHECK(fclose(f)==0);}
 /* Direct malformed events must be sticky, independent of host preflight. */
 for(i=0;i<19;i++){
  CHECK(s.begin(s.user)==0);CHECK(sec(s,90,".text",8,1,5)==0);memset(&e,0,sizeof(e));
  switch(i){
   case 0:e.kind=999;break;
   case 1:e.kind=XH_ENGINE_SECTION;e.as.section.id=90;e.as.section.name="dup";e.as.section.alignment=4;e.as.section.type=1;break;
   case 2:e.kind=XH_ENGINE_SECTION;e.as.section.id=2;e.as.section.name="bad";e.as.section.alignment=3;e.as.section.type=1;break;
   case 3:e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=90;e.as.bytes.offset=7;e.as.bytes.size=2;e.as.bytes.data=data;break;
   case 4:e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=999;break;
   case 5:e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=1;e.as.symbol.name="undeflocal";break;
   case 6:e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=1;e.as.symbol.name="sym";e.as.symbol.section_id=90;e.as.symbol.binding=3;break;
   case 7:e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=1;e.as.symbol.name="sym";e.as.symbol.section_id=90;e.as.symbol.visibility=2;break;
   case 8:e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=1;e.as.symbol.name="sym";e.as.symbol.section_id=90;e.as.symbol.type=3;break;
   case 9:CHECK(rel(s,90,1,0,2,4)==-1);break;
   case 10:CHECK(rel(s,90,1,0,1,8)==-1);break;
   case 11:CHECK(sec(s,1,".bss",4,2,3)==0);CHECK(byt(s,1,0,1,data)==-1);break;
   case 12:CHECK(sec(s,1,".bss",4,2,3)==0);CHECK(rel(s,1,1,0,1,4)==-1);break;
   case 13:e.kind=XH_ENGINE_SECTION;e.as.section.id=2;e.as.section.name="bad";e.as.section.alignment=4;e.as.section.type=3;break;
   case 14:e.kind=XH_ENGINE_SECTION;e.as.section.id=2;e.as.section.name="bad";e.as.section.alignment=4;e.as.section.type=1;e.as.section.flags=8;break;
   case 15:e.kind=XH_ENGINE_BYTES;e.as.bytes.section_id=90;e.as.bytes.size=1;break;
   case 16:CHECK(sym(s,1,90,"s",0,0)==0);CHECK(sym(s,1,90,"s",0,0)==-1);break;
   case 17:CHECK(rel(s,90,1,7,1,4)==-1);break;
   case 18:e.kind=XH_ENGINE_SYMBOL;e.as.symbol.id=1;e.as.symbol.name="undef";e.as.symbol.binding=1;e.as.symbol.offset=1;break;
  }
  if(i<9 || (i>=13 && i<=15) || i==18)CHECK(s.emit(s.user,&e)==-1);
  CHECK(s.commit(s.user)==-1);CHECK(xh_engine_object_size(o)==length);CHECK(!memcmp(output,snapshot,sizeof(output)));s.abort(s.user);
 }
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".text",8,1,5)==0);CHECK(rel(s,1,99,0,1,4)==0);CHECK(s.commit(s.user)==-1);s.abort(s.user);
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".text",8,1,5)==0);failcall=calls+1;CHECK(s.commit(s.user)==-1);failcall=0;s.abort(s.user);
 CHECK(!memcmp(output,snapshot,sizeof(output)) && xh_engine_object_size(o)==length);
 CHECK(xh_engine_object_open(&format,&svc,output,1,&small)==XH_ENGINE_OK);t=xh_engine_object_sink(small);CHECK(t.begin(t.user)==0);CHECK(t.commit(t.user)==-1);CHECK(!xh_engine_object_size(small));xh_engine_object_close(small);
 CHECK(!memcmp(output,snapshot,sizeof(output)));
 /* Limits, including aggregate byte lengths, section extents, records. */
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".large",65536,1,1)==0);CHECK(sec(s,2,".extra",1,1,1)==-1);s.abort(s.user);
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".large",65536,1,1)==0);CHECK(byt(s,1,0,65536,data)==0);CHECK(byt(s,1,0,1,data)==-1);s.abort(s.user);
 CHECK(s.begin(s.user)==0);for(i=0;i<32;i++){char n[20];sprintf(n,".s%u",i);CHECK(sec(s,i+1,n,0,1,1)==0);}CHECK(sec(s,33,".excess",0,1,1)==-1);s.abort(s.user);
 CHECK(s.begin(s.user)==0);for(i=0;i<128;i++)CHECK(sym(s,i+1,0,"duplicate_name_allowed",1,0)==0);CHECK(sym(s,129,0,"excess",1,0)==-1);s.abort(s.user);
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".text",4,1,5)==0);for(i=0;i<256;i++)CHECK(rel(s,1,1,0,1,4)==0);CHECK(rel(s,1,1,0,1,4)==-1);s.abort(s.user);
 /* Valid alignments can still exceed the explicit serialized output budget. */
 CHECK(s.begin(s.user)==0);for(i=0;i<3;i++){char n[20];sprintf(n,".aligned%u",i);memset(&e,0,sizeof(e));e.kind=XH_ENGINE_SECTION;e.as.section.id=i+1;e.as.section.name=n;e.as.section.size=1;e.as.section.alignment=65536;e.as.section.type=1;CHECK(s.emit(s.user,&e)==0);}CHECK(s.commit(s.user)==-1);CHECK(!memcmp(output,snapshot,sizeof(output)) && xh_engine_object_size(o)==length);s.abort(s.user);
 /* Full 64KiB content plus metadata is valid; output is not capped at 64KiB. */
 CHECK(s.begin(s.user)==0);CHECK(sec(s,1,".large",65536,1,1)==0);CHECK(byt(s,1,0,65536,data)==0);CHECK(s.commit(s.user)==0);CHECK(xh_engine_object_size(o)>65536);
 xh_engine_object_close(o);CHECK(allocations==frees && !live);CHECK(peak<240000);
 printf("generic-object transactions/bounds/allocator OK: context=%lu peak=%u allocations=%u frees=%u\n",(unsigned long)sizes[0],peak,allocations,frees);return 0;
}
'''


class EngineObjectTests(unittest.TestCase):
    def inspect(self, path):
        from elftools.elf.elffile import ELFFile
        elf = ELFFile(BytesIO(path.read_bytes()))
        self.assertEqual(elf.elfclass, 32)
        self.assertTrue(elf.little_endian)
        self.assertEqual(elf.header['e_type'], 'ET_REL')
        self.assertEqual(elf.header['e_flags'], 0x12345678)
        self.assertEqual(elf.header['e_machine'], 0xff00)
        text = elf.get_section_by_name('.text')
        data = elf.get_section_by_name('.data')
        bss = elf.get_section_by_name('.bss')
        self.assertEqual(text.data(), bytes.fromhex('1122334455667788'))
        self.assertEqual(text['sh_flags'], 6)
        self.assertEqual(data['sh_flags'], 3)
        self.assertEqual(data.data(), b'DATA')
        self.assertEqual(bss['sh_type'], 'SHT_NOBITS')
        self.assertEqual(bss['sh_size'], 12)
        sym = elf.get_section_by_name('.symtab')
        self.assertEqual(sym['sh_info'], 2)
        self.assertEqual(sym.get_symbol(1).name, 'local_data')
        self.assertEqual(sym.get_symbol(2).name, 'weak_external')
        self.assertEqual(sym.get_symbol(2)['st_shndx'], 'SHN_UNDEF')
        self.assertEqual(sym.get_symbol(2)['st_info']['bind'], 'STB_WEAK')
        self.assertEqual(sym.get_symbol(3)['st_info']['type'], 'STT_FUNC')
        self.assertEqual(sym.get_symbol(1)['st_other']['visibility'], 'STV_HIDDEN')
        for name, target, symbol in (('.rela.text', '.text', 2), ('.rela.data', '.data', 1)):
            rela = elf.get_section_by_name(name)
            self.assertEqual(rela['sh_entsize'], 12)
            self.assertEqual(rela['sh_addralign'], 4)
            self.assertEqual(elf.get_section(rela['sh_link']).name, '.symtab')
            self.assertEqual(elf.get_section(rela['sh_info']).name, target)
            entry = rela.get_relocation(0)
            self.assertEqual(entry['r_info_type'], 7)
            self.assertEqual(entry['r_info_sym'], symbol)
            self.assertEqual(entry['r_addend'], -123)

    def test_native_and_wasi(self):
        native = os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
        wasi = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows')) / 'bin/clang.exe'
        runtime = os.environ.get('WASMTIME', shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
        env = os.environ.copy()
        env['PATH'] = os.pathsep.join((str(Path(native).parent), r'D:\msys64\ucrt64\bin', str(Path(sys.executable).parent),
                                      str(Path(sys.executable).parent / 'Library/bin'), env.get('PATH', '')))
        with tempfile.TemporaryDirectory(prefix='xh-engine-object-') as directory:
            tmp = Path(directory)
            source = tmp / 'fixture.c'
            source.write_text(HARNESS)
            images = []
            for mode, compiler in (('native', native), ('wasi', str(wasi))):
                with self.subTest(mode=mode):
                    out = tmp / ('fixture.wasm' if mode == 'wasi' else 'fixture.exe')
                    subprocess.run([compiler, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include'),
                                    str(source), str(ROOT / 'src/engine/elf_object.c'), '-o', str(out)], check=True, env=env)
                    obj = tmp / (mode + '.o')
                    cmd = [runtime, '--dir', str(tmp) + '::/work', str(out), '/work/' + obj.name] if mode == 'wasi' else [str(out), str(obj)]
                    subprocess.run(cmd, check=True, env=env)
                    self.inspect(obj)
                    images.append(obj.read_bytes())
                    readelf = shutil.which('readelf', path=env['PATH']) or r'D:\msys64\ucrt64\bin\readelf.exe'
                    result = subprocess.run([readelf, '-h', '-S', '-s', '-r', str(obj)], check=True, capture_output=True, text=True, env=env)
                    self.assertIn('REL (Relocatable file)', result.stdout)
                    self.assertIn('.rela.text', result.stdout)
                    self.assertIn('weak_external', result.stdout)
            self.assertEqual(len(images), 2)
            self.assertEqual(images[0], images[1])

if __name__ == '__main__':
    unittest.main()
