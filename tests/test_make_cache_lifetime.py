"""Real production xhccm cache-boundary tests; build before running.

Uses test_make's XHCCM_COMMAND JSON argv override and default WASI module.
All writable rules and packages live below build/make-cache-tests. No build
or synthetic object/parser implementation is hidden in this test harness.
"""
from pathlib import Path
import re
import shutil
import struct
import subprocess
import tempfile
import unittest

from test_make import ROOT, command


PARSE_ERROR = 'invalid relocation rules version, syntax or bounds'
VM_ERROR = 'relocation assertion failed; original bytes unchanged'
SCRIPT = '''ENTRY(entry)
MEMORY { FLASH(rx) : ORIGIN = 0x08004000, LENGTH = 128K
         RAM(rw) : ORIGIN = 0x20002000, LENGTH = 32K }
SECTIONS { .text : { *(.text*) *(.rodata*) } > FLASH
 .data : { *(.data*) } > RAM AT> FLASH
 .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM }
'''


class MakeCacheLifetimeTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()

    def setUp(self):
        base = ROOT / 'build' / 'make-cache-tests'
        base.mkdir(parents=True, exist_ok=True)
        self.workspace = tempfile.TemporaryDirectory(prefix='case-', dir=base)
        self.addCleanup(self.workspace.cleanup)
        self.directory = Path(self.workspace.name)
        self.relative = self.directory.relative_to(ROOT).as_posix()
        (self.directory / 'layout.ld').write_text(SCRIPT)
        (self.directory / 'entry.c').write_text(
            'extern int helper(void); int entry(void){return helper();}\n')
        (self.directory / 'helper.c').write_text('int helper(void){return 7;}\n')
        self.valid_rules = (ROOT / 'packages/arm/relocation.rules').read_text()
        (self.directory / 'rules').write_text(self.valid_rules)
        (self.directory / 'invalid.rules').write_text('XHRELOC 999\n')
        for stem in ('entry', 'helper'):
            self.invoke('arm-none-eabi-gcc', '--package-root', 'packages',
                        '-c', f'{self.relative}/{stem}.c',
                        '-o', f'{self.relative}/{stem}.o')
        self.assert_arm_call_relocation(self.directory / 'entry.o')

    def invoke(self, *args):
        result = subprocess.run([*self.command, *args], cwd=ROOT,
                                capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def assert_arm_call_relocation(self, path):
        data = path.read_bytes()
        self.assertEqual(data[:6], b'\x7fELF\x01\x01')
        self.assertEqual(struct.unpack_from('<H', data, 18)[0], 40)
        section_offset = struct.unpack_from('<I', data, 32)[0]
        section_size, section_count = struct.unpack_from('<HH', data, 46)
        relocation_types = []
        for index in range(section_count):
            section = struct.unpack_from('<10I', data,
                                         section_offset + index * section_size)
            if section[1] == 9:  # SHT_REL: production ARM call relocation.
                self.assertEqual(section[9], 8)
                for offset in range(section[4], section[4] + section[5], 8):
                    relocation_types.append(struct.unpack_from('<I', data, offset + 4)[0] & 255)
        self.assertIn(10, relocation_types, 'entry.o must contain R_ARM_THM_CALL')

    def run_make(self, recipes, success=True, force=False):
        (self.directory / 'Makefile').write_text(recipes)
        result = subprocess.run(
            [*self.command, 'make', *(['-B'] if force else []), '-C', self.relative],
            cwd=ROOT, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
        return result

    def link(self, output, binary=False, driver=False):
        if driver:
            tool = 'arm-none-eabi-gcc --package-root private-packages --entry entry'
        else:
            tool = 'xhlinker --target=arm --relocation-rules rules -e entry'
        fmt = ' --oformat=binary' if binary else ''
        return f'{tool} -T layout.ld{fmt} -o {output} entry.o helper.o'

    def baseline(self, binary=False, driver=False):
        output = 'reference.bin' if binary else 'reference.elf'
        self.run_make('.PHONY: all\nall:\n\t' + self.link(output, binary, driver) + '\n')
        return (self.directory / output).read_bytes()

    def private_package(self):
        # Driver applies relocation paths from its package descriptor; it has no
        # --relocation-rules override. Copy ARM only, never mutate real packages.
        shutil.copytree(ROOT / 'packages/arm', self.directory / 'private-packages/arm')

    def failing_rules(self):
        rules, count = re.subn(
            r'(?m)^rule ELF_THM_CALL 4\n.*?^end$',
            'rule ELF_THM_CALL 4\nconst r0 2\nrange r0 1 unsigned\nwrite r0 0 4\nend',
            self.valid_rules, flags=re.DOTALL)
        self.assertEqual(count, 1)
        return rules

    def assert_ignored_failure_reloads(self, driver):
        if driver:
            self.private_package()
            rules = 'private-packages/arm/relocation.rules'
        else:
            rules = 'rules'
        (self.directory / rules).write_text(self.failing_rules())
        sentinel = b'preexisting failed-link output\n'
        (self.directory / 'first.elf').write_bytes(sentinel)
        second_sentinel = b'preexisting second output\n'
        (self.directory / 'second.bin').write_bytes(second_sentinel)
        # Same driver package or same explicit linker path on BOTH invocations:
        # path changes would independently invalidate the cache and hide defects.
        result = self.run_make(
            '.PHONY: all first\nall: second.bin\nfirst:\n\t-' +
            self.link('first.elf', driver=driver) + '\n\tcp invalid.rules ' + rules +
            '\nsecond.bin: first\n\t' + self.link('second.bin', True, driver) + '\n',
            success=False, force=True)
        self.assertIn(VM_ERROR, result.stderr)
        self.assertIn('(ignored)', result.stderr)
        self.assertIn(PARSE_ERROR, result.stderr)
        self.assertLess(result.stderr.index(VM_ERROR), result.stderr.index('(ignored)'))
        self.assertLess(result.stderr.index('(ignored)'), result.stderr.index(PARSE_ERROR))
        self.assertEqual(result.stderr.count(VM_ERROR), 1)
        self.assertEqual((self.directory / 'first.elf').read_bytes(), sentinel)
        self.assertEqual((self.directory / 'second.bin').read_bytes(), second_sentinel)
        self.assertEqual(result.stdout.count(' -T layout.ld'), 2)

    def test_two_arm_links_same_process_match_fresh_baselines(self):
        elf = self.baseline()
        binary = self.baseline(binary=True)
        result = self.run_make(
            'all: second.bin\nfirst.elf:\n\t' + self.link('first.elf') +
            '\nsecond.bin: first.elf\n\t' + self.link('second.bin', True) + '\n')
        self.assertEqual(result.stdout.count('xhlinker --target=arm'), 2)
        self.assertEqual((self.directory / 'first.elf').read_bytes(), elf)
        self.assertEqual((self.directory / 'second.bin').read_bytes(), binary)

    def test_second_link_reloads_same_rule_path_after_success(self):
        elf = self.baseline()
        for existing in (False, True):
            with self.subTest(existing_output=existing):
                (self.directory / 'rules').write_text(self.valid_rules)
                second = self.directory / 'second.bin'
                if existing:
                    second.write_bytes(b'unchanged sentinel\n')
                # Independent first outputs also support no-replace runtimes.
                first = f'first-existing-{int(existing)}.elf'
                result = self.run_make(
                    f'all: second.bin\n{first}:\n\t' + self.link(first) +
                    f'\n\tcp invalid.rules rules\nsecond.bin: {first}\n\t' +
                    self.link('second.bin', True) + '\n', success=False, force=True)
                self.assertEqual((self.directory / first).read_bytes(), elf)
                self.assertEqual(result.stdout.count('xhlinker --target=arm'), 2)
                self.assertIn(PARSE_ERROR, result.stderr)
                if existing:
                    self.assertEqual(second.read_bytes(), b'unchanged sentinel\n')
                else:
                    self.assertFalse(second.exists())

    def test_ignored_link_failure_releases_populated_cache(self):
        self.assert_ignored_failure_reloads(driver=False)

    def test_driver_link_recipe_releases_populated_cache(self):
        self.private_package()
        elf = self.baseline(driver=True)
        result = self.run_make(
            'all: second.bin\nfirst.elf:\n\t' + self.link('first.elf', driver=True) +
            '\n\tcp invalid.rules private-packages/arm/relocation.rules\n'
            'second.bin: first.elf\n\t' + self.link('second.bin', True, driver=True) + '\n',
            success=False)
        self.assertEqual((self.directory / 'first.elf').read_bytes(), elf)
        self.assertEqual(result.stdout.count('arm-none-eabi-gcc --package-root private-packages'), 2)
        self.assertIn(PARSE_ERROR, result.stderr)
        self.assertFalse((self.directory / 'second.bin').exists())

    def test_ignored_driver_link_failure_releases_populated_cache(self):
        self.assert_ignored_failure_reloads(driver=True)


if __name__ == '__main__':
    unittest.main()
