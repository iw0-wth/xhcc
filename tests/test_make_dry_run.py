"""Dry-run prints expanded command text; execution remains a shell-free subset.

XHCCM_COMMAND selects a private native harness or the production runtime.
GNU make is an output oracle only for supported make expansion and prefixes.
"""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from test_make import ROOT, command


class DryRunTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()
        cls.gnu = os.environ.get('GNU_MAKE') or shutil.which('make')
        if not cls.gnu and Path(r'D:\msys64\usr\bin\make.exe').exists():
            cls.gnu = r'D:\msys64\usr\bin\make.exe'

    def fixture(self, text, *, dry=True, oracle=True, error=None, args=()):
        tools = [self.command + ['make']]
        if oracle and self.gnu:
            tools.append([self.gnu, '-rR', '--no-print-directory'])
        results = []
        for tool in tools:
            with tempfile.TemporaryDirectory(prefix='make-dry-', dir=ROOT) as tmp:
                directory = Path(tmp)
                (directory / 'Makefile').write_text(text)
                (directory / 'sentinel').write_bytes(b'preserve sentinel\n')
                (directory / 'output.o').write_bytes(b'preserve output\n')
                (directory / 'input.c').write_text('int value(void){return 7;}\n')
                before = {p.name: p.read_bytes() for p in directory.iterdir()}
                env = dict(os.environ)
                if os.name == 'nt':
                    env['PATH'] = r'D:\msys64\usr\bin;' + env.get('PATH', '')
                result = subprocess.run(
                    [*tool, *(['-n'] if dry else []), *args, '-C',
                     directory.relative_to(ROOT).as_posix()],
                    cwd=ROOT, env=env, text=True, capture_output=True, timeout=90)
                self.assertEqual(result.returncode == 0, error is None,
                                 result.stdout + result.stderr)
                if error:
                    self.assertIn(error, result.stderr)
                self.assertEqual(before, {p.name: p.read_bytes() for p in directory.iterdir()},
                                 result.stdout + result.stderr)
                results.append(result)
        if len(results) == 2:
            self.assertEqual(results[0].stdout, results[1].stdout)
        return results[0]

    def test_shell_command_text_is_printed_without_execution(self):
        recipes = [
            'echo one | cat > marker',
            'echo changed > sentinel',
            'echo changed >> sentinel',
            'cat < sentinel > marker',
            'rm -f sentinel; echo changed > marker',
            'echo one && echo two > marker',
            'echo one || echo two > marker',
            'echo `touch marker`',
            'echo $$(touch marker)',
            'this-command-does-not-exist --flag > marker',
            'echo "unterminated',
            'echo \'unterminated',
        ]
        for recipe in recipes:
            with self.subTest(recipe=recipe):
                result = self.fixture('all:\n\t' + recipe + '\n')
                self.assertEqual(result.stdout, recipe.replace('$$', '$') + '\n')

    def test_dry_run_skips_builtins_and_compiler_dispatch(self):
        result = self.fixture('all:\n\trm -f sentinel\n\tmkdir -p marker\n'
                              '\tcp input.c output.o\n'
                              '\tarm-none-eabi-gcc -c input.c -o output.o\n'
                              '\txhlinker -o output.o\n')
        self.assertNotIn('DRIVER:', result.stdout)

    def test_unknown_command_is_printed_literally(self):
        result = self.fixture('all:\n\tmissing-tool -n --literal "two words"\n')
        self.assertEqual(result.stdout, 'missing-tool -n --literal "two words"\n')
        self.fixture('all:\n\tmissing-tool -n --literal "two words"\n',
                     dry=False, oracle=False, error='unknown compiler/command')

    def test_nested_multiline_define_prefixes_and_comments(self):
        text = ('define inner\n@echo first | cat > marker\n-echo second >> sentinel\n'
                '@ - echo spaced\n@# comment with | > &&\n\necho last\nendef\n'
                'define outer\n$(call inner)\n@missing-tool --flag\nendef\n'
                'all:\n\tPREFIX$(call outer)\n')
        expected = ('echo first | cat > marker\necho second >> sentinel\n'
                    'echo spaced\n# comment with | > &&\necho last\n'
                    'missing-tool --flag\n')
        for prefix in ('', '@', '-', '@-', '@ -'):
            for args in ((), ('-s',)):
                with self.subTest(prefix=prefix, args=args):
                    self.assertEqual(self.fixture(text.replace('PREFIX', prefix),
                                                  args=args).stdout, expected)

    def test_recipe_expansion_info_and_error_still_run(self):
        result = self.fixture('all:\n\t$(info EXPANDED)echo printed > marker\n')
        self.assertEqual(result.stdout, 'EXPANDED\necho printed > marker\n')
        result = self.fixture('all:\n\t$(info BEFORE)$(error STOP)echo hidden > marker\n',
                              error='STOP')
        self.assertEqual(result.stdout, 'BEFORE\n')

    def test_shell_make_function_remains_unsupported(self):
        self.fixture('all:\n\techo $(shell touch marker)\n', oracle=False,
                     error='unsupported make function: shell')

    def test_recursive_prefix_remains_unsupported_without_execution(self):
        for text in ('all:\n\t+echo changed > sentinel\n',
                     'define run\n+echo changed > sentinel\nendef\nall:\n\t$(run)\n'):
            with self.subTest(text=text):
                self.fixture(text, oracle=False, error='recursive recipe prefix unsupported')

    def test_actual_execution_validates_before_dispatch(self):
        recipes = [
            'rm -f sentinel | missing-tool',
            'rm -f sentinel > marker',
            'cp input.c output.o && missing-tool',
            'mkdir -p marker; missing-tool',
            'arm-none-eabi-gcc -c input.c -o output.o | missing-tool',
            'xhlinker -o output.o > marker',
        ]
        for recipe in recipes:
            with self.subTest(recipe=recipe):
                self.fixture('all:\n\t' + recipe + '\n', dry=False, oracle=False,
                             error='unsupported shell operator')
        self.fixture('all:\n\trm -f sentinel "unterminated\n', dry=False,
                     oracle=False, error='unterminated quote')


if __name__ == '__main__':
    unittest.main()
