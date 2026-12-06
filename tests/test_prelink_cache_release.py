"""Real xhccm prelink cache tests; build separately before running.

Uses test_make's XHCCM_COMMAND override (default: production WASI module).
Only private package copies below build/make-cache-tests are mutated.
"""
import unittest

import test_make_cache_lifetime as lifetime


class PrelinkCacheFixture:
    # Reuse the real compiler/linker fixture, without inheriting its test cases.
    setUpClass = classmethod(lifetime.MakeCacheLifetimeTests.setUpClass.__func__)
    invoke = lifetime.MakeCacheLifetimeTests.invoke
    assert_arm_call_relocation = lifetime.MakeCacheLifetimeTests.assert_arm_call_relocation
    run_make = lifetime.MakeCacheLifetimeTests.run_make
    link = lifetime.MakeCacheLifetimeTests.link
    baseline = lifetime.MakeCacheLifetimeTests.baseline
    private_package = lifetime.MakeCacheLifetimeTests.private_package

    def setUp(self):
        lifetime.MakeCacheLifetimeTests.setUp(self)
        self.private_package()
        target = self.directory / 'private-packages/arm/target.rules'
        target.write_text(target.read_text() + '\nmacro __CACHE_BOARD__ 73\n')
        self.templates = self.directory / 'private-packages/arm/arm.rules'
        self.valid_templates = self.templates.read_bytes()
        (self.directory / 'valid.templates').write_bytes(self.valid_templates)
        (self.directory / 'invalid.templates').write_text('XHTEMPLATE 999\n')
        (self.directory / 'probe.c').write_text(
            '#if __CACHE_BOARD__ != 73\n#error lost target description\n#endif\n'
            'extern int helper(void);\n'
            'int probe(void) __attribute__((weak));\n'
            'int probe(void){return helper()+3;}\n')
        self.invoke('arm-none-eabi-gcc', '--package-root',
                    f'{self.relative}/private-packages', '-c',
                    f'{self.relative}/probe.c', '-o', f'{self.relative}/reference.o')
        self.reference = (self.directory / 'reference.o').read_bytes()

    @staticmethod
    def compile(source, output):
        return ('arm-none-eabi-gcc --package-root private-packages '
                f'-c {source}.c -o {output}.o')

    def test_compile_cache_survives_until_link_and_reloads_afterwards(self):
        driver = self.driver
        self.templates.write_bytes(self.valid_templates)
        elf = self.baseline(driver=driver)
        result = self.run_make(
            '.PHONY: all\nall:\n\t' + self.compile('entry', 'first') +
            '\n\tcp invalid.templates private-packages/arm/arm.rules\n\t' +
            self.compile('helper', 'second') +
            '\n\tcp valid.templates private-packages/arm/arm.rules\n\t' +
            self.link('linked.elf', driver=driver).replace(
                'entry.o helper.o', 'first.o second.o') + '\n\t' +
            self.compile('probe', 'after') + '\n')
        self.assertEqual(result.stdout.count(' -c '), 3)
        self.assertEqual((self.directory / 'first.o').read_bytes(),
                         (self.directory / 'entry.o').read_bytes())
        self.assertEqual((self.directory / 'second.o').read_bytes(),
                         (self.directory / 'helper.o').read_bytes())
        self.assertEqual((self.directory / 'linked.elf').read_bytes(), elf)
        self.assertEqual((self.directory / 'after.o').read_bytes(), self.reference)

    def test_link_discards_cached_templates_at_unchanged_path(self):
        driver = self.driver
        self.templates.write_bytes(self.valid_templates)
        result = self.run_make(
            '.PHONY: all\nall:\n\t' + self.compile('probe', 'before') +
            '\n\t' + self.link('linked.elf', driver=driver) +
            '\n\tcp invalid.templates private-packages/arm/arm.rules\n\t' +
            self.compile('probe', 'rejected') + '\n', success=False)
        self.assertIn('invalid template version', result.stderr)
        self.assertEqual((self.directory / 'before.o').read_bytes(), self.reference)

    def test_ignored_early_link_failure_allows_following_compile(self):
        driver = self.driver
        self.templates.write_bytes(self.valid_templates)
        result = self.run_make(
            '.PHONY: all\nall:\n\t' + self.compile('probe', 'before') +
            '\n\t-' + self.link('failed.elf', driver=driver).replace(
                'entry.o helper.o', 'missing.o helper.o') + '\n\t' +
            self.compile('probe', 'recovered') + '\n')
        self.assertIn('(ignored)', result.stderr)
        self.assertEqual((self.directory / 'recovered.o').read_bytes(), self.reference)


class BuiltinPrelinkCacheReleaseTests(PrelinkCacheFixture, unittest.TestCase):
    driver = False


class DriverPrelinkCacheReleaseTests(PrelinkCacheFixture, unittest.TestCase):
    driver = True


if __name__ == '__main__':
    unittest.main()
