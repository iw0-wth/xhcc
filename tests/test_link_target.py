"""Standalone data-only target loader/ELF reader; no frontend, engine or main build."""
from pathlib import Path
import os
import random
import shutil
import struct
import subprocess
import tempfile
import unittest
import sys

ROOT = Path(__file__).resolve().parents[1]
VALID = '''XHLINKTARGET 1
name external-byte
machine 0xff00
flags 0
format ELF32LE
relocation_format RELA
func_align 1
entry_align 4
entry_bias 0
relocation_rules rules/relocation.rules
relocation_count 2
relocation 1 ABS 4
relocation 255 CALL 8
'''
HARNESS = r'''
#include "xh_link_target.h"
#include "xh_elf_read.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
int main(int argc,char **argv) {
 XhLinkTarget t; char err[16]; int rc; unsigned i;
 if(argc!=4)return 90;
 if(!strcmp(argv[1],"target")) {
  memset(&t,0xa5,sizeof(t)); memset(err,0xa5,sizeof(err));
  rc=xh_link_target_load(argv[2],&t,err,sizeof(err));
  if((rc==0)!=atoi(argv[3])){fprintf(stderr,"loader=%d %s\n",rc,err);return 91;}
  if(rc) { const unsigned char *p=(const unsigned char*)&t;
   for(i=0;i<sizeof(t);i++)if(p[i])return 92;
   if(!err[0]||err[15])return 93;
  } else {
   for(i=0;i<t.relocation_count;i++)if(xh_link_target_relocation(&t,t.relocations[i].type)!=&t.relocations[i])return 94;
   if(xh_link_target_relocation(&t,256))return 95;
  }
 } else {
  FILE *f=fopen(argv[2],"rb"); unsigned char data[2048];size_t n;
  XhElfView v;XhElfModel m={0xff00,0,XH_ELF_SHT_RELA};
  if(!f)return 96;
  n=fread(data,1,sizeof(data),f);fclose(f);
  if(!strcmp(argv[1],"arm"))rc=xh_elf_open(data,n,&v);
  else if(!strcmp(argv[1],"rv"))rc=xh_elf_open_target(data,n,XH_ELF_TARGET_RISCV32,&v);
  else rc=xh_elf_open_model(data,n,&m,&v);
  if((rc==0)!=atoi(argv[3])){fprintf(stderr,"reader=%d\n",rc);return 97;}
  if(rc && (v.data||v.len||v.shnum))return 98;
 }
 return 0;
}
'''


def elf(machine=0xff00, flags=0, style=4, offset=0, wire=255):
    """Pure wire fixture with text, null symbol and one unknown relocation."""
    header = bytearray(52)
    header[:7] = b'\x7fELF\x01\x01\x01'
    struct.pack_into('<HHIIIIIHHHHHH', header, 16, 1, machine, 1, 0, 0,
                     52, flags, 52, 0, 0, 40, 5, 0)
    sections = bytes(40)
    sections += struct.pack('<10I', 0, 1, 6, 0, 252, 8, 0, 0, 1, 0)
    sections += struct.pack('<10I', 0, 3, 0, 0, 260, 1, 0, 0, 1, 0)
    sections += struct.pack('<10I', 0, 2, 0, 0, 261, 16, 2, 1, 1, 16)
    stride = 12 if style == 4 else 8
    sections += struct.pack('<10I', 0, style, 0, 0, 277, stride, 3, 1, 1, stride)
    reloc = struct.pack('<II', offset, wire)
    if style == 4:
        reloc += struct.pack('<i', -7)
    return bytes(header) + sections + bytes(25) + reloc


class LinkTargetTests(unittest.TestCase):
    def test_standalone_contract(self):
        sdk = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
        wasi = os.environ.get('WASI_CC') or str(sdk/'bin'/('clang.exe' if os.name == 'nt' else 'clang'))
        runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        native = os.environ.get('CC') or shutil.which('cc') or shutil.which('gcc')
        compilers = []
        if Path(wasi).exists() and Path(runtime).exists():
            compilers.append(('wasi', [wasi, '--target=wasm32-wasip1', '-fsanitize=undefined', '-fsanitize-trap=all'], [runtime, 'run', '--dir=.']))
        if native:
            compilers.append(('native', [native], []))
        self.assertTrue(compilers, 'standalone native C compiler or WASI SDK + Wasmtime required')
        env = os.environ.copy()
        if os.name == 'nt':
            py = Path(sys.executable).parent
            env['PATH'] = os.pathsep.join([str(py), str(py/'Library/bin'), env.get('PATH', '')])
        with tempfile.TemporaryDirectory(prefix='link-target-') as tmp:
            out = Path(tmp)
            source = out/'harness.c'
            source.write_text(HARNESS, encoding='utf-8')
            count = 0
            def run(args):
                p = subprocess.run(list(map(str, args)), cwd=out, env=env, capture_output=True, text=True, timeout=60)
                self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
            for label, cc, runner in compilers:
                binary = out/('test.wasm' if label == 'wasi' else 'test.exe')
                run(cc + ['-std=c99', '-Wall', '-Wextra', '-Werror', '-O1', '-I'+str(ROOT/'include'),
                          ROOT/'src/link/link_target.c', ROOT/'src/link/elf_read.c', source, '-o', binary])
                def case(mode, data, accepted):
                    nonlocal count
                    fixture = out/'fixture'
                    fixture.write_bytes(data.encode() if isinstance(data, str) else data)
                    run(runner + [binary, mode, 'fixture', int(accepted)])
                    count += 1
                case('target', VALID, True)
                case('target', VALID.replace('relocation_count 2\nrelocation 1 ABS 4\nrelocation 255 CALL 8', 'relocation_count 0'), True)
                case('target', VALID.replace('relocation_rules rules/relocation.rules\n', ''), True)
                for old, new in [('XHLINKTARGET 1', 'XHLINKTARGET 2'), ('machine 0xff00', 'machine 0'),
                    ('machine 0xff00', 'machine 65536'), ('flags 0', 'flags 4294967296'),
                    ('flags 0', 'flags -1'), ('flags 0', 'flags +1'), ('flags 0', 'flags 0x'),
                    ('func_align 1', 'func_align 3'), ('entry_align 4', 'entry_align 131072'),
                    ('entry_bias 0', 'entry_bias 1'), ('format ELF32LE', 'format ELF64LE'),
                    ('relocation_format RELA', 'relocation_format REL'), ('relocation_count 2', 'relocation_count 3'),
                    ('relocation 255 CALL 8', 'relocation 1 CALL 8'), ('relocation 1 ABS 4', 'relocation 256 ABS 4'),
                    ('relocation 1 ABS 4', 'relocation 1 ABS 3'), ('name external-byte', 'name '+('a'*32)),
                    ('relocation 1 ABS 4', 'relocation 1 '+('a'*32)+' 4')]:
                    case('target', VALID.replace(old, new), False)
                for path in ['../bad', '/bad', 'a/../bad', 'a//bad', 'a/./bad', 'C:bad', 'a\\bad', 'a'*512]:
                    case('target', VALID.replace('rules/relocation.rules', path), False)
                for extra in ['flags 0\n', 'unknown 1\n', 'name duplicated\n', 'XHLINKTARGET 1\n', '\0', 'a'*1024, '#'+('a'*16384)]:
                    case('target', VALID+extra, False)
                for field in VALID.splitlines()[1:9] + ['relocation_count 2']:
                    case('target', VALID.replace(field+'\n', ''), False)
                rows = ''.join(f'relocation {i} SAME 4\n' for i in range(32))
                prefix = VALID[:VALID.index('relocation_count')]
                case('target', prefix+'relocation_count 32\n'+rows, True)
                case('target', prefix+'relocation_count 33\n'+rows+'relocation 32 SAME 4\n', False)
                base = elf()
                case('model', base, True)
                for n in range(len(base)):
                    case('model', base[:n], False)
                for kwargs in [dict(machine=40), dict(flags=1), dict(style=9), dict(offset=8), dict(offset=9)]:
                    case('model', elf(**kwargs), False)
                # Generic wire types have no implicit NONE/RELAX policies at end-of-section.
                for wire in [0, 1, 51, 255]:
                    case('model', elf(wire=wire), True)
                    case('model', elf(wire=wire, offset=8), False)
                for machine, flags, style, mode in [(40, 0x05000000, 9, 'arm'), (243, 0, 4, 'rv')]:
                    case(mode, elf(machine=machine, flags=flags, style=style), True)
                    case(mode, base, False)
                # Generic model never acquires ARM exception-index policy.
                b = bytearray(base)
                struct.pack_into('<I', b, 52+40+4, 0x70000001)
                case('model', b, False)
                print(f'PASS {label}: standalone contract and reader cases')
            print(f'PASS {count} cases; only link_target.c + elf_read.c linked')


if __name__ == '__main__':
    unittest.main()
