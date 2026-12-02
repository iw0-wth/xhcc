"""Bounded user-macro define/call contract, compared with GNU make -rR.

Set XHCCM_COMMAND for the production runtime (as in test_make.py).  Builtin
call targets and recursive recipe '+' are intentionally diagnosed as unsupported.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test_make import ROOT, command


class DefineCallTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()
        cls.gnu = os.environ.get('GNU_MAKE') or shutil.which('make')
        if not cls.gnu and Path(r'D:\msys64\usr\bin\make.exe').exists():
            cls.gnu = r'D:\msys64\usr\bin\make.exe'

    def fixture(self, text, args=(), dry=True, oracle=True, error=None, files=(), objects=()):
        results = []
        tools = [self.command + ['make']]
        if oracle and self.gnu:
            tools.append([self.gnu, '-rR', '--no-print-directory'])
        for tool in tools:
            with tempfile.TemporaryDirectory(prefix='make-define-', dir=ROOT) as tmp:
                directory = Path(tmp)
                (directory / 'Makefile').write_text(text)
                for name in files:
                    (directory / name).write_text('int value(void){return 7;}\n')
                env = dict(os.environ)
                if os.name == 'nt':
                    env['PATH'] = r'D:\msys64\usr\bin;' + env.get('PATH', '')
                result = subprocess.run([*tool, *(['-n'] if dry else []), *args,
                                         '-C', directory.relative_to(ROOT).as_posix()],
                                        cwd=ROOT, env=env, text=True, capture_output=True, timeout=90)
                self.assertEqual(result.returncode == 0, error is None, result.stdout + result.stderr)
                if error:
                    self.assertIn(error, result.stderr)
                for name in objects:
                    data = (directory / name).read_bytes()
                    self.assertEqual(data[:4], b'\x7fELF', name)
                    self.assertGreater(len(data), 64, name)
                results.append(result)
        if len(results) == 2:
            self.assertEqual(results[0].stdout, results[1].stdout)
        return results[0]

    def test_deferred_body_value_flavor_blank_tabs_comments(self):
        self.fixture('NAME = body\nX = before\ndefine $(NAME)\n$(X)\n\n\t# body comment\nendef\n'
                     'X = after\n$(info BEGIN[$(value body)]END)\n$(info EXP[$(body)]END)\n'
                     '$(info FLAVOR=$(flavor body))\nall:\n\techo done\n')

    def test_define_operators_and_precedence(self):
        self.fixture('X = before\ndefine A :=\n$(X) $$literal\nendef\nX = after\n'
                     'define A +=\n$(X)\nendef\ndefine B ?=\nfirst\nendef\n'
                     'define B ?=\nsecond\nendef\ndefine C\nignored\nendef\n'
                     'override define D\nforced\nendef\n'
                     'all:\n\techo [$(A)] [$(B)] [$(C)] [$(D)] $(flavor A) $(origin D)\n',
                     args=['C=command', 'D=command'])
        self.fixture('define X :=\n$(info PHASE)$$literal\nendef\nall:\n\techo $(X)\n', args=['X=command'])

    def test_nested_defines_are_text_and_inactive_body_is_skipped(self):
        self.fixture('ifeq (no,yes)\ndefine BAD ! = stuff\nendif\ndefine inner\nelse\nendef\nendef\nendif\n'
                     'define outer\ndefine inner   \nifeq (bad,bad)\n# literal\nendef\nendef\n'
                     '$(info RAW[$(value outer)])\nall:\n\techo good\n')

    def test_override_define_inside_body_is_literal(self):
        text = ('define outer\noverride define inner   \nendef\n'
                '$(info RAW[$(value outer)])\nall:\n\techo good\n')
        self.fixture(text)
        self.fixture(text + 'endef\n', oracle=False, error='stray endef')

    def test_define_continuation(self):
        self.fixture('define BODY\nleft   \\\n    right\n\nendef\n$(info [$(value BODY)])\nall:\n\techo good\n')

    def test_define_continuation_backslash_parity(self):
        for count in range(1, 6):
            with self.subTest(backslashes=count):
                self.fixture('define BODY\nleft ' + '\\' * count + '\n    right\nendef\n'
                             '$(info [$(value BODY)])\nall:\n\techo done\n')

    def test_call_eager_once_whitespace_empty_and_nested_commas(self):
        self.fixture('comma := ,\nf = [$(0)][$(1)][$(2)][$(3)][$(4)]\n'
                     'g = $(call f,$(1),$(2),$(3),$(4))\n'
                     '$(info A=$(call g,$(info ONCE)Q$$x,  two  ,,a$(comma)b))\n'
                     '$(info P=$(call f,a(b,c),d))\n'
                     '$(info U=$(call absent,$(info UNDEFINED-EAGER)))\nall:\n\techo done\n')

    def test_call_scope_shadow_restore_and_single_character_simple(self):
        self.fixture('0 = global0\n1 = global1\n2 = global2\n3 = global3\n99 = global99\n'
                     'f = [$(0)][$1][$(2)][$(3)][$(99)]\n'
                     'g = $(call f,X) / $(2) / $(3)\n'
                     '$(info DIRECT=$(call f,Q$$x))\n$(info NEST=$(call g,A,B,C))\n'
                     '$(info RESTORE=$(0):$(1):$(2):$(3))\nall:\n\techo done\n',args=['1=command'])

    def test_multiline_recipe_prefixes_and_execution(self):
        text = ('define run\necho first\n@echo quiet\n-cp absent-source absent-dest\n'
                '@ - echo spaced\n@# comment\necho last\nendef\nall:\n\t$(call run)\n')
        self.fixture(text)
        self.fixture(text, dry=False)
        self.fixture(text.replace('$(call run)\n', '@-$(call run)\n'), dry=False)
        self.fixture(text.replace('$(call run)\n', '@ -$(call run)\n'), dry=False)

    def test_two_source_compiler_macros(self):
        text = ('define compile_c\n@echo CC $<\n$(CC) --package-root ../packages -c "$<" -o "$@"\n'
                '@echo DONE $@ $(1)\nendef\nall: one.o two.o\n%.o: %.c\n\t$(call compile_c,argument)\n')
        self.fixture(text, args=['CC=arm-none-eabi-gcc'], files=['one.c','two.c'])
        # Actual production compilation is checked when running against xhccm;
        # the private native harness additionally records exact driver argv.
        self.fixture(text, args=['CC=arm-none-eabi-gcc'], files=['one.c','two.c'], dry=False, oracle=False,
                     objects=() if os.environ.get('XHCCM_TEST_STUB') else ('one.o','two.o'))

    def test_diagnostics(self):
        cases = [
            ('define X\nbody\n', 'missing endef'),
            ('endef\n', 'stray endef'),
            ('define X !=\nbody\nendef\n', 'unsupported define operator'),
            ('define X ::=\nbody\nendef\n', 'unsupported define operator'),
            ('define X\n' * 33, 'define nesting limit'),
            ('f = $(call f)\nall:\n\techo $(call f)\n', 'recursive variable expansion'),
            ('all:\n\techo $(call sort,a b)\n', 'builtin call target unsupported'),
            ('all:\n\techo $(call f,' + ','.join(['x']*65) + ')\n', 'call argument limit'),
            ('define X\n+echo hi\nendef\nall:\n\t$(X)\n', 'recursive recipe prefix unsupported'),
            ('define X\necho hi && echo bad\nendef\nall:\n\t$(X)\n', 'unsupported shell operator'),
        ]
        for text, message in cases:
            with self.subTest(message=message):
                self.fixture(text, dry=False, oracle=False, error=message)

    def test_text_limit(self):
        self.fixture('define X\n' + 'x'*262145 + '\nendef\nall:\n', oracle=False,
                     error='expanded text limit')


if __name__ == '__main__':
    unittest.main()
