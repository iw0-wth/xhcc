"""Bounded fault injection at production resource gate's libc/OS boundary.
Run with XH_RESOURCE_CC/XH_RESOURCE_RUN as test_resource_manifest.py (native/WASI).
No substitute resource gate, hash implementation, or board execution.
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
HARNESS = r'''
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#ifdef _WIN32
#include <windows.h>
#include <wchar.h>
#else
#include <sys/stat.h>
#include <dirent.h>
#endif
void ark_log(const char *fmt, ...) { (void)fmt; }
static const char *fault;
static FILE *resource;
static size_t read_count, allocations, live;
static int read_failed;
static int is(const char *s) { return !strcmp(fault, s); }
static void *test_malloc(size_t n) {
    void *p;
    if ((is("alloc") || is("alloc_zero")) && allocations++ == 2) {
        errno = is("alloc") ? ENOMEM : 0; return NULL;
    }
    p = malloc(n); if (p) ++live; return p;
}
static void test_free(void *p) { if (p) --live; free(p); }
static size_t test_read(void *p, size_t s, size_t n, FILE *f) {
    if (f == resource && (is("read") || is("read_close") || is("read_partial"))) {
        if (read_count) { read_failed = 1; errno = EIO; return 0; }
        read_count = fread(p, s, 3, f);
        if (is("read_partial")) { read_failed = 1; errno = EIO; }
        return read_count;
    }
    return fread(p, s, n, f);
}
static int test_error(FILE *f) { return f == resource && read_failed ? 1 : ferror(f); }
static int test_close(FILE *f) {
    int target = f == resource, rc = fclose(f);
    if (target && (is("close") || is("read_close"))) { errno = EBADF; return EOF; }
    /* Cleanup deliberately clobbers errno to prove the saved first failure. */
    errno = ERANGE; return rc;
}
#ifdef _WIN32
static FILE *test_open(const wchar_t *p, const wchar_t *m) {
    FILE *f;
    if (wcscmp(p, L"resources.txt") && is("open")) { errno = EACCES; return NULL; }
    f = _wfopen(p, m); if (wcscmp(p, L"resources.txt")) resource = f; return f;
}
static DWORD test_attrs(const wchar_t *p) {
    if (is("lstat") || (is("child_lstat") && wcsstr(p, L"/member"))) {
        SetLastError(ERROR_ACCESS_DENIED); return INVALID_FILE_ATTRIBUTES;
    }
    return GetFileAttributesW(p);
}
static HANDLE test_first(const wchar_t *p, WIN32_FIND_DATAW *e) {
    if (is("directory_open")) { SetLastError(ERROR_ACCESS_DENIED); return INVALID_HANDLE_VALUE; }
    return FindFirstFileW(p, e);
}
static BOOL test_next(HANDLE h, WIN32_FIND_DATAW *e) {
    if (is("directory_next")) { SetLastError(ERROR_READ_FAULT); return FALSE; }
    return FindNextFileW(h, e);
}
#define _wfopen test_open
#define GetFileAttributesW test_attrs
#define FindFirstFileW test_first
#define FindNextFileW test_next
#else
static FILE *test_open(const char *p, const char *m) {
    FILE *f;
    if (strcmp(p, "resources.txt") && is("open")) { errno = EACCES; return NULL; }
    f = fopen(p, m); if (strcmp(p, "resources.txt")) resource = f; return f;
}
static int test_stat(const char *p, struct stat *st) {
    if (is("lstat") || (is("child_lstat") && strstr(p, "/member"))) { errno = EACCES; return -1; }
    return lstat(p, st);
}
static DIR *test_opendir(const char *p) {
    if (is("directory_open")) { errno = EACCES; return NULL; }
    return opendir(p);
}
static struct dirent *test_readdir(DIR *d) {
    if (is("directory_next")) { errno = EIO; return NULL; }
    return readdir(d);
}
#define fopen test_open
#define lstat test_stat
#define opendir test_opendir
#define readdir test_readdir
#endif
#define malloc test_malloc
#define free test_free
#define fread test_read
#define ferror test_error
#define fclose test_close
#include RESOURCE_SOURCE
#undef malloc
#undef free
#undef fread
#undef ferror
#undef fclose
int main(int argc, char **argv) {
    XhResourceSet *set = NULL; char error[2048]; int rc;
    if (argc != 2) return 10;
    fault = argv[1];
    if (is("budget")) {
        Failure detail = {0}; Budget b = {0, &detail, "requested"};
        void *p = take(&b, RM_BYTES);
        if (p || b.live || !detail.operation || strcmp(detail.operation, "alloc") ||
            detail.saved_errno || strcmp(detail.allocation, "budget")) return 13;
        printf("live=0 operation=alloc saved_errno=0 allocation=budget\n"); return 0;
    }
    rc = xh_resources_load("resources.txt", &set, error, sizeof(error));
    if (rc) fprintf(stderr, "%s\n", error);
    if (rc && set) return 11;
    xh_resources_free(set);
    printf("live=%lu EACCES=%d EIO=%d EBADF=%d ENOMEM=%d\n", (unsigned long)live, EACCES, EIO, EBADF, ENOMEM);
    return live ? 12 : rc ? 1 : 0;
}
'''


class ResourceFailureDetail(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='resource-failure-', dir=ROOT / 'build')
        cls.work = Path(cls.temp.name)
        cc = json.loads(os.environ.get('XH_RESOURCE_CC', 'null')) or [os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe']
        cls.runtime = json.loads(os.environ.get('XH_RESOURCE_RUN', '[]'))
        cls.exe = cls.work / ('probe.wasm' if cls.runtime else 'probe.exe')
        harness = cls.work / 'probe.c'
        harness.write_text(HARNESS)
        subprocess.run([*cc, '-std=c99', '-Wall', '-Wextra', '-Werror', '-I', str(ROOT / 'include'),
                        '-DRESOURCE_SOURCE="' + (ROOT / 'src/make/resource_manifest.c').as_posix() + '"',
                        str(harness), str(ROOT / 'src/make/sha256.c'),
                        str(ROOT / 'src/platform/wasi/flash_fs_host.c'), '-o', str(cls.exe)], check=True)
        (cls.work / 'file').write_bytes(b'secret!')
        (cls.work / 'directory').mkdir()
        (cls.work / 'directory/member').write_bytes(b'x')
        (cls.work / 'empty').mkdir()

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    def run_gate(self, fault='none', kind='input', path='file', digest=None):
        data = {'file': b'secret!', 'directory': b'F\tmember\n', 'empty': b''}
        digest = digest or hashlib.sha256(data[path]).hexdigest()
        (self.work / 'resources.txt').write_text(f'XHRESOURCES 1\n{kind}\t{digest}\t{path}\n')
        env = os.environ.copy()
        env['XHCC_RESOURCE_PROGRESS'] = '1'
        args = list(self.runtime)
        if args:
            args += ['--env', 'XHCC_RESOURCE_PROGRESS=1']
        p = subprocess.run([*args, str(self.exe), fault], cwd=self.work, env=env,
                           capture_output=True, text=True, timeout=30)
        self.assertIn(p.returncode, (0, 1), p.stderr)
        values = dict(x.split('=') for x in p.stdout.strip().split())
        self.assertEqual(values['live'], '0')
        self.assertNotIn('secret!', p.stderr)
        return p, values

    def assert_failure(self, fault, operation, errno_key=None, **kwargs):
        p, values = self.run_gate(fault, **kwargs)
        self.assertEqual(p.returncode, 1, p.stderr)
        self.assertIn('operation=' + operation, p.stderr)
        self.assertIn('bytes_read=', p.stderr)
        self.assertIn('expected_bytes=', p.stderr)
        self.assertIn('saved_errno=' + (values[errno_key] if errno_key else '0'), p.stderr)
        return p.stderr

    def test_file_operations_and_first_error(self):
        self.assert_failure('open', 'open', 'EACCES')
        for fault in ('read', 'read_close', 'read_partial'):
            error = self.assert_failure(fault, 'read', 'EIO')
            self.assertIn('bytes_read=3', error)
            self.assertIn('path=file', error)
            self.assertIn('expected_bytes=' + ('unknown' if os.name == 'nt' and not self.runtime else '7'), error)
        self.assert_failure('close', 'close', 'EBADF')

    def test_stat_and_directory_boundary(self):
        win = os.name == 'nt' and not self.runtime
        for fault, operation in [('lstat', 'lstat'), ('directory_open', 'directory_open'),
                                 ('directory_next', 'directory_next'), ('child_lstat', 'lstat')]:
            error = self.assert_failure(fault, operation, None if win else ('EIO' if fault == 'directory_next' else 'EACCES'),
                                        kind='directory', path='directory')
            if win:
                self.assertIn('saved_winerror=' + ('30' if fault == 'directory_next' else '5'), error)
            if fault == 'child_lstat':
                self.assertIn('path=directory/member', error)

    def test_type_digest_and_allocator(self):
        error = self.assert_failure('none', 'type', path='directory')
        self.assertIn('actual_' + ('windows_attrs' if os.name == 'nt' and not self.runtime else 'posix_mode') + '=', error)
        self.assert_failure('none', 'verify_digest', digest='0' * 64)
        for fault in ('alloc', 'alloc_zero'):
            error = self.assert_failure(fault, 'alloc', 'ENOMEM')
            self.assertIn('allocation=' + ('allocator_ENOMEM_fallback' if fault == 'alloc_zero' else 'allocator'), error)

    def test_requested_budget_is_not_os_errno(self):
        p, values = self.run_gate('budget')
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(values['operation'], 'alloc')
        self.assertEqual(values['saved_errno'], '0')
        self.assertEqual(values['allocation'], 'budget')

    def test_eof_empty_directory_and_quiet_success(self):
        for kind, path in [('input', 'file'), ('directory', 'directory'), ('directory', 'empty')]:
            p, _ = self.run_gate(kind=kind, path=path)
            self.assertEqual(p.returncode, 0, p.stderr)
            self.assertNotIn('operation=', p.stderr)
            self.assertIn('progress done', p.stderr)
        env = os.environ.copy()
        env.pop('XHCC_RESOURCE_PROGRESS', None)
        p = subprocess.run([*self.runtime, str(self.exe), 'none'], cwd=self.work, env=env,
                           capture_output=True, text=True, timeout=30)
        self.assertEqual(p.returncode, 0, p.stderr)
        self.assertEqual(p.stderr, '')


if __name__ == '__main__':
    unittest.main()
