"""Real production CLI -> C frontend -> external program -> ELF integration.

Build the four all-target applications separately before running this test. Packages
are assembled into temporary resource directories; no production package is added.
XH_PROGRAM_APP_DIR may select a fresh build directory (default build/wasm).
"""
from pathlib import Path
import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
EXAMPLES = ROOT / 'examples/third-party/engine-programs'
sys.path.insert(0, str(EXAMPLES))
from pack_build import build_package
from consumer import elf_object, link, execute

APPS = ('xhcc', 'xhccn', 'xhccm', 'xhlinker')
COMPILERS = APPS[:3]
TARGETS = {
    'simple32': ('simple-c', 'toy32-gcc', ('simple32-base', 'simple32-fast'), 1, 0xff00),
    'word32': ('word-c', 'word32-gcc', ('word32-a', 'word32-b'), 2, 0xff01),
}
SENTINEL = b'previous-output-must-survive-rejected-compilation\n'


def sha256(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


class ProgramEngineCLI(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.app_dir = Path(os.environ.get('XH_PROGRAM_APP_DIR', ROOT / 'build/wasm'))
        if not cls.app_dir.is_absolute():
            cls.app_dir = ROOT / cls.app_dir
        # tools/build.py keeps dev profiles as <root>/<app>/<app>.wasm;
        # explicitly selected roots must never fall back to another profile.
        cls.apps = {}
        for app in APPS:
            nested = cls.app_dir / app / (app + '.wasm')
            flat = cls.app_dir / (app + '.wasm')
            cls.apps[app] = nested if nested.is_file() else flat
        missing = [str(p) for p in cls.apps.values() if not p.is_file()]
        if missing:
            raise RuntimeError('Build fresh all-target production apps first: ' + ', '.join(missing))
        cls.runtime = os.environ.get('WASMTIME') or shutil.which('wasmtime')
        if not cls.runtime:
            candidate = Path(r'C:\Program Files\Wasmtime\bin\wasmtime.exe')
            if candidate.is_file():
                cls.runtime = str(candidate)
        if not cls.runtime:
            raise RuntimeError('Wasmtime required; set WASMTIME')
        cls.before = {app: sha256(path) for app, path in cls.apps.items()}
        cls.env = os.environ.copy()
        cls.env.pop('XHCC_PACKAGE_ROOT', None)
        cls.env.pop('XHCC_PACKAGE_PROTOCOL_MAJOR', None)
        cls.records = []

    @classmethod
    def tearDownClass(cls):
        after = {app: sha256(path) for app, path in cls.apps.items()}
        if after != cls.before:
            raise AssertionError('Production application changed while installing external packages')
        print(json.dumps({'scope': 'production CLI real C program-v1 packages',
                          'application_paths': {app: str(path) for app, path in cls.apps.items()},
                          'host_sha256_before': cls.before, 'host_sha256_after': after,
                          'runs': cls.records}, indent=2))

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='program-cli-', dir=ROOT / 'build')
        self.work = Path(self.temp.name)
        self.package_root = self.work / 'packages'
        self.package_hashes = {}
        for isa, (target, tool, cpus, abi, machine) in TARGETS.items():
            package = self.package_root / target
            resources = package / 'resources'
            resources.mkdir(parents=True)
            (package / 'include').mkdir()
            wire = resources / 'backend.xhep'
            wire.write_bytes(build_package(isa))
            self.package_hashes[isa] = sha256(wire)
            (package / 'package.ini').write_text(
                f'version=3\nid={target}\ntools={tool}\ntarget={target}\n'
                f'cpu={cpus[0]}\nabi=engine:{abi}\ndialect=gcc\ninclude=include\n'
                'engine=program-v1\nprogram=resources/backend.xhep\n'
                'requires=engine.program.v1,engine.ir.scalar32.v1\n', encoding='utf-8')
        for source in (EXAMPLES / 'cli_examples').glob('*.c'):
            shutil.copyfile(source, self.work / source.name)

    def tearDown(self):
        self.assertEqual({app: sha256(path) for app, path in self.apps.items()}, self.before)
        self.temp.cleanup()

    @staticmethod
    def relative(path):
        return path.relative_to(ROOT).as_posix()

    def invoke(self, app, *args, ok=True):
        result = subprocess.run(
            [self.runtime, 'run', '--dir=.', str(self.apps[app]), *map(str, args)],
            cwd=ROOT, env=self.env, capture_output=True, text=True, timeout=90)
        self.assertEqual(result.returncode == 0, ok,
                         f'{app} {args}\n{result.stdout}{result.stderr}')
        return result

    def compile(self, app, isa, source, output, cpu=None, ok=True, extra=()):
        tool = TARGETS[isa][1]
        args = [tool, '--package-root', self.relative(self.package_root)]
        if cpu is not None:
            args.append('-mcpu=' + cpu)
        return self.invoke(app, *args, '-c', self.relative(source), *extra,
                           '-o', self.relative(output), ok=ok)

    def object(self, path, isa):
        obj = elf_object(path.read_bytes())
        self.assertEqual(obj['machine'], TARGETS[isa][4])
        self.assertTrue(obj['text'])
        return obj

    def check_pair(self, objects, cpu):
        caller, callee = objects
        caller_symbols = {s['name']: s for s in caller['symbols'] if s['name']}
        callee_symbols = {s['name']: s for s in callee['symbols'] if s['name']}
        self.assertEqual(set(caller_symbols), {'entry', 'increment'})
        self.assertEqual(set(callee_symbols), {'increment'})
        self.assertTrue(caller_symbols['entry']['defined'])
        self.assertFalse(caller_symbols['increment']['defined'])
        self.assertTrue(callee_symbols['increment']['defined'])
        self.assertTrue(caller_symbols['increment']['bind'])
        self.assertTrue(callee_symbols['increment']['bind'])
        self.assertTrue(caller['relocations'])
        for order in (objects, list(reversed(objects))):
            self.assertEqual(execute(*link(order), cpu, entry='entry'), 42)

    def test_three_fixed_compilers_two_isas_two_cpus_real_cross_tu(self):
        for app in COMPILERS:
            for isa, (_, _, cpus, _, _) in TARGETS.items():
                for cpu in cpus:
                    with self.subTest(app=app, isa=isa, cpu=cpu):
                        outputs = [self.work / f'{app}-{cpu}-{name}.o'
                                   for name in ('entry', 'increment')]
                        for name, output in zip(('entry', 'increment'), outputs):
                            self.compile(app, isa, self.work / (name + '.c'), output, cpu)
                        self.check_pair([self.object(p, isa) for p in outputs], cpu)
                        self.records.append(dict(app=app, isa=isa, cpu=cpu,
                                                 package_sha256=self.package_hashes[isa],
                                                 actual_symbols=['entry', 'increment'], result=42))

    def test_defaults_target_predefines_model_and_control_flow(self):
        for app in COMPILERS:
            for isa, (_, _, cpus, _, _) in TARGETS.items():
                for source, answer in [('target_model', 8), ('control', 42)]:
                    with self.subTest(app=app, isa=isa, source=source):
                        output = self.work / f'{app}-{isa}-{source}.o'
                        self.compile(app, isa, self.work / (source + '.c'), output)
                        self.assertEqual(execute(*link([self.object(output, isa)]),
                                                 cpus[0], entry='entry'), answer)

    def test_internal_make_threads_package_route_across_two_compilations(self):
        for isa, (_, tool, cpus, _, _) in TARGETS.items():
            directory = self.work / isa
            directory.mkdir()
            for name in ('entry', 'increment'):
                shutil.copyfile(self.work / (name + '.c'), directory / (name + '.c'))
            (directory / 'Makefile').write_text(
                'all: entry.o increment.o\n%.o: %.c\n'
                '\t$(CC) --package-root ../packages $(CFLAGS) -c "$<" -o "$@"\n',
                encoding='utf-8')
            for cpu in cpus:
                result = self.invoke('xhccm', 'make', 'CC=' + tool, '-B', '-C', self.relative(directory),
                                     'CFLAGS=-mcpu=' + cpu)
                self.assertEqual(result.stdout.count(' -c '), 2, result.stdout)
                self.check_pair([self.object(directory / (name + '.o'), isa)
                                 for name in ('entry', 'increment')], cpu)

    def reject_preserving_output(self, app, args, output, diagnostic):
        output.write_bytes(SENTINEL)
        result = self.invoke(app, *args, '-o', self.relative(output), ok=False)
        self.assertEqual(output.read_bytes(), SENTINEL)
        self.assertRegex(result.stdout + result.stderr, diagnostic)
        return result

    def test_unknown_cpu_rejected_before_parsing_or_publication(self):
        source = self.work / 'invalid.c'
        source.write_text('this source must never reach the C parser !!!\n')
        for app in COMPILERS:
            self.reject_preserving_output(app,
                ['toy32-gcc', '--package-root', self.relative(self.package_root),
                 '-mcpu=unknown-program-cpu', '-c', self.relative(source)],
                self.work / (app + '-cpu.o'), r'(?i)cpu')

    def test_unsupported_modes_are_diagnostic_and_atomic(self):
        for app in COMPILERS:
            for mode in ('-S', '-E', '--private-object', '--obj-ir', 'link'):
                with self.subTest(app=app, mode=mode):
                    args = ['toy32-gcc', '--package-root', self.relative(self.package_root)]
                    if mode != 'link':
                        if mode not in ('-S', '-E'):
                            args.append('-c')
                        args.append(mode)
                        if mode == '--obj-ir':
                            args.append('--private-object')
                    args.append(self.relative(self.work / 'entry.c'))
                    self.reject_preserving_output(app, args, self.work / 'rejected.out',
                        r'(?i)(program|engine|unsupported|not supported|link|compile.only)')

    def test_unsupported_c_features_rejected_without_output_mutation(self):
        sources = {
            'pointer': 'int entry(int *p){return *p;}',
            'array': 'int entry(void){int a[2];a[0]=42;return a[0];}',
            'struct': 'struct S{int x;}; int entry(void){struct S s;s.x=42;return s.x;}',
            'float': 'float entry(float x){return x+1.0f;}',
            'wide': 'long long entry(long long x){return x+1;}',
            'varargs': 'int entry(int x,...){return x;}',
            'assembly': 'int entry(void){__asm__("nop");return 42;}',
            'division': 'int entry(int x){return x/2;}',
            'comparison_return': 'int entry(int x){return x<42;}',
            'comparison_assignment': 'int entry(int x){int y;y=x<42;return y;}',
        }
        for app in COMPILERS:
            for feature, text in sources.items():
                with self.subTest(app=app, feature=feature):
                    source = self.work / (feature + '.c')
                    source.write_text(text + '\n')
                    self.reject_preserving_output(app,
                        ['toy32-gcc', '--package-root', self.relative(self.package_root),
                         '-c', self.relative(source)], self.work / 'unsupported.o',
                        r'(?i)(program|engine|unsupported|not supported|scalar|adapter)')

    def test_linker_rejects_new_architecture_and_xhccn_never_links(self):
        objects = []
        for name in ('entry', 'increment'):
            output = self.work / (name + '.o')
            self.compile('xhccn', 'simple32', self.work / (name + '.c'), output)
            objects.append(self.relative(output))
        self.reject_preserving_output('xhccn',
            ['toy32-gcc', '--package-root', self.relative(self.package_root), *objects],
            self.work / 'xhccn.elf', r'(?i)(link|compile.only|program|engine)')
        self.reject_preserving_output('xhlinker', ['--target', 'simple-c', *objects],
            self.work / 'xhlinker.elf', r'(?i)(target|unsupported|architecture)')


if __name__ == '__main__':
    unittest.main()
