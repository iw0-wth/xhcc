"""Production make long-value/list contracts; build xhccm separately first."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test_make import command, ROOT


class LongLists(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()

    def run_fixture(self, text, success=True, dry=True, files=()):
        with tempfile.TemporaryDirectory(prefix='make-long-', dir=ROOT) as directory:
            path = Path(directory)
            (path / 'Makefile').write_text(text)
            for name in files:
                target = path / name
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_text('leaf')
            result = subprocess.run([*self.command, 'make', *(['-n'] if dry else []),
                                     '-C', path.relative_to(ROOT).as_posix()],
                                    cwd=ROOT, text=True, capture_output=True, timeout=90)
            self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
            return result

    def test_recursive_objects_and_automatic_lists(self):
        for count in (140, 512):
            with self.subTest(count=count):
                names = [f'core_module_{i:04d}' for i in range(count)]
                objects = [f'build-long-directory/{name}.o' for name in names]
                joined = ' '.join(objects)
                text = ('N = ' + ' '.join(names) + '\n'
                        'OBJ = $(addprefix build-long-directory/,$(addsuffix .o,$(N)))\n'
                        'all: $(OBJ) $(OBJ)\n\techo $^\n\techo $+\n\techo $?\n')
                result = self.run_fixture(text, files=objects)
                self.assertEqual(result.stdout.splitlines(), ['echo ' + joined,
                                 'echo ' + joined + ' ' + joined, 'echo ' + joined])

    def test_long_function_lists(self):
        names = [f'src/module_{i:04d}.c' for i in range(512)]
        text = ('N = ' + ' '.join(reversed(names)) + '\n'
                'O = $(addprefix build/,$(patsubst %.c,%.o,$(sort $(filter-out %.h,$(filter %.c,$(N))))))\n'
                'F = $(foreach x,$(O),$(addsuffix .done,$(x)))\n'
                'all:\n\techo $(F)\n')
        expected = 'echo ' + ' '.join('build/' + n[:-2] + '.o.done' for n in names)
        self.assertEqual(self.run_fixture(text).stdout.strip(), expected)

    def test_physical_and_continued_lines(self):
        value = 'a' * 8192
        text = 'V := ' + value[:4000] + '\\\n' + value[4000:] + '\nall:\n\techo $(V)\n'
        self.assertEqual(self.run_fixture(text).stdout.strip(), 'echo ' + value[:4000] + ' ' + value[4000:])

    def test_word_limit_exact(self):
        text = 'V = ' + ' '.join(['x'] * 8192) + '\nall:\n\techo $(words $(V))\n'
        self.assertEqual(self.run_fixture(text).stdout.strip(), 'echo 8192')
        text = text.replace('V = ', 'V = x ', 1)
        self.assertIn('word list limit (8192 words)', self.run_fixture(text, False).stderr)

    def test_text_limit_exact(self):
        # Recursive doubling avoids an over-limit physical source line.
        declarations = 'A = ' + 'x' * 1024 + '\n'
        for i in range(8):
            declarations += f'A{i} = $({"A" if i == 0 else "A" + str(i-1)})$({"A" if i == 0 else "A" + str(i-1)})\n'
        result = self.run_fixture(declarations + 'all:\n\techo $(words $(A7))\n')
        self.assertEqual(result.stdout.strip(), 'echo 1')
        result = self.run_fixture(declarations + 'all:\n\techo $(words $(A7)x)\n', False)
        self.assertIn('expanded text limit (262144 bytes)', result.stderr)

    def test_overwrites_do_not_retain_history(self):
        text = ''.join('V := ' + str(i) + 'x' * 4096 + '\n' for i in range(600))
        text += 'all:\n\techo $(words $(V))\n'
        self.assertEqual(self.run_fixture(text).stdout.strip(), 'echo 1')

    def test_quoted_paths_and_single_expansion(self):
        text = ('V = $(if yes,$(info once)ok,$(error wrong))\n'
                'all: "space file" plain "space file"\n'
                '\techo $(V) $$literal $^\n')
        result = self.run_fixture(text, files=['space file', 'plain'])
        self.assertEqual(result.stdout.splitlines(), ['once', 'echo ok $literal space file plain'])

    def test_expansion_call_depth(self):
        text = 'V0 = ok\n' + ''.join(f'V{i} = $(V{i-1})\n' for i in range(1, 34))
        self.assertEqual(self.run_fixture(text + 'all:\n\techo $(V31)\n').stdout.strip(), 'echo ok')
        self.assertIn('recursive variable expansion',
                      self.run_fixture(text + 'all:\n\techo $(V32)\n', False).stderr)

    def test_real_execution_dynamic_argv(self):
        words = [f'word{i:04d}' for i in range(512)]
        result = self.run_fixture('all:\n\t@echo ' + ' '.join(words) + '\n', dry=False)
        self.assertEqual(result.stdout.strip(), ' '.join(words))


if __name__ == '__main__':
    unittest.main()
