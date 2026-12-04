"""Byte-for-byte ELF streaming proof against 4a116e1, using real host FS.

Builds isolated native/WASI link cores only; never rebuilds the application.
Fault wrappers retain real files/handles and production cleanup/publication.
"""
from pathlib import Path
import io
import os
import shutil
import struct
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'build/elf-stream-proof'
if os.name == 'nt':
    py = Path(sys.executable).parent
    os.environ['PATH'] = os.pathsep.join([str(py), str(py / 'Library/bin'),
        r'D:\msys64\ucrt64\bin', os.environ.get('PATH', '')])
sys.path.insert(0, str(ROOT / 'build/test-deps'))
from elftools.elf.elffile import ELFFile
SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
GNU = Path(os.environ.get('ARM_BIN', r'D:\arm-none-eabi\bin'))
WASMTIME = os.environ.get('WASMTIME', r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
CC = os.environ.get('CC', r'D:\msys64\ucrt64\bin\gcc.exe' if os.name == 'nt' else 'cc')
EXE = '.exe' if os.name == 'nt' else ''
HARNESS = r'''
#include "xh_elf_link.h"
#include "flash_fs.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
void ark_log(const char *fmt,...) {(void)fmt;}
void diag_tool(int severity,const char *where,const char *message,
 const char *a,const char *b,const char *c,const char *d,const char *e,const char *f) {
 (void)severity;(void)a;(void)b;(void)c;(void)d;(void)e;(void)f;
 fprintf(stderr,"%s: %s\n",where,message);
}
int main(int argc,char **argv) {
 XhElfLinkOptions o;XhElfLinkReport r;char error[512];int rc;
 if(argc<5)return 2;
 memset(&o,0,sizeof(o));o.output_path=argv[1];o.entry_name="a";
 o.output_format=(unsigned)strtoul(argv[2],0,0);
 if(strcmp(argv[3],"-"))o.script_path=argv[3];
 rc=xh_elf_link_arm_report((const char *const *)(argv+4),(unsigned)(argc-4),&o,error,sizeof(error),&r);
 printf("peak=%lu output=%lu spool_stack=%lu\n",(unsigned long)r.peak_requested_bytes,(unsigned long)r.output_bytes,(unsigned long)sizeof(FsSpool));
 if(rc)fprintf(stderr,"%s\n",error);
 return rc?1:0;
}
'''
ADAPTER = r'''
#define fs_spool_append real_spool_append
#define fs_spool_finish real_spool_finish
#define fs_spool_publish real_spool_publish
#include "../../src/platform/wasi/flash_fs_host.c"
#undef fs_spool_append
#undef fs_spool_finish
#undef fs_spool_publish
static unsigned calls;
int fs_spool_append(FsSpool *s,const unsigned char *p,uint32_t n) {
 const char *v=getenv("XH_FAULT_APPEND");calls++;
 if(v && calls==(unsigned)strtoul(v,0,0))return -1;
 return real_spool_append(s,p,n);
}
int fs_spool_finish(FsSpool *s) {
 int rc=real_spool_finish(s);
 return getenv("XH_FAULT_FINISH")?-1:rc;
}
int fs_spool_publish(FsSpool *s,const char *p) {
 if(getenv("XH_FAULT_PUBLISH"))return -1;
 return real_spool_publish(s,p);
}
'''
SCRIPT = '''ENTRY(a)
MEMORY { ROM (rx) : ORIGIN = 0x08000000, LENGTH = 1M
 RAM (rw) : ORIGIN = 0x20000000, LENGTH = 1M }
SECTIONS {
 .text : { *(.text.b) *(.text.a) *(.text*) *(.rodata*) . = ALIGN(16); } >ROM
 .ARM.exidx : { *(.ARM.exidx.text.b) *(.ARM.exidx.text.a) *(.ARM.exidx*) } >ROM
 .bss (NOLOAD) : { *(.bss*) *(COMMON) } >RAM
 _sidata = LOADADDR(.data);
 .data : { _sdata = .; *(.data*) _edata = .; } >RAM AT>ROM
 .empty 0x08001000 : { *(.empty_name_padding*) } >ROM
 script_only = 123;
}
'''


class StreamOutput(unittest.TestCase):
    @classmethod
    def run_cmd(cls, args, env=None, ok=True):
        p = subprocess.run(list(map(str, args)), cwd=ROOT, env=env,
                           capture_output=True, text=True, timeout=120)
        if (p.returncode == 0) != ok:
            raise AssertionError(p.stdout + p.stderr)
        return p

    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        cls.run_cmd(['git', 'show', '4a116e1:src/link/elf_link.c'])
        old = cls.run_cmd(['git', 'show', '4a116e1:src/link/elf_link.c']).stdout
        (OUT / 'old_elf_link.c').write_text(old, encoding='utf-8')
        (OUT / 'harness.c').write_text(HARNESS, encoding='utf-8')
        (OUT / 'adapter.c').write_text(ADAPTER, encoding='utf-8')
        (OUT / 'layout.ld').write_text(SCRIPT, encoding='ascii')
        cls.runners = {}
        common = ['-std=c99', '-O1', '-Wall', '-Wextra', '-Werror',
                  '-Iinclude', '-include', 'include/xh_small.h',
                  OUT / 'harness.c', OUT / 'adapter.c',
                  'src/link/elf_read.c', 'src/link/arm_elf_reloc.c',
                  'src/link/rv_elf_reloc.c', 'src/link/ld_script.c',
                  'src/backend/rules/relocation.c']
        for target in ('native', 'wasi'):
            for version in ('old', 'new'):
                output = OUT / (target + '-' + version + (EXE if target == 'native' else '.wasm'))
                cmd = [CC, '-Wno-misleading-indentation'] if target == 'native' else [SDK / ('bin/clang' + EXE),
                    '--target=wasm32-wasip1', '-fsanitize=undefined', '-fsanitize-trap=all']
                source = OUT / 'old_elf_link.c' if version == 'old' else 'src/link/elf_link.c'
                cls.run_cmd(cmd + common + [source, '-o', output])
                cls.runners[target, version] = output
        cls.run_cmd([CC, '-Wno-misleading-indentation', '-DXH_ELF_LINK_MAX_OUTPUT=512u'] +
                    common + ['src/link/elf_link.c', '-o', OUT / ('native-cap' + EXE)])
        cls.runners['native', 'cap'] = OUT / ('native-cap' + EXE)
        cls.objects = []
        for name in ('a', 'b'):
            # Reversed script order, distinct local names, empty alloc section,
            # weak/common/undefined/script symbols and exidx relocation records.
            asm = '.syntax unified\n.thumb\n.section .text.' + name + ',"ax",%progbits\n'
            asm += '.global ' + name + '\n.thumb_func\n' + name + ':\n.fnstart\nbx lr\n.cantunwind\n.fnend\n'
            asm += '.section .data.' + name + ',"aw",%progbits\nlocal_' + name + ':\n.word 17\n'
            asm += '.word _sidata\n.word script_only\n.weak weak_' + name + '\n.word weak_' + name + '\n'
            asm += '.comm common,12,8\n.section .bss.' + name + ',"aw",%nobits\n.space 7\n'
            asm += '.section .empty_name_padding_' + name + ',"a",%progbits\n'
            source = OUT / (name + '.s'); obj = source.with_suffix('.o')
            source.write_text(asm, encoding='ascii')
            cls.run_cmd([GNU / ('arm-none-eabi-as' + EXE), '-mcpu=cortex-m4', '-mthumb', source, '-o', obj])
            cls.objects.append(obj)
        # Script orders text/exidx b,a while object traversal remains a,b.
        cls.evidence = []

    def link(self, target, version, binary=False, script=True, fault=None, ok=True):
        output = OUT / (target + '-' + version + '.out')
        output.write_bytes(b'previous-valid-output')
        env = os.environ.copy()
        env.pop('XHCC_OUTPUT_POLICY', None)
        if fault:
            env.update(fault)
        exe = self.runners[target, version]
        args = [exe] if target == 'native' else [WASMTIME, 'run', '--dir=.']
        if target == 'wasi':
            for key, value in (fault or {}).items():
                args += ['--env', key + '=' + value]
            args += [exe.relative_to(ROOT)]
        args += [output.relative_to(ROOT), int(binary),
                 (OUT / 'layout.ld').relative_to(ROOT) if script else '-',
                 *[p.relative_to(ROOT) for p in self.objects]]
        before = set(OUT.glob('*'))
        result = self.run_cmd(args, env, ok)
        self.assertEqual(set(OUT.glob('*')), before, 'temporary file leaked')
        if not ok:
            self.assertEqual(output.read_bytes(), b'previous-valid-output')
        return output.read_bytes(), result.stdout

    def test_script_elf_and_bin_entire_bytes(self):
        for target in ('native', 'wasi'):
            for binary in (False, True):
                with self.subTest(target=target, binary=binary):
                    old, oldreport = self.link(target, 'old', binary)
                    new, report = self.link(target, 'new', binary)
                    self.assertEqual(new, old)
                    oldpeak = int(oldreport.split('peak=')[1].split()[0])
                    peak = int(report.split('peak=')[1].split()[0])
                    self.assertLess(peak, oldpeak)
                    if not binary:
                        e = ELFFile(io.BytesIO(new)); strings = e.get_section_by_name('.strtab')
                        syms = e.get_section_by_name('.symtab')
                        self.assertEqual(strings.data()[-1], 0)
                        self.assertEqual(new[syms['sh_offset']:syms['sh_offset']+16], bytes(16))
                        self.assertEqual(new[e['e_shoff']:e['e_shoff']+40], bytes(40))
                        self.assertTrue(any(s.name.startswith('.empty_name_padding') for s in e.iter_sections()))
                    self.evidence.append(f'{target} binary={binary}: bytes={len(new)} old_{oldreport.strip()} new_{report.strip()}')
        (OUT / 'results.txt').write_text('\n'.join(self.evidence) + '\n', encoding='utf-8')

    def test_original_total_cap_applies_to_elf_and_bin(self):
        # Prefix is 264 bytes, BIN is 64: both fit 512, full ELF does not.
        for binary in (False, True):
            with self.subTest(binary=binary):
                self.link('native', 'cap', binary=binary, ok=False)

    def test_gnu_symbol_and_code_oracle(self):
        oracle = OUT / 'gnu.elf'
        self.run_cmd([GNU / ('arm-none-eabi-ld' + EXE), '--no-merge-exidx-entries',
                      '-T', OUT / 'layout.ld', *self.objects, '-o', oracle])
        new, _ = self.link('wasi', 'new')
        actual = ELFFile(io.BytesIO(new))
        expected = ELFFile(io.BytesIO(oracle.read_bytes()))
        av = {s.name: s['st_value'] for s in actual.get_section_by_name('.symtab').iter_symbols()}
        ev = {s.name: s['st_value'] for s in expected.get_section_by_name('.symtab').iter_symbols()}
        # GNU merges COMMON and inserts exidx terminators differently; the
        # whole-file oracle above covers the established core's RAM layout.
        for name in ('a', 'b', 'script_only'):
            self.assertEqual(av[name], ev[name], name)
        text = expected.get_section_by_name('.text')
        for section in actual.iter_sections():
            if section.name in ('.text.a', '.text.b'):
                offset = section['sh_addr'] - text['sh_addr']
                self.assertEqual(section.data(), text.data()[offset:offset+section['sh_size']])

    def test_faults_preserve_old_output_and_cleanup(self):
        faults = [{'XH_FAULT_APPEND': str(n)} for n in (1, 2, 8, 20, 35)]
        faults += [{'XH_FAULT_FINISH': '1'}, {'XH_FAULT_PUBLISH': '1'},
                   {'XHCC_OUTPUT_POLICY': 'no-replace'}, {'XHCC_OUTPUT_POLICY': 'invalid'}]
        for target in ('native', 'wasi'):
            for fault in faults:
                with self.subTest(target=target, fault=fault):
                    self.link(target, 'new', fault=fault, ok=False)


if __name__ == '__main__':
    unittest.main()
