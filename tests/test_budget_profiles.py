"""Trusted audit ceilings preserve compact API compatibility and feature gates."""
from contextlib import redirect_stdout, redirect_stderr
import importlib.util
import io
import json
from pathlib import Path
import tempfile
import unittest

ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('budget_wasm_audit',ROOT/'tools/wasm_audit.py')
audit_module=importlib.util.module_from_spec(spec);spec.loader.exec_module(audit_module)

def leb(value):
 result=bytearray()
 while value>=128:result.append((value&127)|128);value>>=7
 result.append(value);return bytes(result)

def string(value):
 value=value.encode();return leb(len(value))+value

def section(kind,payload):return bytes([kind])+leb(len(payload))+payload

def module(mib,features=(),host=None,flags=1):
 data=b'\0asm\x01\0\0\0'
 if host is not None:data+=section(2,b'\x01'+string(host)+string('call')+b'\x00\x00')
 data+=section(5,b'\x01'+leb(flags)+b'\x01'+leb(mib*16))
 if features:data+=section(0,string('target_features')+leb(len(features))+b''.join(b'+'+string(f) for f in features))
 return data

class BudgetProfiles(unittest.TestCase):
 def setUp(self):
  self.temp=tempfile.TemporaryDirectory();self.addCleanup(self.temp.cleanup);self.path=Path(self.temp.name)/'app.wasm'
 def cli(self,*args):
  output=io.StringIO()
  with redirect_stdout(output):audit_module.main([str(self.path),*args])
  return json.loads(output.getvalue())
 def test_public_function_remains_compact_by_default(self):
  self.path.write_bytes(module(4));audit_module.audit(self.path)
  self.path.write_bytes(module(5))
  with self.assertRaisesRegex(ValueError,'4 MiB'):audit_module.audit(self.path)
 def test_cli_budget_boundaries(self):
  for preset,cap in [('general',32),('compact',4),('large',64)]:
   with self.subTest(preset=preset):
    self.path.write_bytes(module(cap));result=self.cli('--budget',preset)
    self.assertEqual(result['budget'],{'preset':preset,'max_mib':cap,'source':'preset'})
    self.assertEqual(result['memories'][0]['maximum_bytes'],cap*1024*1024)
    self.path.write_bytes(module(cap+1))
    with redirect_stderr(io.StringIO()),self.assertRaises(SystemExit) as error:self.cli('--budget',preset)
    self.assertEqual(error.exception.code,1)
 def test_default_cli_and_explicit_override(self):
  self.path.write_bytes(module(32));self.assertEqual(self.cli()['budget']['max_mib'],32)
  self.path.write_bytes(module(12));self.assertEqual(self.cli('--max-mib','12')['budget']['source'],'explicit')
  self.path.write_bytes(module(13))
  with redirect_stderr(io.StringIO()),self.assertRaises(SystemExit):self.cli('--max-mib','12')
  for maximum in ['0','-1']:
   with redirect_stderr(io.StringIO()),self.assertRaises(SystemExit):self.cli('--max-mib',maximum)
 def test_large_budget_does_not_relax_features_or_imports(self):
  cases=[module(32,host='other_host'),module(32,flags=3),module(32,flags=5)]
  cases.extend(module(32,features=[feature]) for feature in ['simd128','relaxed-simd','atomics','memory64','exception-handling','multimemory','tail-call'])
  for data in cases:
   with self.subTest(data=data):
    self.path.write_bytes(data)
    with self.assertRaises(ValueError):audit_module.audit(self.path,max_mib=64)
  self.path.write_bytes(module(32,host='wasi_snapshot_preview1'));audit_module.audit(self.path,max_mib=32)

if __name__=='__main__':unittest.main()
