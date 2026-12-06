"""Opt-in progress integration tests; run only against a freshly built module.
Uses test_make's XHCCM_COMMAND JSON argv override (native or Wasmtime).
"""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

from test_make import ROOT, command

PREFIX = 'xhccm progress: '


class MakeProgressTests(unittest.TestCase):
    def setUp(self):
        self.workspace = tempfile.TemporaryDirectory(prefix='progress-', dir=ROOT)
        self.directory = Path(self.workspace.name)
        self.relative = self.directory.relative_to(ROOT).as_posix()
        self.base_command = command()

    def tearDown(self):
        self.workspace.cleanup()

    def makefile(self, text):
        (self.directory / 'Makefile').write_text(text)

    def run_make(self, *args, progress='1', success=True):
        argv = self.base_command.copy()
        env = os.environ.copy()
        # Wasmtime does not forward host environment variables implicitly.
        env.pop('XHCC_MAKE_PROGRESS', None)
        if progress is not None:
            env['XHCC_MAKE_PROGRESS'] = progress
            if Path(argv[0]).stem.lower() == 'wasmtime':
                position = 2 if len(argv) > 1 and argv[1] == 'run' else 1
                argv[position:position] = ['--env', 'XHCC_MAKE_PROGRESS=' + progress]
        result = subprocess.run(
            [*argv, 'make', '-C', self.relative, *args], cwd=ROOT,
            env=env, capture_output=True, text=True, timeout=90)
        if success:
            self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
        else:
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
        return result

    def summary(self, result, **expected):
        lines = [line for line in result.stderr.splitlines()
                 if line.startswith(PREFIX + 'overall ')]
        self.assertEqual(len(lines), 1, result.stderr)
        fields = dict(item.split('=', 1) for item in lines[0][len(PREFIX):].split()[1:])
        for key, value in expected.items():
            self.assertEqual(fields[key], str(value), result.stderr)
        self.assertEqual(result.stderr.splitlines()[-1], lines[0])

    def test_default_off_and_explicit_opt_in(self):
        self.makefile('all:\n\t@echo ready\n')
        for setting in (None, '0', '2', 'true'):
            result = self.run_make(progress=setting)
            self.assertEqual(result.stdout, 'ready\n')
            self.assertNotIn(PREFIX, result.stderr)
        result = self.run_make()
        self.assertIn('tool=echo phase=builtin status=begin code=0 target="all"', result.stderr)
        self.assertIn('tool=echo phase=builtin status=done code=0', result.stderr)
        self.summary(result, code=0, commands_started=1, succeeded=1, failed=0,
                     ignored_failures=0, planned=0)

    def test_early_errors_and_resource_gate_start_no_commands(self):
        self.makefile('all:\n\t@echo must-not-run\n')
        for args in (('--bad-option',), ('--resource-manifest', 'absent.manifest')):
            result = self.run_make(*args, success=False)
            self.assertNotIn('must-not-run', result.stdout)
            self.assertNotIn('status=begin', result.stderr)
            self.summary(result, code=1, commands_started=0, succeeded=0, planned=0)
        self.makefile('invalid make statement\n')
        self.summary(self.run_make(success=False), code=1, commands_started=0)

    def test_ignored_failure_keeps_overall_success(self):
        self.makefile('all:\n\t-cp missing.c ignored.c\n\t@echo continued\n')
        result = self.run_make()
        self.assertIn('tool=cp phase=builtin status=ignored code=1', result.stderr)
        self.assertIn('continued', result.stdout)
        self.summary(result, code=0, commands_started=2, succeeded=1, failed=1,
                     ignored_failures=1, planned=0)

    def test_failure_stops_and_unknown_tool_is_not_started(self):
        self.makefile('all:\n\tcp absent.c output.c\n\t@echo must-not-run\n')
        result = self.run_make(success=False)
        self.assertIn('tool=cp phase=builtin status=failed code=1', result.stderr)
        self.summary(result, code=1, commands_started=1, succeeded=0, failed=1)
        self.makefile('all:\n\tmissing-command --package-root ../packages\n')
        result = self.run_make(success=False)
        self.assertIn('unknown compiler/command', result.stderr)
        self.summary(result, code=1, commands_started=0, succeeded=0)

    def test_dry_run_is_planned_without_syntax_validation(self):
        self.makefile('all:\n\techo would-run\n\tunknown-tool | syntax\n')
        result = self.run_make('-n')
        self.assertEqual(result.stderr.count('status=planned'), 2)
        self.assertNotIn('status=begin', result.stderr)
        self.summary(result, code=0, commands_started=0, succeeded=0,
                     ignored_failures=0, planned=2)

    def test_two_sources_and_elf_binary_link(self):
        (self.directory / 'one.c').write_text('int one(void) { return 1; }\n')
        (self.directory / 'two.c').write_text('int two(void) { return 2; }\n')
        self.makefile('all: image.elf image.bin\n'
                      '%.o: %.c\n\tarm-none-eabi-gcc --package-root ../packages -c "$<" -o "$@"\n'
                      'image.elf: one.o two.o\n\txhlinker --package-root ../packages -e one --oformat elf -o image.elf one.o two.o\n'
                      'image.bin: one.o two.o\n\txhlinker --package-root ../packages -e one --oformat=binary -o image.bin one.o two.o\n')
        result = self.run_make()
        self.assertEqual(result.stderr.count('phase=tool status=begin'), 2)
        self.assertIn('target="one.o" input="one.c" output="one.o"', result.stderr)
        for fmt in ('elf', 'binary'):
            self.assertIn(f'tool=xhlinker phase=link format={fmt} status=done code=0', result.stderr)
        self.summary(result, code=0, commands_started=4, succeeded=4, failed=0, planned=0)
        self.assertEqual((self.directory / 'image.elf').read_bytes()[:4], b'\x7fELF')
        self.assertTrue((self.directory / 'image.bin').stat().st_size)

    def test_link_failure_reports_requested_format(self):
        self.makefile('all:\n\txhlinker --oformat bin -o missing.bin absent.o\n')
        result = self.run_make(success=False)
        self.assertIn('tool=xhlinker phase=link format=binary status=failed code=', result.stderr)
        self.summary(result, code=1, commands_started=1, succeeded=0, failed=1)


if __name__ == '__main__':
    unittest.main()
