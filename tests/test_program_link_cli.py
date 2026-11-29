"""Fixed production compilers + xhlinker, externally described ELF32 targets.

Wait for the current production build before running; XH_PROGRAM_APP_DIR selects
all four immutable apps. No app is built by this test. ET_EXEC loading below is
independent of the object linker in the example consumer.
"""
from pathlib import Path
import json
import shutil
import struct
import unittest

import test_program_engine_cli as engine_cli
from test_program_engine_cli import ROOT, EXAMPLES, TARGETS, COMPILERS
from consumer import elf_object, execute

RESOURCES = EXAMPLES / 'link_resources'


def elf_sections(data):
    assert data[:7] == b'\x7fELF\x01\x01\x01'
    off = struct.unpack_from('<I', data, 32)[0]
    size, count, names = struct.unpack_from('<HHH', data, 46)
    sections = [struct.unpack_from('<10I', data, off + i * size) for i in range(count)]
    return off, size, sections


def linked_image(data):
    """Load real PT_LOAD bytes and absolute ELF symbols, with no relocation pass."""
    assert struct.unpack_from('<H', data, 16)[0] == 2  # ET_EXEC
    entry, phoff = struct.unpack_from('<II', data, 24)
    phsize, phcount = struct.unpack_from('<HH', data, 42)
    loads = [struct.unpack_from('<8I', data, phoff + i * phsize) for i in range(phcount)]
    flash = [p for p in loads if p[0] == 1 and p[6] & 1]
    assert flash, 'executable PT_LOAD required'
    base = min(p[2] for p in flash)
    end = max(p[2] + p[4] for p in flash)
    image = bytearray(end - base)
    for _, off, address, physical, filesz, memsz, flags, align in flash:
        assert physical == address and filesz <= memsz
        image[address-base:address-base+filesz] = data[off:off+filesz]
    _, _, sections = elf_sections(data)
    symbols = []
    for section in sections:
        if section[1] != 2:
            continue
        strings = sections[section[6]]
        strings = data[strings[4]:strings[4]+strings[5]]
        for at in range(section[4], section[4] + section[5], section[9]):
            name, value, size, info, visibility, index = struct.unpack_from('<IIIBBH', data, at)
            if name and index and (info & 15) == 2:
                stop = strings.index(b'\0', name)
                symbols.append(dict(name=strings[name:stop].decode(), offset=value, size=size))
    assert any(s['name'] == 'entry' and s['offset'] == entry for s in symbols)
    return image, symbols, base, entry


class ProgramLinkCLI(unittest.TestCase):
    setUpClass = classmethod(engine_cli.ProgramEngineCLI.setUpClass.__func__)
    tearDownClass = classmethod(engine_cli.ProgramEngineCLI.tearDownClass.__func__)
    tearDown = engine_cli.ProgramEngineCLI.tearDown
    relative = staticmethod(engine_cli.ProgramEngineCLI.relative)
    invoke = engine_cli.ProgramEngineCLI.invoke
    compile = engine_cli.ProgramEngineCLI.compile
    reject_preserving_output = engine_cli.ProgramEngineCLI.reject_preserving_output

    def setUp(self):
        engine_cli.ProgramEngineCLI.setUp(self)
        self.resources = self.work / 'link_resources'
        shutil.copytree(RESOURCES, self.resources)

    def pair(self, app='xhccn', isa='simple32', cpu=None):
        outputs = []
        for name in ('entry', 'increment'):
            path = self.work / f'{app}-{isa}-{cpu or "default"}-{name}.o'
            self.compile(app, isa, self.work / (name + '.c'), path, cpu)
            outputs.append(path)
        caller, callee = map(lambda p: elf_object(p.read_bytes()), outputs)
        self.assertEqual({s['name'] for s in caller['symbols'] if s['name']}, {'entry', 'increment'})
        self.assertEqual({s['name'] for s in callee['symbols'] if s['name']}, {'increment'})
        self.assertTrue(caller['relocations'])
        return outputs

    def link_args(self, objects, isa='simple32', base=0x10000, descriptor=None, rules=None):
        args = ['--link-target', self.relative(descriptor or self.resources / (isa + '.target')),
                '--relocation-rules', self.relative(rules or self.resources / 'relocation.rules'),
                '-e', 'entry', '--text', hex(base), '--data', '0x20000']
        return args + [self.relative(p) for p in objects]

    def link_and_execute(self, objects, isa, cpu, base=0x10000, extra=()):
        output = self.work / 'linked.elf'
        self.invoke('xhlinker', *self.link_args(objects, isa, base), *extra,
                    '-o', self.relative(output))
        image, symbols, actual_base, entry = linked_image(output.read_bytes())
        self.assertEqual(actual_base, base)
        self.assertEqual(execute(image, symbols, cpu, entry='entry', image_base=base), 42)
        raw = self.work / 'linked.bin'
        self.invoke('xhlinker', *self.link_args(objects, isa, base), *extra,
                    '--oformat', 'binary', '-o', self.relative(raw))
        self.assertEqual(raw.read_bytes(), image)
        # Independently inspect every CALL relocation in the original objects.
        destination = next(s['offset'] for s in symbols if s['name'] == 'increment')
        caller = elf_object(objects[0].read_bytes())
        origin = next(s['offset'] for s in symbols if s['name'] == 'entry')
        original_entry = next(s['offset'] for s in caller['symbols'] if s['name'] == 'entry')
        for at, si, addend in caller['relocations']:
            patched = struct.unpack_from('<I', image, origin-base-original_entry+at)[0]
            self.assertEqual(patched, destination + addend)
        return bytes(image)

    def test_three_compilers_two_isas_two_cpus_real_exec_and_binary(self):
        for app in COMPILERS:
            for isa, (_, _, cpus, _, _) in TARGETS.items():
                for cpu in cpus:
                    with self.subTest(app=app, isa=isa, cpu=cpu):
                        objects = self.pair(app, isa, cpu)
                        self.link_and_execute(objects, isa, cpu)
                        self.records.append(dict(scope='dedicated xhlinker real ET_EXEC and binary',
                                                 compiler=app, isa=isa, cpu=cpu, result=42,
                                                 package_sha256=self.package_hashes[isa]))

    def test_changed_virtual_base_changes_call_bytes_without_changing_execution(self):
        for isa, (_, _, cpus, _, _) in TARGETS.items():
            objects = self.pair(isa=isa)
            low = self.link_and_execute(objects, isa, cpus[0], 0x10000)
            high = self.link_and_execute(objects, isa, cpus[0], 0x230000)
            self.assertNotEqual(low, high)

    def test_control_flow_at_real_virtual_addresses(self):
        for isa, (_, _, cpus, _, _) in TARGETS.items():
            for cpu in cpus:
                obj = self.work / (cpu + '-control.o')
                self.compile('xhccn', isa, self.work / 'control.c', obj, cpu)
                out = self.work / 'control.elf'
                self.invoke('xhlinker', *self.link_args([obj], isa), '-o', self.relative(out))
                image, symbols, base, _ = linked_image(out.read_bytes())
                self.assertEqual(execute(image, symbols, cpu, entry='entry', image_base=base), 42)

    def reject_link(self, objects, descriptor=None, rules=None, diagnostic=r'(?i)(link|reloc|target|symbol|flags|machine|rule|range|span)'):
        output = self.work / 'reject.elf'
        before = {p.name for p in self.work.iterdir()}
        self.reject_preserving_output('xhlinker', self.link_args(objects, descriptor=descriptor, rules=rules), output, diagnostic)
        self.assertEqual({p.name for p in self.work.iterdir()} - before, {output.name} - before)

    def test_descriptor_and_rule_failures_preserve_output_and_leave_no_temporaries(self):
        objects = self.pair()
        original = (self.resources / 'simple32.target').read_text()
        variants = {
            'machine': original.replace('machine 0xff00', 'machine 0xff01'),
            'flags': original.replace('flags 0', 'flags 1'),
            'REL': original.replace('relocation_format RELA', 'relocation_format REL'),
            'unmapped': original.replace('relocation 1 ABS32 4', 'relocation 2 ABS32 4'),
            'unknown-rule': original.replace('ABS32', 'MISSING_RULE'),
            'span': original.replace('ABS32 4', 'ABS32 8'),
        }
        descriptor = self.resources / 'invalid.target'
        for name, text in variants.items():
            with self.subTest(reason=name):
                descriptor.write_text(text)
                self.reject_link(objects, descriptor=descriptor)
        rules = self.resources / 'range.rules'
        rules.write_text((self.resources / 'relocation.rules').read_text().replace('range r0 32 unsigned', 'range r0 8 unsigned'))
        self.reject_link(objects, rules=rules)

    def test_undefined_strong_and_duplicate_exports_are_atomic(self):
        objects = self.pair()
        self.reject_link(objects[:1])
        self.reject_link(objects + objects[1:])

    def test_weak_data_zero_and_external_nonzero_call_guard(self):
        objects = self.pair()
        original = objects[0].read_bytes()
        _, _, sections = elf_sections(original)
        symtab = next(s for s in sections if s[1] == 2)
        caller = elf_object(original)
        imported = next(i for i, s in enumerate(caller['symbols']) if s['name'] == 'increment')
        weak = self.work / 'weak.o'
        for symbol_type in (1, 2):  # STT_OBJECT, STT_FUNC
            data = bytearray(original)
            data[symtab[4] + imported * 16 + 12] = (2 << 4) | symbol_type
            weak.write_bytes(data)
            if symbol_type == 1:
                output = self.work / 'weak-data.elf'
                self.invoke('xhlinker', *self.link_args([weak]), '-o', self.relative(output))
                image, symbols, base, _ = linked_image(output.read_bytes())
                entry = next(s['offset'] for s in symbols if s['name'] == 'entry')
                original_entry = next(s['offset'] for s in caller['symbols'] if s['name'] == 'entry')
                for at, _, addend in caller['relocations']:
                    self.assertEqual(struct.unpack_from('<I', image, entry-base-original_entry+at)[0], addend)
            else:
                # The descriptor has no semantic branch kind. The external
                # package explicitly refuses S=0 before any CALL is accepted.
                guard = self.resources / 'nonnull.rules'
                text = (self.resources / 'relocation.rules').read_text()
                text = text.replace('set r0 S', 'set r2 S\nconst r3 1\nsub r2 r2 r3\nrange r2 32 unsigned\nset r0 S')
                guard.write_text(text)
                self.reject_link([weak], rules=guard)

    def test_rela_wire_type_is_checked_independently_of_descriptor(self):
        objects = self.pair()
        data = bytearray(objects[0].read_bytes())
        _, _, sections = elf_sections(data)
        rela = next(s for s in sections if s[1] == 4)
        info = struct.unpack_from('<I', data, rela[4] + 4)[0]
        struct.pack_into('<I', data, rela[4] + 4, (info & ~255) | 99)
        bad = self.work / 'unknown-wire.o'
        bad.write_bytes(data)
        self.reject_link([bad, objects[1]])

    def test_relative_rule_path_and_simple_ld_script(self):
        objects = self.pair()
        script = self.work / 'layout.ld'
        script.write_text('ENTRY(entry)\nMEMORY { FLASH (rx) : ORIGIN = 0x10000, LENGTH = 64K\n RAM (rw) : ORIGIN = 0x20000, LENGTH = 64K }\nSECTIONS { .text : { *(.text*) } > FLASH\n .data : { *(.data*) } > RAM AT> FLASH\n .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM }\n')
        # The descriptor-relative default is tested without the override flag.
        args = self.link_args(objects)
        del args[2:4]
        output = self.work / 'script.elf'
        self.invoke('xhlinker', *args, '-T', self.relative(script), '-o', self.relative(output))
        image, symbols, base, _ = linked_image(output.read_bytes())
        self.assertEqual(execute(image, symbols, 'simple32-base', entry='entry', image_base=base), 42)


if __name__ == '__main__':
    unittest.main()
