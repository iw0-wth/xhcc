#!/usr/bin/env python3
"""Consume a trusted, published minimal-mcu preparation with its fixed WASI module.

The author of config/profile/manifest is trusted. Host hashes bind declared live
inputs and identity snapshots; the module's C resource gate checks the manifest
and directory membership. Hashes are observations, not a concurrent-writer lock.
Only explicit targets are supported; this is not a generic GNU Make runner.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys

import prepare_micropython as prep

WRAPPER = ('include Makefile\n\noverride CC = arm-none-eabi-gcc\n'
           'override define compile_c\n'
           '$(CC) --package-root /packages $(CFLAGS) -c -MD -MP -MF $(@:.o=.P) -o $@ $<\n'
           'endef\n').encode('utf-8')
SHA = re.compile(r'[0-9a-f]{64}\Z')


def targets_checked(targets):
    if not targets or len(targets) > 8192:
        raise ValueError('select 1..8192 explicit targets')
    for target in targets:
        prep.relative(target)
        if (len(target.encode('utf-8')) > 511 or target.startswith('-') or
                any(c in target for c in '=:$#;|&<>`\"\'') or
                any(c.isspace() for c in target)):
            raise ValueError('unsupported target name: ' + target)
    return targets


def read_targets(path):
    with prep.regular(path).open('rb') as stream:
        data = stream.read(8192 * 512 + 1)
    if len(data) > 8192 * 512 or b'\r' in data or not data.endswith(b'\n'):
        raise ValueError('targets-file requires bounded UTF-8 LF lines with final newline')
    return data.decode('utf-8').splitlines()


def checked_profile(config):
    root = prep.absolute(config['project_root'])
    port = prep.publisher._path(root / 'ports/minimal')
    build = prep.publisher._path(port / config['build'])
    if not build.is_dir():
        raise ValueError('prepared build directory must already exist')
    manifest = prep.regular(build / 'prepared/resources.manifest')
    profile_path = prep.regular(build / 'prepared/identity/profile.json')
    profile = json.loads(profile_path.read_text(encoding='utf-8'), object_pairs_hook=prep.unique_object)
    # Equality deliberately preserves flag/array order, exact path strings and
    # environment values while ignoring JSON object field ordering.
    if (not isinstance(profile, dict) or
            json.dumps(profile.get('config'), sort_keys=True) != json.dumps(config, sort_keys=True)):
        raise ValueError('current config differs from published profile.config')
    pins = profile.get('host_pins')
    if not isinstance(pins, dict) or not pins:
        raise ValueError('published host_pins required')
    tools = {str(Path(t['path'])) for t in config['tools'].values()}
    required = {str(root / p) for p in config['source_paths'] + config['producer_inputs']}
    originals = config['packages'] + config['toolchain_inputs'] + [config['module']]
    if config.get('source_input_list'):
        originals += [config['source_input_list']]
    required.update(str(Path(p)) for p in originals)
    required.update(tools)
    if not required <= set(pins):
        raise ValueError('published host_pins missing declared inputs')
    for text, digest in pins.items():
        path = prep.absolute(text)
        if not isinstance(digest, str) or not SHA.fullmatch(digest):
            raise ValueError('invalid host pin: ' + text)
        if prep.stream_digest(prep.regular(path, str(path) in tools)) != digest:
            raise ValueError('live declared input changed: ' + text)
    expected = []
    groups = [('packages', config['packages']), ('toolchain', config['toolchain_inputs']),
              ('module', [config['module']])]
    if config.get('source_input_list'):
        groups.append(('source-list', [config['source_input_list']]))
    for group, paths in groups:
        for index, text in enumerate(paths):
            digest = pins[str(Path(text))]
            logical = config['build'] + '/prepared/identity/' + group + '/' + str(index) + '-' + digest + '.bin'
            expected.append({'original': text, 'sha256': digest, 'snapshot': logical})
    if profile.get('snapshots') != expected:
        raise ValueError('published snapshot mapping differs from config and host pins')
    for entry in expected:
        if prep.stream_digest(prep.regular(port / entry['snapshot'])) != entry['sha256']:
            raise ValueError('published identity snapshot changed: ' + entry['snapshot'])
    return root, port, build, manifest, profile_path, pins, tools


def consume(config, wasmtime, report_path, report, targets, dry_run=False, check_only=False):
    root, port, build, manifest, profile_path, pins, tools = checked_profile(config)
    if not config['packages']:
        raise ValueError('declared package files required')
    package_root = prep.publisher._path(Path(os.path.commonpath([str(Path(p).parent) for p in config['packages']])))
    if package_root == Path(package_root.anchor) or '::' in str(package_root) or '::' in str(root):
        raise ValueError('unsafe package/project preopen root')
    if config['environment'].get('XHCC_PACKAGE_ROOT', '/packages') != '/packages':
        raise ValueError('XHCC_PACKAGE_ROOT must be /packages')
    flags = [s.replace('$(BUILD)', config['build']) for s in config['cflags']]
    if any('$' in s or '\r' in s for s in flags):
        raise ValueError('only literal $(BUILD) substitution is supported in cflags')
    runtime = prep.regular(wasmtime, allow_hardlinks=True)
    runtime_sha = prep.stream_digest(runtime)
    wrapper = prep.publisher._path(build / 'xhccm-consume.mk')
    if wrapper.exists():
        prep.regular(wrapper)
    variables = ['CROSS=1', 'XHCC_MCU_ONLY=1', 'MICROPY_ROM_TEXT_COMPRESSION=0',
                 'MICROPY_USE_COMPILER_PLUGIN=none', 'FROZEN_MANIFEST=',
                 'BUILD=' + config['build'], 'HEADER_BUILD=' + config['build'] + '/prepared/genhdr',
                 'CFLAGS=' + ' '.join(flags), 'CC=arm-none-eabi-gcc']
    declared_environment = dict(config['environment'], XHCC_PACKAGE_ROOT='/packages')
    guest_environment = [argument for key, value in declared_environment.items()
                         for argument in ('--env', key + '=' + value)]
    command = [str(runtime), 'run', '--dir=' + str(root) + '::/',
               '--dir=' + str(package_root) + '::/packages', *guest_environment,
               config['module'], 'make', '--resource-manifest', config['build'] + '/prepared/resources.manifest',
               '-C', '/ports/minimal', '-f', config['build'] + '/xhccm-consume.mk',
               *(['-n'] if dry_run else []), *variables, *targets]
    report.update(argv=command, cwd=str(port), guest_cwd='/ports/minimal',
                  profile=str(profile_path), profile_sha256=prep.stream_digest(profile_path),
                  manifest=str(manifest), manifest_sha256=prep.stream_digest(manifest),
                  host_pins=pins, wasmtime={'path': str(runtime), 'sha256': runtime_sha,
                  'binding': 'caller-selected runtime; not pinned by preparation'},
                  config_cflags=config['cflags'], effective_cflags=flags, cflags=' '.join(flags),
                  environment=declared_environment,
                  targets=targets, wrapper=str(wrapper), wrapper_sha256=hashlib.sha256(WRAPPER).hexdigest(),
                  dry_run=dry_run, check_only=check_only,
                  boundary='Trusted profile author; C gate validates manifest and directory membership. Hash checks do not exclude concurrent writers.')
    if check_only:
        report['host_validated'] = True
        return 0
    # All config, input, snapshot, runtime and command checks precede writes.
    if not wrapper.exists() or wrapper.read_bytes() != WRAPPER:
        wrapper.write_bytes(WRAPPER)
    stdout_path, stderr_path = Path(str(report_path) + '.stdout.log'), Path(str(report_path) + '.stderr.log')
    report.update(stdout=str(stdout_path), stderr=str(stderr_path), started=True)
    environment = dict(os.environ, **config['environment'])
    environment['XHCC_PACKAGE_ROOT'] = '/packages'
    with stdout_path.open('wb') as out, stderr_path.open('wb') as err:
        result = subprocess.run(command, cwd=port, env=environment, stdout=out, stderr=err)
    report['returncode'] = result.returncode
    # Recheck even on a nonzero process exit. Artifacts cannot be rolled back.
    for text, digest in pins.items():
        if prep.stream_digest(prep.regular(Path(text), text in tools)) != digest:
            raise ValueError('live declared input changed during consumption: ' + text)
    if prep.stream_digest(runtime) != runtime_sha:
        raise ValueError('runtime changed during consumption')
    report['inputs_unchanged'] = True
    return result.returncode


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--config', required=True)
    parser.add_argument('--wasmtime', required=True)
    parser.add_argument('--report', required=True)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument('--dry-run', action='store_true', help='run fixed WASI make -n, including its C resource gate')
    mode.add_argument('--check-only', action='store_true', help='host checks only; no wrapper write or module execution')
    parser.add_argument('--targets-file', help='UTF-8 LF target names, relative to caller cwd')
    parser.add_argument('targets', nargs='*')
    args = parser.parse_args(argv)
    report = {'started': False}
    report_path = None
    status = 1
    try:
        config_path = prep.regular(Path(args.config).absolute())
        config = prep.load_config(config_path)
        runtime = prep.absolute(str(Path(args.wasmtime).absolute()))
        proposed = prep.absolute(str(Path(args.report).absolute()))
        root = prep.absolute(config['project_root'])
        if prep.publisher._inside(proposed, root) or not proposed.parent.is_dir():
            raise ValueError('report and sibling logs require existing parent outside project_root')
        protected = {config_path, runtime} | {Path(p) for p in config['packages'] + config['toolchain_inputs'] + [config['module']]}
        protected |= {Path(t['path']) for t in config['tools'].values()}
        if config.get('source_input_list'):
            protected.add(Path(config['source_input_list']))
        if args.targets_file:
            protected.add(Path(args.targets_file).absolute())
        for path in (proposed, Path(str(proposed) + '.stdout.log'), Path(str(proposed) + '.stderr.log')):
            prep.publisher._path(path)
            if path in protected:
                raise ValueError('report/log would overwrite an input')
            if path.exists():
                prep.regular(path)
        report_path = proposed
        targets = args.targets + (read_targets(Path(args.targets_file).absolute()) if args.targets_file else [])
        targets_checked(targets)
        status = consume(config, runtime, report_path, report, targets, args.dry_run, args.check_only)
    except Exception as error:
        report['error'] = str(error)
        status = 1
    if report_path is not None:
        try:
            prep.write_json(report_path, report)
        except OSError as error:
            report['report_error'] = str(error)
            status = 1
    print(json.dumps(report, sort_keys=True))
    return status


if __name__ == '__main__':
    sys.exit(main())
