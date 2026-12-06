#!/usr/bin/env python3
"""Trusted host receipt-plan primitives; never compile, mutate caches or run producers.

Bind the exact module, package content closure, target ABI, tool, logical source
cwd, source identity and effective argv. Source/header content is verified by
core receipts, not folded into a project-wide key. A caller must seal generated
plans/graphs and current protected inputs with prepare_resources before execution.
These hashes express caller compatibility intent, not author authentication.
"""
import hashlib
import json
import re

OUTPUT_OPTIONS = frozenset(('-o', '-MF', '--build-receipt', '--receipt-contract'))
DIAGNOSTIC_OPTIONS = frozenset(('--memory-report',))


def effective_argv(argv):
    """Remove only separate output/publication options and the known observer.

    Preserve all source/include/CPU/optimization/define and ordering information.
    Reject missing option values. Attached output spellings are deliberately kept
    conservatively, rather than guessing whether an unfamiliar spelling is safe.
    """
    result = []
    iterator = iter(argv)
    for item in iterator:
        if item in OUTPUT_OPTIONS:
            if next(iterator, None) is None:
                raise ValueError('missing value for '+item)
        elif item not in DIAGNOSTIC_OPTIONS:
            result.append(item)
    return result


def contract(module_sha256, package_content_sha256, target_abi, tool,
             logical_source_cwd, source_identity, argv, package_root='/packages'):
    for digest in (module_sha256, package_content_sha256):
        if not re.fullmatch('[0-9a-f]{64}', digest):
            raise ValueError('expected lowercase SHA256')
    values = dict(domain='xhcc-receipt-build-v1', module_sha256=module_sha256,
                  package_content_sha256=package_content_sha256,
                  target_abi=target_abi, tool=tool, package_root=package_root,
                  logical_source_cwd=logical_source_cwd,
                  source_identity=source_identity, effective_argv=effective_argv(argv))
    if not all(isinstance(values[k], str) and values[k] for k in
               ('target_abi','tool','package_root','logical_source_cwd','source_identity')):
        raise ValueError('empty or non-text compatibility identity')
    encoded = json.dumps(values, sort_keys=True, separators=(',', ':')).encode('utf-8')
    return hashlib.sha256(encoded).hexdigest(), values


def reuse_plan(rows):
    """Emit (new logical target, expected contract, prior receipt) rows in order.

    Missing cache paths are allowed. Only core verification can grant reuse.
    This function never inspects or copies a cached object or receipt.
    """
    result = ['XHREUSE1\n']; seen = set(); count = 0
    for target, key, receipt in rows:
        count += 1
        if count > 512:
            raise ValueError('plan exceeds 512 entries')
        for path in (target, receipt):
            if (not isinstance(path, str) or not path or len(path.encode('utf-8')) > 511
                    or any(c.isspace() or c in '\\:$%#\"\'`;&|<>*?[]=(){}' or ord(c)<32 or ord(c)==127 for c in path)):
                raise ValueError('unsupported receipt path')
        if target in seen:
            raise ValueError('duplicate logical target')
        seen.add(target)
        if not re.fullmatch('[0-9a-f]{64}', key):
            raise ValueError('expected lowercase contract SHA256')
        result.append(target+'\t'+key+'\t'+receipt+'\n')
    text = ''.join(result)
    if len(text.encode('utf-8')) > 256*1024:
        raise ValueError('plan exceeds 256 KiB')
    return text
