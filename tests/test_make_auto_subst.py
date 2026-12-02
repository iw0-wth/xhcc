"""Automatic-variable substitution references; build xhccm separately first.

XHCCM_COMMAND can select a private native make harness for expansion tests.
XHCCM_AUTO_SUBST_EXPANSION_ONLY=1 skips actual compiler/depfile integration.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_make import ROOT, command


class AutoSubstitutionTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()
        cls.gnu = os.environ.get('GNU_MAKE') or shutil.which('make')
        if not cls.gnu and Path(r'D:\msys64\usr\bin\make.exe').exists():
            cls.gnu = r'D:\msys64\usr\bin\make.exe'

    def dry_fixture(self, text, expected, files=(), oracle=True):
        tools = [self.command + ['make']]
        if oracle and self.gnu:
            tools.append([self.gnu, '-rR', '--no-print-directory'])
        for tool in tools:
            with self.subTest(tool=tool), tempfile.TemporaryDirectory(
                    prefix='make-auto-subst-', dir=ROOT) as tmp:
                directory = Path(tmp)
                (directory / 'Makefile').write_text(text)
                (directory / 'sentinel').write_bytes(b'preserve sentinel\n')
                for name in files:
                    (directory / name).write_text('input\n')
                before = {p.name: p.read_bytes() for p in directory.iterdir()}
                result = subprocess.run(
                    [*tool, '-n', '-C', directory.relative_to(ROOT).as_posix()],
                    cwd=ROOT, text=True, capture_output=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                self.assertEqual(result.stdout, expected)
                self.assertEqual(before, {p.name: p.read_bytes() for p in directory.iterdir()})

    def test_two_object_depfile_commands(self):
        self.dry_fixture('all: one.o two.o\n%.o: %.c\n'
                         '\tcc -MD -MP -MF $(@:.o=.d) -c $< -o $@\n',
                         'cc -MD -MP -MF one.d -c one.c -o one.o\n'
                         'cc -MD -MP -MF two.d -c two.c -o two.o\n',
                         files=('one.c', 'two.c'))

    def test_all_seven_automatic_names(self):
        self.dry_fixture('all: out.o\nout.o: a.o b.o a.o | order.o\n'
                         '\techo $(@:.o=.d) $(<:%.o=%.i) $(^:%.o=%.d) '
                         '$(?:.o=.new) $(|:.o=.ord) $(+:.o=.plus)\n',
                         'echo out.d a.i a.d b.d a.new b.new order.ord a.plus b.plus a.plus\n',
                         files=('a.o', 'b.o', 'order.o'))
        self.dry_fixture('all: sample.o\n%.o: %.c\n\techo $(*:%=pre-%) $(<:%.c=%.i)\n',
                         'echo pre-sample sample.i\n', files=('sample.c',))

    def test_expanded_name_and_replacement(self):
        self.dry_fixture('NAME = @\nFROM = .o\nTO = .d\nall: out.o\nout.o:\n'
                         '\techo $($(NAME):$(FROM)=$(TO))\n', 'echo out.d\n')

    def test_auto_overrides_global_but_global_expands_outside_recipe(self):
        self.dry_fixture('@ = $(BASE)\nBASE = global.o\nOUT := $(@:.o=.d)\n'
                         'all: local.o\nlocal.o:\n\techo $(OUT) $(@:.o=.d)\n',
                         'echo global.d local.d\n')

    def test_ordinary_recursive_and_simple_values_expand_once(self):
        self.dry_fixture('BASE = one.o\nR = $(info RECURSIVE)$(BASE)\n'
                         'S := $$(BASE).o\nall:\n\techo $(R:.o=.d) $(S:.o=.d)\n',
                         'RECURSIVE\necho one.d $(BASE).d\n')

    def test_literal_dollar_and_percent_in_automatic_values(self):
        self.dry_fixture('all: cash$$tag.o\ncash$$tag.o: part%name.c\n'
                         '\techo $(@:.o=.d) $(<:%.c=%.i) $(^:%.c=%.d)\n',
                         'echo cash$tag.d part%name.i part%name.d\n',
                         files=('part%name.c',))

    def test_empty_and_unmatched_auto_values(self):
        self.dry_fixture('all:\n\techo [$(@:.x=.d)] [$(<:.c=.i)] [$(^:%.o=%.d)] '
                         '[$(*:%=x%)] [$(?:.o=.d)] [$(|:.o=.d)] [$(+:.o=.d)]\n',
                         'echo [all] [] [] [] [] [] []\n')

    def test_quoted_dependency_uses_existing_word_splitting(self):
        # GNU make does not accept this subset's quoted prerequisite syntax.
        self.dry_fixture('all: "space name.o"\n\techo $(^:.o=.d)\n',
                         'echo space name.d\n', files=('space name.o',), oracle=False)

    def test_actual_compiler_writes_P_dependencies(self):
        if os.environ.get('XHCCM_AUTO_SUBST_EXPANSION_ONLY') == '1':
            self.skipTest('private expansion harness has no compiler')
        with tempfile.TemporaryDirectory(prefix='make-auto-dep-', dir=ROOT) as tmp:
            directory = Path(tmp)
            (directory / 'hdr.h').write_text('#define VALUE 7\n')
            for name in ('one', 'two'):
                (directory / (name + '.c')).write_text(
                    '#include "hdr.h"\nint ' + name + '(void){return VALUE;}\n')
            (directory / 'Makefile').write_text(
                'all: one.o two.o\n%.o: %.c\n'
                '\t$(CC) --package-root ../packages -MD -MP -MF $(@:.o=.P) -c $< -o $@\n')
            result = subprocess.run(
                [*self.command, 'make', 'arm-none-eabi-gcc', '-C',
                 directory.relative_to(ROOT).as_posix()], cwd=ROOT,
                text=True, capture_output=True, timeout=90)
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
            for name in ('one', 'two'):
                self.assertIn('-MF ' + name + '.P -c ' + name + '.c', result.stdout)
                self.assertEqual((directory / (name + '.o')).read_bytes()[:4], b'\x7fELF')
                dependency = (directory / (name + '.P')).read_text()
                self.assertIn(name + '.o:', dependency)
                self.assertIn(name + '.c', dependency)
                self.assertIn('hdr.h', dependency)
                self.assertTrue(any(line.strip().endswith('hdr.h:')
                                    for line in dependency.splitlines()), dependency)


if __name__ == '__main__':
    unittest.main()
