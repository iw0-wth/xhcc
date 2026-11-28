"""Standalone real simple32 ELF emission, minimal cross-object link and execution.

Builds only the SDK host/IR/writer and third-party sample, natively and as WASI.
The bounded interpreter deliberately implements only this fixture's instructions;
it is not a complete ISA emulator or a production ELF linker.
"""
from pathlib import Path
import io
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
if os.name == 'nt':
    py = Path(sys.executable).parent
    os.environ['PATH'] = os.pathsep.join([
        str(py), str(py/'Library/bin'), r'D:\msys64\ucrt64\bin',
        os.environ.get('PATH', '')])
sys.path.insert(0, str(ROOT/'build/test-deps'))
from elftools.elf.elffile import ELFFile

SDK = Path(os.environ.get('WASI_SDK_PATH', r'D:\wasi-sdk-34.0-x86_64-windows'))
NATIVE = os.environ.get('CC', r'D:\msys64\ucrt64\bin\clang.exe' if os.name == 'nt' else 'clang')
WASMTIME = os.environ.get('WASMTIME', r'C:\Program Files\Wasmtime\bin\wasmtime.exe' if os.name == 'nt' else 'wasmtime')
SOURCES = ['src/engine/engine_host.c', 'src/engine/neutral_ir.c',
           'src/engine/elf_object.c',
           'examples/third-party/simple32-engine/simple32_engine.c',
           'examples/third-party/simple32-engine/elf_demo.c']


def execute_fixture(image, functions, entry, fast):
    """Execute only prolog/CONST/GET/ADD/CALL/RETURN with bounded frames/fuel."""
    def frame(address, args):
        assert address in functions, 'call target must be a function start'
        size = functions[address]
        assert size >= 4 and address + size <= len(image)
        magic, params, locals_count, result = image[address:address+4]
        assert magic == 0xa3 and params == len(args) and params <= locals_count <= 32
        assert result == 1 and address + 4 + locals_count <= address + size
        assert all(t == 1 for t in image[address+4:address+4+locals_count])
        return {'pc': address+4+locals_count, 'end': address+size,
                'locals': list(args)+[0]*(locals_count-params), 'stack': []}

    frames = [frame(entry, [])]
    for _ in range(1000):
        f = frames[-1]
        pc, end, stack = f['pc'], f['end'], f['stack']
        assert pc < end
        op = image[pc]
        pc += 1
        if op in (0x10, 0x11):
            assert op == (0x11 if fast else 0x10), 'CPU encoding mismatch'
            if not fast:
                assert pc+3 <= end and image[pc:pc+3] == b'\x04\0\0'
                pc += 3
            assert pc+4 <= end
            stack.append(struct.unpack_from('<I', image, pc)[0])
            pc += 4
        elif op == 0x20:
            assert pc < end and image[pc] < len(f['locals'])
            stack.append(f['locals'][image[pc]])
            pc += 1
        elif op == 0x30:
            assert len(stack) >= 2
            b, a = stack.pop(), stack.pop()
            stack.append((a+b) & 0xffffffff)
        elif op == 0x60:
            assert pc+4 <= end and len(frames) < 16
            target = struct.unpack_from('<I', image, pc)[0]
            pc += 4
            assert target in functions and target+4 <= len(image)
            count = image[target+1]
            assert len(stack) >= count
            args = stack[-count:] if count else []
            if count:
                del stack[-count:]
            f['pc'] = pc
            frames.append(frame(target, args))
            continue
        elif op == 0x70:
            assert len(stack) == 1 and pc == end
            value = stack.pop()
            frames.pop()
            if not frames:
                return value
            frames[-1]['stack'].append(value)
            continue
        else:
            raise AssertionError(f'unsupported fixture opcode {op:#x}')
        assert pc <= end and len(stack) <= 32
        f['pc'] = pc
    raise AssertionError('fixture fuel exhausted')


class Simple32ElfTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        (ROOT/'build').mkdir(exist_ok=True)
        cls.temp = tempfile.TemporaryDirectory(prefix='simple32-elf-', dir=ROOT/'build')
        cls.out = Path(cls.temp.name)

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def command(self, args):
        p = subprocess.run(list(map(str, args)), cwd=ROOT, capture_output=True,
                           text=True, timeout=120)
        self.assertEqual(p.returncode, 0, p.stdout+p.stderr)
        return p.stdout

    def inspect(self, path, caller, named_fixture=False):
        data = path.read_bytes()
        elf = ELFFile(io.BytesIO(data))
        self.assertEqual(elf.elfclass, 32)
        self.assertTrue(elf.little_endian)
        self.assertEqual(elf['e_type'], 'ET_REL')
        self.assertEqual(struct.unpack_from('<H', data, 18)[0], 0xff00)
        self.assertEqual(elf['e_flags'], 0)
        self.assertEqual(elf.num_segments(), 0)
        text = elf.get_section_by_name('.text')
        self.assertEqual(text['sh_type'], 'SHT_PROGBITS')
        self.assertEqual(text['sh_flags'], 6)  # SHF_ALLOC | SHF_EXECINSTR
        self.assertEqual(text['sh_addralign'], 1)
        text_index = elf.get_section_index('.text')
        symtab = elf.get_section_by_name('.symtab')
        syms = list(symtab.iter_symbols())
        expected = {'f_1': ('STB_GLOBAL', True), 'f_2': ('STB_LOCAL', True),
                    'f_3': ('STB_GLOBAL', False)} if caller else {'f_3': ('STB_GLOBAL', True)}
        names={'f_1':'entry','f_2':'bridge','f_3':'increment'} if named_fixture else {n:n for n in ['f_1','f_2','f_3']}
        expected={names[n]:v for n,v in expected.items()}
        named = {s.name: s for s in syms if s.name}
        self.assertEqual(set(named), set(expected))
        for index, symbol in enumerate(syms):
            self.assertEqual(symbol['st_info']['bind'] == 'STB_LOCAL', index < symtab['sh_info'])
        for name, (binding, defined) in expected.items():
            symbol = named[name]
            self.assertEqual(symbol['st_info']['bind'], binding)
            self.assertEqual(symbol['st_info']['type'], 'STT_FUNC')
            self.assertEqual(symbol['st_other']['visibility'], 'STV_DEFAULT')
            self.assertEqual(symbol['st_shndx'], text_index if defined else 'SHN_UNDEF')
            if defined:
                self.assertGreater(symbol['st_size'], 0)
                self.assertLessEqual(symbol['st_value']+symbol['st_size'], text['sh_size'])
            else:
                self.assertEqual((symbol['st_value'], symbol['st_size']), (0, 0))
        rela = elf.get_section_by_name('.rela.text')
        relocs = []
        if caller:
            self.assertIsNotNone(rela)
            self.assertEqual(rela['sh_type'], 'SHT_RELA')
            self.assertEqual(rela['sh_info'], text_index)
            self.assertEqual(rela['sh_link'], elf.get_section_index('.symtab'))
            self.assertEqual(rela['sh_entsize'], 12)
            for r in rela.iter_relocations():
                self.assertEqual(r['r_info_type'], 7)
                self.assertEqual(r['r_addend'], 0)  # signed explicit Elf32_Sword
                self.assertEqual(struct.unpack_from('<i', rela.data(), len(relocs)*12+8)[0], 0)
                ref = syms[r['r_info_sym']]
                offset = r['r_offset']
                owner = named[names['f_1']] if ref.name == names['f_2'] else named[names['f_2']]
                self.assertLessEqual(owner['st_value']+4, offset-1)
                self.assertLessEqual(offset+4, owner['st_value']+owner['st_size'])
                self.assertEqual(text.data()[offset-1], 0x60)
                self.assertEqual(text.data()[offset:offset+4], bytes(4))
                relocs.append((offset, ref, r['r_addend']))
            self.assertEqual([r[1].name for r in relocs], [names['f_2'], names['f_3']])
        else:
            self.assertTrue(rela is None or rela.num_relocations() == 0)
        return {'text': text.data(), 'symbols': named, 'relocs': relocs}

    def link(self, objects, entry_name='f_1'):
        """Fixture-only static link; LOCAL resolves in origin, GLOBAL by name."""
        image, bases, globals_, functions = bytearray(), [], {}, {}
        imports = exports = 0
        for obj in objects:
            bases.append(len(image))
            base = len(image)
            image.extend(obj['text'])
            for name, sym in obj['symbols'].items():
                if sym['st_shndx'] == 'SHN_UNDEF':
                    imports += 1
                    continue
                address = base+sym['st_value']
                functions[address] = sym['st_size']
                if sym['st_info']['bind'] == 'STB_GLOBAL':
                    self.assertNotIn(name, globals_)
                    globals_[name] = address
                    exports += 1
        for base, obj in zip(bases, objects):
            for offset, ref, addend in obj['relocs']:
                if ref['st_info']['bind'] == 'STB_LOCAL':
                    self.assertNotEqual(ref['st_shndx'], 'SHN_UNDEF')
                    target = base+ref['st_value']
                else:
                    self.assertIn(ref.name, globals_)
                    target = globals_[ref.name]
                struct.pack_into('<I', image, base+offset, target+addend)
        self.assertEqual((imports, exports), (1, 2))
        return image, functions, globals_[entry_name]

    def run_model(self, mode):
        out = self.out/mode
        out.mkdir()
        executable = out/('harness.wasm' if mode == 'wasi' else 'harness.exe' if os.name == 'nt' else 'harness')
        compiler = str(SDK/('bin/clang.exe' if os.name == 'nt' else 'bin/clang')) if mode == 'wasi' else NATIVE
        self.assertTrue(Path(compiler).is_file() or shutil.which(compiler), f'missing compiler: {compiler}')
        args = [compiler]
        if mode == 'wasi':
            args += ['--target=wasm32-wasip1', '-fsanitize=undefined', '-fsanitize-trap=all']
        args += ['-std=c99', '-O1', '-Wall', '-Wextra', '-Werror', '-Iinclude',
                 *SOURCES, '-o', executable]
        self.command(args)
        paths = [out/(name+'.o') for name in ('base-caller', 'base-callee', 'fast-caller', 'fast-callee','named-base-caller','named-base-callee','named-fast-caller','named-fast-callee')]
        run = [WASMTIME, 'run', '--dir=.', executable.relative_to(ROOT)] if mode == 'wasi' else [executable]
        log = self.command([*run, *[p.relative_to(ROOT) for p in paths]])
        self.assertEqual(log.count('allocations='), 8)
        other = self.out/('wasi' if mode == 'native' else 'native')
        if other.is_dir():
            for path in paths:
                self.assertEqual(path.read_bytes(), (other/path.name).read_bytes(),
                                 'native/WASI ELF bytes must match')
        objects = [self.inspect(path, i % 2 == 0, i >= 4) for i, path in enumerate(paths)]
        self.assertNotEqual(objects[0]['text'], objects[2]['text'])
        self.assertNotEqual(objects[1]['text'], objects[3]['text'])
        for cpu, fast in ((0, False), (2, True), (4, False), (6, True)):
            for pair in (objects[cpu:cpu+2], list(reversed(objects[cpu:cpu+2]))):
                image, functions, entry = self.link(pair, 'entry' if cpu >= 4 else 'f_1')
                self.assertEqual(execute_fixture(image, functions, entry, fast), 42)
        print(f'{mode}: 8 actual ELF32 RELA objects (anonymous and named IDs 3/77), machine=0xff00 type=7; '
              'direct ELF import=1 export=2 per CPU; base=42 fast=42 (both link orders)')

    def test_native(self):
        self.run_model('native')

    def test_wasi(self):
        self.run_model('wasi')


if __name__ == '__main__':
    unittest.main(verbosity=2)
