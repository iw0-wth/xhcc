"""Standalone descriptor linker tests; no compiler frontend or engine VM build."""
from pathlib import Path
import ast
import os
import shutil
import struct
import subprocess
import sys
import unittest

ROOT = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    py = Path(sys.executable).parent
    os.environ['PATH'] = os.pathsep.join([str(py), str(py/'Library/bin'), os.environ.get('PATH', '')])
OUT = ROOT / 'build/generic-elf-link-tests'
SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
WASMTIME = os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
EXE = '.exe' if os.name == 'nt' else ''
MACHINE, FLAGS = 0xff32, 0x12340000

def object_bytes(*, machine=MACHINE, flags=FLAGS, wire=201, addend=-4,
                 function_value=0, function_shndx=1, function_bind=1, symbol_bind=1,
                 external=False, data=True, tls=False):
    names = b'\0_start\0datum\0'
    syms = bytes(16) + struct.pack('<IIIBBH', 1, function_value, 0, function_bind << 4 | 2, 0, function_shndx)
    syms += struct.pack('<IIIBBH', 8, 0, 4, symbol_bind << 4 | 1, 0, 0 if external else 2)
    sections = [('', 0, 0, b'', 0, 0, 0, 0),
                ('.text', 1, 6 | (0x400 if tls else 0), bytes(8), 0, 0, 4, 0),
                ('.data', 1, 3, b'\x2a\0\0\0' if data else b'', 0, 0, 4, 0),
                ('.bss', 8, 3, bytes(4), 0, 0, 4, 0),
                ('.rela.text', 4, 0, struct.pack('<IIi', 0, 2 << 8 | wire, addend), 5, 1, 4, 12),
                ('.symtab', 2, 0, syms, 6, 1, 4, 16),
                ('.strtab', 3, 0, names, 0, 0, 1, 0)]
    shnames = b'\0' + b''.join(s[0].encode()+b'\0' for s in sections[1:]) + b'.shstrtab\0'
    sections.append(('.shstrtab', 3, 0, shnames, 0, 0, 1, 0))
    image = bytearray(52); headers = []
    for name, typ, flg, content, link, info, align, entsize in sections:
        while len(image) % max(align, 1): image.append(0)
        off = len(image)
        if typ != 8: image += content
        headers.append(struct.pack('<10I', shnames.find(name.encode()+b'\0') if name else 0,
                                   typ, flg, 0, off, len(content), link, info, align, entsize) if name else bytes(40))
    while len(image) % 4: image.append(0)
    shoff = len(image); image += b''.join(headers)
    image[:52] = struct.pack('<16sHHIIIIIHHHHHH', b'\x7fELF\x01\x01\x01'+bytes(9),
                              1, machine, 1, 0, 0, shoff, flags, 52, 0, 0, 40, len(headers), 7)
    return bytes(image)

DESCRIPTOR = '''XHLINKTARGET 1
name alien32
machine 65330
flags 0x12340000
format ELF32LE
relocation_format RELA
func_align 4
entry_align 4
entry_bias 0
relocation_rules relocation.rules
relocation_count 1
relocation 201 alien_abs 4
'''
RULES = '''XHRELOC 1
rule alien_abs 4
set r0 S
set r1 A
add r0 r0 r1
range r0 32 unsigned
write r0 0 4
end
'''

class GenericElfLinkTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        OUT.mkdir(parents=True, exist_ok=True)
        tree = ast.parse((ROOT/'tests/test_elf_link.py').read_text(encoding='utf-8'))
        harness = next(ast.literal_eval(n.value) for n in tree.body if isinstance(n, ast.Assign)
                       and any(isinstance(t, ast.Name) and t.id == 'HARNESS' for t in n.targets))
        harness = harness[:harness.index('int main(')] + r'''
#include "xh_linker_cli.h"
int main(int argc,char **argv){
 if(argc==4 && (!strcmp(argv[1],"--api-width") || !strcmp(argv[1],"--api-duplicate"))){
  XhLinkTarget model;XhElfLinkOptions options;char error[512];int rc;
  memset(&model,0,sizeof(model));memset(&options,0,sizeof(options));
  model.machine=65330;model.flags=0x12340000;model.func_align=model.entry_align=4;
  strcpy(model.name,"manual");model.relocation_count=1;model.relocations[0].type=201;
  model.relocations[0].width=3;
  if(!strcmp(argv[1],"--api-duplicate")){model.relocations[0].width=4;model.relocation_count=2;model.relocations[1]=model.relocations[0];}
  options.generic_target=&model;options.output_path=argv[2];
  rc=xh_elf_link_model_report((const char *const *)(argv+3),1,&options,error,sizeof(error),NULL);
  if(rc)fprintf(stderr,"%s\n",error);return rc?1:0;
 }
 return xh_linker_main(argc,argv);
}
'''
        source = OUT/'harness.c'; source.write_text(harness, encoding='utf-8')
        command = [str(SDK/('bin/clang'+EXE)), '--target=wasm32-wasip1', '-std=c99', '-O1',
                   '-Wall', '-Wextra', '-Werror', '-fsanitize=undefined', '-fsanitize-trap=all',
                   '-Iinclude', '-include', 'include/xh_small.h', str(source.relative_to(ROOT)),
                   'src/link/elf_link.c', 'src/link/elf_read.c', 'src/link/link_target.c',
                   'src/link/linker_cli.c', 'src/link/arm_elf_reloc.c', 'src/link/rv_elf_reloc.c',
                   'src/link/ld_script.c', 'src/backend/rules/relocation.c',
                   'src/platform/wasi/flash_fs_host.c', '-o',
                   str((OUT/'link.wasm').relative_to(ROOT))]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=120)
        if result.returncode: raise RuntimeError(result.stdout+result.stderr)

    def setUp(self):
        (OUT/'link.target').write_text(DESCRIPTOR)
        (OUT/'relocation.rules').write_text(RULES)
        (OUT/'input.o').write_bytes(object_bytes())
        self.output = OUT/'output.elf'; self.output.write_bytes(b'old sentinel')

    def link(self, *args, ok=True, descriptor=True):
        command = [WASMTIME, 'run', '--dir=.', str((OUT/'link.wasm').relative_to(ROOT))]
        if descriptor: command += ['--link-target', str((OUT/'link.target').relative_to(ROOT))]
        command += ['--text', '0x10000', '--data', '0x20000', '-o', str(self.output.relative_to(ROOT))]
        command += list(args) + [str((OUT/'input.o').relative_to(ROOT))]
        result = subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=120)
        if ok: self.assertEqual(result.returncode, 0, result.stdout+result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout+result.stderr)
            self.assertEqual(self.output.read_bytes(), b'old sentinel')
        return result

    def test_public_api_rejects_invalid_mapping_structures(self):
        for mode, diagnostic in [('--api-width', 'invalid model relocation width'),
                                 ('--api-duplicate', 'duplicate model relocation wire type')]:
            command=[WASMTIME, 'run', '--dir=.', str((OUT/'link.wasm').relative_to(ROOT)),
                     mode, str(self.output.relative_to(ROOT)), str((OUT/'input.o').relative_to(ROOT))]
            result=subprocess.run(command, cwd=ROOT, capture_output=True, text=True, timeout=120)
            self.assertNotEqual(result.returncode, 0)
            self.assertIn(diagnostic, result.stderr)
            self.assertEqual(self.output.read_bytes(), b'old sentinel')

    def test_exact_header_entry_and_signed_relocation(self):
        self.link(); image = self.output.read_bytes()
        self.assertEqual(struct.unpack_from('<H', image, 16)[0], 2)
        self.assertEqual(struct.unpack_from('<H', image, 18)[0], MACHINE)
        self.assertEqual(struct.unpack_from('<I', image, 24)[0], 0x10000)
        self.assertEqual(struct.unpack_from('<I', image, 36)[0], FLAGS)
        self.assertEqual(struct.unpack_from('<I', image, 116)[0], 0x20000-4)

    def test_exact_machine_and_flags(self):
        for kwargs in ({'machine': 40}, {'flags': FLAGS|1}):
            (OUT/'input.o').write_bytes(object_bytes(**kwargs)); self.link(ok=False)

    def test_unknown_wire_and_missing_rule(self):
        (OUT/'input.o').write_bytes(object_bytes(wire=202)); self.link(ok=False)
        (OUT/'input.o').write_bytes(object_bytes())
        (OUT/'relocation.rules').write_text(RULES.replace('alien_abs', 'other'))
        self.link(ok=False)

    def test_rule_span_mismatch_and_assertion_failure(self):
        (OUT/'relocation.rules').write_text(RULES.replace('alien_abs 4', 'alien_abs 8'))
        self.link(ok=False)
        (OUT/'relocation.rules').write_text(RULES.replace('range r0 32 unsigned', 'range r0 8 unsigned'))
        self.link(ok=False)

    def test_function_and_entry_alignment(self):
        (OUT/'input.o').write_bytes(object_bytes(function_value=1)); self.link(ok=False)
        (OUT/'input.o').write_bytes(object_bytes(function_value=4))
        (OUT/'link.target').write_text(DESCRIPTOR.replace('entry_align 4', 'entry_align 8'))
        self.link(ok=False)

    def test_overridden_weak_definition_alignment(self):
        other=OUT/'weak.o'
        other.write_bytes(object_bytes(function_value=1, function_bind=2, symbol_bind=2))
        self.link(str(other.relative_to(ROOT)), ok=False)

    def test_abs_function_alignment(self):
        (OUT/'input.o').write_bytes(object_bytes(function_value=0x10000, function_shndx=0xfff1))
        self.link()
        self.output.write_bytes(b'old sentinel')
        (OUT/'input.o').write_bytes(object_bytes(function_value=0x10001, function_shndx=0xfff1))
        self.link(ok=False)

    def test_undefined_strong_and_weak(self):
        (OUT/'input.o').write_bytes(object_bytes(external=True)); self.link(ok=False)
        (OUT/'input.o').write_bytes(object_bytes(external=True, symbol_bind=2, addend=0)); self.link()
        self.assertEqual(struct.unpack_from('<I', self.output.read_bytes(), 116)[0], 0)

    def test_explicit_mode_and_unsupported_tls(self):
        self.link(ok=False, descriptor=False)
        self.link('--target', 'arm', ok=False)
        (OUT/'input.o').write_bytes(object_bytes(tls=True)); self.link(ok=False)

    def test_binary_memory_budget_and_explicit_rule_override(self):
        self.link('--oformat', 'binary', '--relocation-rules', str((OUT/'relocation.rules').relative_to(ROOT)))
        self.assertEqual(struct.unpack_from('<I', self.output.read_bytes(), 0)[0], 0x20000-4)
        self.output.write_bytes(b'old sentinel'); self.link('--max-memory', '64', ok=False)

    def test_script_and_duplicate_strong(self):
        script=OUT/'layout.ld'
        script.write_text('MEMORY { FLASH (rx) : ORIGIN = 0x10000, LENGTH = 64K\n RAM (rw) : ORIGIN = 0x20000, LENGTH = 64K }\nSECTIONS { .text : { *(.text*) } > FLASH\n .data : { *(.data*) } > RAM AT> FLASH\n .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM }\nENTRY(_start)\n')
        self.link('-T', str(script.relative_to(ROOT)))
        self.output.write_bytes(b'old sentinel')
        self.link(str((OUT/'input.o').relative_to(ROOT)), ok=False)

if __name__ == '__main__': unittest.main()
