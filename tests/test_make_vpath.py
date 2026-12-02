"""Production make search contract, with GNU make as the supported-subset oracle."""
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
from test_make import command, ROOT


class VPathTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.command = command()
        cls.gnu = os.environ.get('GNU_MAKE') or shutil.which('make')
        if not cls.gnu and Path(r'D:\msys64\usr\bin\make.exe').exists():
            cls.gnu = r'D:\msys64\usr\bin\make.exe'

    def fixture(self, text, files=(), args=(), dry=True, success=True, oracle=True):
        outputs = []
        tools = [(self.command + ['make'], False)]
        if oracle and self.gnu:
            tools.append(([self.gnu, '-rR', '--no-print-directory'], True))
        for tool, gnu in tools:
            with tempfile.TemporaryDirectory(prefix='make-vpath space-', dir=ROOT) as tmp:
                directory = Path(tmp)
                (directory / 'Makefile').write_text(text)
                entries = files.items() if isinstance(files, dict) else ((name, 'leaf') for name in files)
                for name, data in entries:
                    target = directory / name
                    target.parent.mkdir(parents=True, exist_ok=True)
                    target.write_text(data)
                result = subprocess.run([*tool, *(['-n'] if dry else []), *args,
                                         '-C', directory.relative_to(ROOT).as_posix()],
                                        cwd=ROOT, text=True, capture_output=True, timeout=90)
                self.assertEqual(result.returncode == 0, success, result.stdout + result.stderr)
                outputs.append(result)
        if len(outputs) == 2:
            self.assertEqual(outputs[0].stdout, outputs[1].stdout)
        return outputs[0]

    def test_order_append_clear_and_fallback(self):
        declarations = [
            ('vpath %.c a\nvpath %.c b\n', 'a/u.c'),
            ('vpath %.c a\nvpath %.c b\nvpath %.c\nvpath %.c b\n', 'b/u.c'),
            ('vpath %.c a\nvpath % b\nvpath %.c\nvpath %.c a\n', 'b/u.c'),
            ('VPATH = absent:b a\nvpath %.c a\nvpath\n', 'b/u.c'),
            ('D = a\nvpath %.c $(D)\nD = b\n', 'a/u.c'),
            ('VPATH = $(D)\nD = b\n', 'b/u.c'),
            ('vpath u.c b\nvpath %.c a\n', 'b/u.c'),
        ]
        for declaration, expected in declarations:
            with self.subTest(declaration=declaration):
                r = self.fixture(declaration + 'all: u.c\n\techo $<\n', ['a/u.c', 'b/u.c'])
                self.assertEqual(r.stdout.strip(), 'echo ' + expected)

    def test_local_first_and_command_vpath(self):
        self.assertEqual(self.fixture('vpath %.c a\nall: u.c\n\techo $<\n',
                                     ['u.c', 'a/u.c']).stdout.strip(), 'echo u.c')
        self.assertEqual(self.fixture('VPATH = a\nall: u.c\n\techo $<\n',
                                     ['a/u.c', 'b/u.c'], args=['VPATH=b']).stdout.strip(), 'echo b/u.c')

    def test_mpy_candidates_nested_path_and_order(self):
        text = ('vpath %.S absent:top\nvpath %.s top\nvpath %.c top\nvpath %.cpp top\n'
                'all: build/py/u.o\n'
                'build/%.o: %.S\n\techo ASM $<\n'
                'build/%.o: %.s\n\techo asm $<\n'
                'build/%.o: %.c\n\techo C $<\n'
                'build/%.o: %.cpp\n\techo CPP $<\n')
        for files, expected in [(['top/py/u.c'], 'C top/py/u.c'),
                                (['top/py/u.c', 'top/py/u.s'], 'asm top/py/u.s'),
                                (['top/py/u.c', 'top/py/u.S'], 'ASM top/py/u.S')]:
            # Windows stat is case insensitive, GNU MSYS make also caches case;
            # only the C-only fixture is a portable cross-runtime oracle here.
            oracle = os.name != 'nt' or files == ['top/py/u.c']
            actual = self.fixture(text, files, oracle=oracle).stdout.strip()
            if os.name == 'nt' and 'top/py/u.s' in files:
                expected = 'ASM top/py/u.S'
            self.assertEqual(actual, 'echo ' + expected)
        self.fixture(text, success=False)

    def test_all_candidate_edges_and_explicit_generators(self):
        text = ('all: u.o\n%.o: %.S absent\n\techo bad\n'
                '%.o: %.c | stamp\n\techo good $< $|\n'
                'u.c: input\n\tcp $< $@\nstamp:\n')
        self.assertEqual(self.fixture(text, ['u.S', 'input']).stdout.splitlines(),
                         ['cp input u.c', 'echo good u.c stamp'])
        # Builtin C fallback remains available even if an unrelated user pattern misses.
        self.assertIn(' -c "u.c"', self.fixture(text.replace('stamp:\n', 'stamp: absent\n'),
                                               ['u.S', 'input'], oracle=False).stdout)

    def test_explicit_empty_source_and_no_implicit_chain_probe(self):
        text = ('all: u.o\n%.o: %.S\n\techo selected-empty $<\n'
                '%.o: %.c\n\techo C $<\nu.S:\n')
        self.assertEqual(self.fixture(text, ['u.c']).stdout.strip(), 'echo selected-empty u.S')
        # Deliberately finite: another pattern cannot establish source availability.
        text = ('all: u.o\n%.o: %.S\n\techo chain\n'
                '%.o: %.c\n\techo C $<\n%.S: %.input\n\techo generate\n')
        self.assertEqual(self.fixture(text, ['u.input', 'u.c'], oracle=False).stdout.strip(), 'echo C u.c')

    def test_bindings_only_missing_is_not_generator(self):
        text = ('all: u.o\n%.o: %.S\n\techo bad\n%.o: %.c\n\techo good $<\n'
                'u.S: FLAGS = binding\n')
        self.assertEqual(self.fixture(text, ['u.c']).stdout.strip(), 'echo good u.c')

    def test_no_second_expansion_and_no_rejected_execution(self):
        text = ('all: u.o\n%.o: %.S $(info parsed-once)\n\techo bad\n'
                '%.o: src$$cash.c\n\techo good "$<"\n')
        # GNU's recipe dollar quoting is a shell concern; compare dry-run text.
        self.assertEqual(self.fixture(text, ['src$cash.c']).stdout.splitlines(),
                         ['parsed-once', 'echo good "src$cash.c"'])

    def test_resolved_automatic_lists(self):
        text = ('vpath % src\nall: u.c u.c extra.h | stamp\n'
                '\techo [$<] [$^] [$+] [$?] [$|] [$(<D)] [$(<F)]\n')
        r = self.fixture(text, ['src/u.c', 'src/extra.h', 'src/stamp'])
        self.assertEqual(r.stdout.strip(),
                         'echo [src/u.c] [src/u.c src/extra.h] [src/u.c src/u.c src/extra.h] '
                         '[src/u.c src/extra.h] [src/stamp] [src] [u.c]')

    def test_literal_dollars_percent_and_vpath_variable(self):
        text = ('vpath := ordinary\nVPATH := $$directory\nall: a%b.o\n'
                '%.o: %.c\n\techo $< $^ $+ $(vpath)\n')
        self.assertEqual(self.fixture(text, ['$directory/a%b.c']).stdout.strip(),
                         'echo $directory/a%b.c $directory/a%b.c $directory/a%b.c ordinary')

    def test_resolved_long_lists_and_repeated_clear_budget(self):
        names = [f'module{i:04d}.c' for i in range(512)]
        directory = 'a-long-search-directory-for-resolved-prerequisites'
        declarations = ''.join('vpath %.c old\nvpath %.c\n' for _ in range(300))
        text = declarations + f'vpath %.c {directory}\nall: ' + ' '.join(names) + '\n\techo $^\n'
        expected = 'echo ' + ' '.join(directory + '/' + name for name in names)
        self.assertEqual(self.fixture(text, [directory + '/' + name for name in names]).stdout.strip(), expected)

    def test_global_recursive_vpath_ignores_local_indirection(self):
        text = ('D = src\nVPATH = $(D)\nall: D = other\nall: u.c\n'
                '\techo $< $(D) $(VPATH)\n')
        self.assertEqual(self.fixture(text, ['src/u.c', 'other/u.c']).stdout.strip(),
                         'echo src/u.c other other')

    def test_scoped_search_variables_rejected(self):
        for target in ('first', '%.o'):
            for name in ('VPATH', 'GPATH'):
                with self.subTest(target=target, name=name):
                    text = f'{target}: {name} = a\nall:\n\techo should-not-run\n'
                    result = self.fixture(text, success=False, oracle=False)
                    self.assertIn('target-specific directory search unsupported', result.stderr)
                    self.assertEqual(result.stdout, '')

    def test_direct_space_path_preserved(self):
        # Existing words() quoting is intentionally broader than GNU rule syntax.
        self.assertEqual(self.fixture('all: "space file.c"\n\techo "$<"\n',
                                     ['space file.c'], oracle=False).stdout.strip(),
                         'echo "space file.c"')

    def test_search_syntax_diagnostics(self):
        for declaration, message in [('vpath %%.c src', 'unsupported vpath pattern'),
                                     ('vpath %.c "space dir"', 'search directories unsupported'),
                                     ('VPATH = space\\ dir', 'search directories unsupported'),
                                     ('GPATH = src', 'GPATH unsupported')]:
            with self.subTest(declaration=declaration):
                result = self.fixture(declaration + '\nall: u.c\n\techo $<\n', success=False, oracle=False)
                self.assertIn(message, result.stderr)

    def test_phony_ignores_search_and_conditional_include_order(self):
        text = ('vpath % src\n.PHONY: clean\nall: clean\n\techo $<\n'
                'clean:\n\techo CLEAN $@\n')
        self.assertEqual(self.fixture(text, ['src/clean']).stdout.splitlines(),
                         ['echo CLEAN clean', 'echo clean'])
        text = ('ifeq (x,y)\nvpath %.c bad\nendif\ninclude paths.mk\n'
                'vpath %.c b\nall: u.c\n\techo $<\n')
        self.assertEqual(self.fixture(text, {'paths.mk': 'vpath %.c a\n', 'a/u.c': 'a',
                                            'b/u.c': 'b'}).stdout.strip(), 'echo a/u.c')

    def test_real_compiler_argv_and_incremental_search_source(self):
        with tempfile.TemporaryDirectory(prefix='make-vpath-', dir=ROOT) as tmp:
            directory = Path(tmp)
            (directory / 'src').mkdir()
            source = directory / 'src/u.c'
            source.write_text('int searched_source(void) { return 7; }\n')
            (directory / 'Makefile').write_text(
                'vpath %.c src\nall: u.o\n%.o: %.S\n\techo wrong-assembly\n'
                '%.o: %.c\n\t$(CC) --package-root ../packages -c "$<" -o "$@"\n')
            def run():
                result = subprocess.run([*self.command, 'make', '-C', directory.relative_to(ROOT).as_posix()],
                                        cwd=ROOT, text=True, capture_output=True, timeout=90)
                self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                return result.stdout
            output = directory / 'u.o'
            first = run()
            self.assertIn('-c "src/u.c" -o "u.o"', first)
            self.assertNotIn('wrong-assembly', first)
            self.assertEqual(output.read_bytes()[:4], b'\x7fELF')
            before = output.stat().st_mtime_ns
            self.assertEqual(run(), '')
            self.assertEqual(output.stat().st_mtime_ns, before)
            newer = before + 2_000_000_000
            os.utime(source, ns=(newer, newer))
            self.assertIn('-c "src/u.c" -o "u.o"', run())
            self.assertEqual(output.read_bytes()[:4], b'\x7fELF')

    def test_target_search_keep_drop_and_incremental_copy(self):
        for gnu in (False, True):
            if gnu and not self.gnu:
                continue
            with self.subTest(gnu=gnu), tempfile.TemporaryDirectory(prefix='make-vpath-', dir=ROOT) as tmp:
                directory = Path(tmp)
                (directory / 'src').mkdir()
                (directory / 'src/u.c').write_text('new source')
                (directory / 'src/u.o').write_text('old object')
                os.utime(directory / 'src/u.c', (1000, 1000))
                os.utime(directory / 'src/u.o', (2000, 2000))
                (directory / 'Makefile').write_text('VPATH = src\nall: u.o\n\t@echo PARENT $<\nu.o: u.c\n\tcp "$<" "$@"\n')
                tool = [self.gnu, '-rR', '--no-print-directory'] if gnu else self.command + ['make']
                def run(*args):
                    r = subprocess.run([*tool, *args, '-C', directory.relative_to(ROOT).as_posix()],
                                       cwd=ROOT, text=True, capture_output=True, timeout=90)
                    self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
                    return r.stdout
                self.assertEqual(run(), 'PARENT src/u.o\n')
                os.utime(directory / 'src/u.c', (3000, 3000))
                self.assertEqual(run(), 'cp "src/u.c" "u.o"\nPARENT u.o\n')
                self.assertEqual((directory / 'u.o').read_text(), 'new source')
                self.assertEqual((directory / 'src/u.o').read_text(), 'old object')
                before = (directory / 'u.o').stat().st_mtime_ns
                self.assertEqual(run(), 'PARENT u.o\n')
                self.assertEqual((directory / 'u.o').stat().st_mtime_ns, before)
                self.assertEqual(run('-B'), 'cp "src/u.c" "u.o"\nPARENT u.o\n')


if __name__ == '__main__':
    unittest.main()
