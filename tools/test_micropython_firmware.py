#!/usr/bin/env python3
"""Run the existing firmware workflow twice and verify incremental stability.

Uses the caller's existing project, fixed module and trusted configs. Preparation
is opt-in and only applies to the initial run. No output is deleted to force a
fresh build: --expect-fresh requires one initial compile per declared object and
two initial link commands; --expect-objects N also asserts the declared count.
Reports/logs must have an existing parent outside project_root. Failure preserves
all stage evidence and build writes; there is no rollback. This checks build,
incremental behavior and ELF/BIN consistency, not emulator or runtime probes.
"""
import argparse
import contextlib
import json
import os
from pathlib import Path
import re
import stat
import struct
import sys
import traceback

import build_micropython_firmware as workflow

prep = workflow.prep
MAX_FILES = 30000
MAX_BYTES = 512 * 1024 * 1024
MAX_IMAGE = 4 * 1024 * 1024
CHILD_SUFFIXES = ('', '.prepare', '.prepare.stdout.log', '.prepare.stderr.log',
                  '.compile.stdout.log', '.compile.stderr.log',
                  '.link.stdout.log', '.link.stderr.log',
                  '.controller.stdout.log', '.controller.stderr.log')


def positive(text):
    value = int(text)
    if value <= 0:
        raise argparse.ArgumentTypeError('expected a positive object count')
    return value


def snapshot_tree(build):
    """Hash every BUILD file, including prepared data, .P files and wrappers."""
    build = prep.publisher._path(build)
    if not build.is_dir():
        raise ValueError('BUILD directory is missing: ' + str(build))
    result, total = {}, 0
    def walk_error(error):
        raise error
    for directory, dirs, files in os.walk(build, followlinks=False, onerror=walk_error):
        for name in dirs:
            path = Path(directory) / name
            if not stat.S_ISDIR(path.lstat().st_mode) or path.is_symlink():
                raise ValueError('non-directory in BUILD tree: ' + str(path))
            prep.publisher._path(path)
        for name in files:
            path = prep.regular(Path(directory) / name)
            info = path.stat()
            total += info.st_size
            if len(result) >= MAX_FILES or total > MAX_BYTES:
                raise ValueError('BUILD snapshot exceeds file/byte bound')
            digest = prep.stream_digest(path)
            after = path.stat()
            if (info.st_size, info.st_mtime_ns) != (after.st_size, after.st_mtime_ns):
                raise ValueError('BUILD file changed during snapshot: ' + str(path))
            result[path.relative_to(build).as_posix()] = {
                'sha256': digest, 'bytes': info.st_size, 'mtime_ns': info.st_mtime_ns}
    return result


def flatten_elf(data):
    """Independently flatten bounded ELF32 little-endian ARM PT_LOAD payloads."""
    if len(data) < 52 or data[:7] != b'\x7fELF\x01\x01\x01':
        raise ValueError('expected ELF32 little-endian version 1')
    fields = struct.unpack_from('<HHIIIIIHHHHHH', data, 16)
    kind, machine, version, _, phoff, _, _, ehsize, phsize, phnum, _, _, _ = fields
    if kind != 2 or machine != 40 or version != 1 or ehsize != 52:
        raise ValueError('expected ARM executable ELF32 header')
    if phsize != 32 or not 0 < phnum <= 1024 or phoff < 52 or phoff + phnum * 32 > len(data):
        raise ValueError('invalid ELF program header table')
    segments = []
    for index in range(phnum):
        typ, offset, _, address, size, memory, _, _ = struct.unpack_from('<IIIIIIII', data, phoff + 32 * index)
        if typ != 1:
            continue
        if size > memory or offset > len(data) or size > len(data) - offset or address + memory > 2**32:
            raise ValueError('invalid ELF load segment bounds')
        if size:
            segments.append((address, data[offset:offset + size]))
    if not segments:
        raise ValueError('ELF has no file-backed load segments')
    segments.sort()
    base = segments[0][0]
    end = max(address + len(payload) for address, payload in segments)
    if end - base > MAX_IMAGE:
        raise ValueError('ELF load image exceeds 4 MiB')
    image = bytearray(end - base)
    previous = base
    for address, payload in segments:
        if address < previous:
            raise ValueError('overlapping ELF load segments')
        image[address - base:address - base + len(payload)] = payload
        previous = address + len(payload)
    return bytes(image), base, len(segments)


def check_image(port, firmware):
    elf = prep.regular(port / firmware['elf_target'])
    binary = prep.regular(port / firmware['bin_target'])
    if elf.stat().st_size > MAX_BYTES or binary.stat().st_size > MAX_IMAGE:
        raise ValueError('firmware output exceeds size bound')
    image, base, count = flatten_elf(elf.read_bytes())
    if binary.read_bytes() != image:
        raise ValueError('BIN differs from independently flattened ELF PT_LOAD data')
    return {'success': True, 'bytes': len(image), 'load_address': base, 'segments': count}


def command_counts(report):
    counts = {'compile': 0, 'link': 0}
    for stage in counts:
        path = prep.regular(Path(report[stage]['stdout']))
        with path.open(encoding='utf-8', errors='replace') as stream:
            for line in stream:
                line = line.strip()
                if stage == 'compile' and line.startswith('arm-none-eabi-gcc ') and re.search(r'(^|\s)-c(\s|$)', line):
                    counts[stage] += 1
                if stage == 'link' and line.startswith('xhlinker '):
                    counts[stage] += 1
    return counts


def checked_reports(proposed, config, firmware, inputs):
    root = prep.absolute(config['project_root'])
    protected = set(inputs)
    protected.update(prep.absolute(p) for p in config['packages'] + config['toolchain_inputs'] + [config['module']])
    protected.update(prep.absolute(t['path']) for t in config['tools'].values())
    protected.update(prep.absolute(r['path']) for r in firmware['runtime_objects'] + [firmware['linker_script']])
    if config.get('source_input_list'):
        protected.add(prep.absolute(config['source_input_list']))
    paths = [proposed]
    for stage in ('initial', 'repeat'):
        paths.extend(Path(str(proposed) + '.' + stage + '.json' + suffix) for suffix in CHILD_SUFFIXES)
    for path in paths:
        path = prep.publisher._path(path)
        if prep.publisher._inside(path, root) or not path.parent.is_dir():
            raise ValueError('reports require existing parent outside project_root')
        if path in protected:
            raise ValueError('report/log would overwrite an input')
        if path.exists():
            prep.regular(path)
    return proposed


def run_stage(args, name, report_path):
    child = Path(str(report_path) + '.' + name + '.json')
    out, err = Path(str(child) + '.controller.stdout.log'), Path(str(child) + '.controller.stderr.log')
    argv = ['--config', args.config, '--firmware-config', args.firmware_config,
            '--wasmtime', args.wasmtime, '--report', str(child)]
    if name == 'initial' and args.prepare:
        argv.append('--prepare')
    with out.open('w', encoding='utf-8') as stdout, err.open('w', encoding='utf-8') as stderr:
        with contextlib.redirect_stdout(stdout), contextlib.redirect_stderr(stderr):
            try:
                status = workflow.main(argv)
            except Exception:
                traceback.print_exc()
                status = 1
    result = {'report': str(child), 'controller_stdout': str(out), 'controller_stderr': str(err), 'returncode': status}
    if status:
        return result, None
    detail = json.loads(prep.regular(child).read_text(encoding='utf-8'))
    if not detail.get('success'):
        raise ValueError(name + ' workflow reported failure despite status zero')
    result['commands'] = command_counts(detail)
    return result, detail


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    for key in ('config', 'firmware-config', 'wasmtime', 'report'):
        parser.add_argument('--' + key, required=True)
    parser.add_argument('--prepare', action='store_true')
    parser.add_argument('--expect-fresh', action='store_true',
                        help='require one initial compile per declared object and exactly two link commands; never deletes artifacts')
    parser.add_argument('--expect-objects', type=positive,
                        help='require this many declared objects and initial compile commands (fresh build assertion)')
    args = parser.parse_args(argv)
    report = {'success': False, 'prepared_initial': args.prepare,
              'fresh_requested': args.expect_fresh or args.expect_objects is not None,
              'fresh_build_verified': False,
              'boundary': 'Trusted configs; host prepared pins and WASI source checks remain the existing workflow boundaries. No runtime probes run. Failures preserve stage evidence and build writes.'}
    destination = None
    try:
        config_path, firmware_path, runtime = [prep.regular(Path(p).absolute(), allow_hardlinks=True)
                                               for p in (args.config, args.firmware_config, args.wasmtime)]
        config = prep.load_config(config_path)
        firmware = workflow.load_firmware(firmware_path, config)
        destination = checked_reports(prep.absolute(str(Path(args.report).absolute())), config, firmware,
                                      (config_path, firmware_path, runtime))
        port = prep.absolute(config['project_root']) / 'ports/minimal'
        build = port / config['build']
        report.update(module=config['module'], object_count=len(firmware['object_targets']),
                      input_sha256={str(p): prep.stream_digest(p) for p in (config_path, firmware_path, runtime)})
        if args.expect_objects is not None and args.expect_objects != len(firmware['object_targets']):
            raise ValueError('--expect-objects differs from declared object count')
        for name in ('initial', 'repeat'):
            report['failed_stage'] = name
            # Retain the evidence location even if reading/counting a child report fails.
            report[name] = {'report': str(destination) + '.' + name + '.json', 'incomplete': True}
            result, _ = run_stage(args, name, destination)
            report[name] = result
            if result['returncode']:
                raise ValueError(name + ' workflow failed; see stage report/logs')
            result['image'] = check_image(port, firmware)
            for target in firmware['object_targets']:
                prep.regular(port / target)
            result['snapshot'] = snapshot_tree(build)
            result['snapshot_files'] = len(result['snapshot'])
            workflow.unchanged({Path(p): digest for p, digest in report['input_sha256'].items()})
            if name == 'initial' and report['fresh_requested']:
                if result['commands']['compile'] != len(firmware['object_targets']):
                    raise ValueError('initial compile count differs from declared object count for fresh assertion')
                if result['commands']['link'] != 2:
                    raise ValueError('initial link count must be two for fresh assertion')
                result['fresh_build_verified'] = True
                report['fresh_build_verified'] = True
            if name == 'repeat':
                if any(result['commands'].values()):
                    raise ValueError('repeat build executed compile/link commands')
                before, after = report['initial']['snapshot'], result['snapshot']
                changed = sorted(k for k in before.keys() | after.keys() if before.get(k) != after.get(k))
                report['changed_files'] = changed
                if changed:
                    raise ValueError('repeat BUILD snapshot changed (hash/bytes/mtime or file set)')
        report.pop('failed_stage', None)
        report['success'] = True
    except Exception as error:
        report['error'] = str(error)
    if destination is not None:
        try:
            prep.write_json(destination, report)
        except OSError as error:
            report['success'] = False
            report['report_error'] = str(error)
    # Keep the large snapshots and child prepared pins in external report files.
    print(json.dumps({'success': report['success'], 'report': str(destination) if destination else None,
                      'error': report.get('error'), 'initial': report.get('initial', {}).get('report'),
                      'repeat': report.get('repeat', {}).get('report')}, sort_keys=True))
    return 0 if report['success'] else 1


if __name__ == '__main__':
    sys.exit(main())
