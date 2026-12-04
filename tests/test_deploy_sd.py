"""Manifest-managed SD updates preserve unmanaged/modified user files."""
from pathlib import Path
import importlib.util,json,tempfile,unittest,hashlib,os
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('deploy_sd',ROOT/'tools/deploy_sd.py');deployment=importlib.util.module_from_spec(spec);spec.loader.exec_module(deployment)
def memory_module(mib=4,initial=1):
 def leb(value):
  result=bytearray()
  while value>=128:result.append((value&127)|128);value>>=7
  result.append(value);return bytes(result)
 payload=b'\x01\x01'+leb(initial)+leb(mib*16)
 return b'\0asm\x01\0\0\0\x05'+leb(len(payload))+payload

class DeploySd(unittest.TestCase):
 def fixture(self,base):
  source=base/'source';(source/'build/wasm').mkdir(parents=True);(source/'packages/demo').mkdir(parents=True)
  for app in ['xhcc','xhccm','xhccn','xhlinker']:(source/'build/wasm'/f'{app}.wasm').write_bytes(memory_module())
  (source/'packages/demo/package.ini').write_text('id=demo\n');(source/'packages/demo/current.rules').write_text('current');(source/'packages/demo/old.rules').write_text('old');(source/'packages/demo/ignored.wasm').write_bytes(b'ignored')
  return source,base/'sd'
 def test_update_removes_only_unchanged_old_managed_files(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));deployment.deploy(sd,source);(sd/'user.txt').write_text('user');(sd/'examples/make-demo/output.o').write_bytes(b'object');(sd/'packages/demo/modified.rules').write_text('old')
   manifest=json.loads((sd/'installation.json').read_text());manifest['files']['packages/demo/modified.rules']={'bytes':3,'sha256':hashlib.sha256(b'old').hexdigest()};(sd/'installation.json').write_text(json.dumps(manifest));(sd/'packages/demo/modified.rules').write_text('user edited')
   # Explicit verified source path; this fixture removes its old managed input.
   stale_source=source/'packages/demo/old.rules';self.assertEqual(stale_source.resolve(),(source/'packages/demo/old.rules').resolve());stale_source.unlink();(source/'build/wasm/xhcc.wasm').write_bytes(memory_module(initial=2))
   result=deployment.deploy(sd,source);self.assertFalse((sd/'packages/demo/old.rules').exists());self.assertEqual((sd/'user.txt').read_text(),'user');self.assertEqual((sd/'examples/make-demo/output.o').read_bytes(),b'object');self.assertEqual((sd/'packages/demo/modified.rules').read_text(),'user edited');self.assertEqual((sd/'xhcc.wasm').read_bytes(),memory_module(initial=2));self.assertIn('packages/demo/modified.rules',result['preserved_modified']);self.assertFalse(list((sd/'packages').rglob('*.wasm')))
   manifest=json.loads((sd/'installation.json').read_text());self.assertNotIn('user.txt',manifest['files']);self.assertNotIn('packages/demo/modified.rules',manifest['files']);self.assertFalse(list(sd.rglob('.xhcc-install-*')))
 def test_invalid_old_manifest_rejected_before_updates(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));deployment.deploy(sd,source);original=(sd/'xhcc.wasm').read_bytes();(source/'build/wasm/xhcc.wasm').write_bytes(memory_module(initial=2))
   for name in ['../outside','/absolute','C:/absolute','packages/../outside','packages\\escape','packages//empty','installation.json']:
    with self.subTest(name=name):
     (sd/'installation.json').write_text(json.dumps({'layout':'xhcc.sd.v1','files':{name:{'bytes':0,'sha256':'0'*64}}}));self.assertRaises(ValueError,deployment.deploy,sd,source);self.assertEqual((sd/'xhcc.wasm').read_bytes(),original)
 def test_symlink_destination_rejected(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));outside=Path(tmp)/'outside';outside.mkdir()
   try:sd.symlink_to(outside,target_is_directory=True)
   except OSError as error:self.skipTest(f'symlink creation unavailable: {error}')
   self.assertRaises(ValueError,deployment.deploy,sd,source);self.assertEqual(list(outside.iterdir()),[])
 def test_windows_junction_destination_rejected(self):
  if os.name!='nt':self.skipTest('Windows junction gate')
  import subprocess
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));outside=Path(tmp)/'outside';outside.mkdir();result=subprocess.run(['cmd','/c','mklink','/J',str(sd),str(outside)],capture_output=True,text=True)
   self.assertEqual(result.returncode,0,result.stderr);self.assertRaises(ValueError,deployment.deploy,sd,source);self.assertEqual(list(outside.iterdir()),[])
 def test_atomic_replacement_failure_preserves_existing_app(self):
  from unittest.mock import patch
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));deployment.deploy(sd,source);before=(sd/'xhcc.wasm').read_bytes();manifest=(sd/'installation.json').read_bytes();(source/'build/wasm/xhcc.wasm').write_bytes(memory_module(initial=2))
   with patch.object(deployment.os,'replace',side_effect=OSError('injected replace failure')):self.assertRaises(OSError,deployment.deploy,sd,source)
   self.assertEqual((sd/'xhcc.wasm').read_bytes(),before);self.assertEqual((sd/'installation.json').read_bytes(),manifest);self.assertFalse(list(sd.rglob('.xhcc-install-*')))
 def test_budget_caps_are_trusted_policy_and_checked_before_writes(self):
  for budget,cap in [('general',32),('compact',4),('large',64)]:
   with self.subTest(budget=budget),tempfile.TemporaryDirectory() as tmp:
    source,sd=self.fixture(Path(tmp))
    for path in (source/'build/wasm').glob('*.wasm'):path.write_bytes(memory_module(cap))
    deployment.deploy(sd,source,budget=budget)
    manifest=json.loads((sd/'installation.json').read_text());policy=manifest['budget']
    self.assertEqual((policy['preset'],policy['max_mib']),(budget,cap))
    for name,entry in policy['applications'].items():
     self.assertEqual(entry['maximum_bytes'],cap*1024*1024)
     self.assertEqual(entry['sha256'],manifest['files'][name]['sha256'])
    before=(sd/'installation.json').read_bytes();app_before=(sd/'xhcc.wasm').read_bytes()
    (source/'build/wasm/xhcc.wasm').write_bytes(memory_module(cap+1))
    with self.assertRaisesRegex(ValueError,f'{cap} MiB'):deployment.deploy(sd,source,budget=budget)
    self.assertEqual((sd/'installation.json').read_bytes(),before);self.assertEqual((sd/'xhcc.wasm').read_bytes(),app_before)
 def test_general_policy_accepts_smaller_legacy_module(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));deployment.deploy(sd,source)
   data=json.loads((sd/'installation.json').read_text())
   self.assertEqual(data['budget']['max_mib'],32);self.assertEqual(data['runtime'],{'runtime':'host','required_environment':{},'output_naming':'replaceable'})
   self.assertEqual(data['budget']['applications']['xhcc.wasm']['maximum_bytes'],4*1024*1024)
   # Old v1 manifests without policy remain usable for managed updates.
   del data['budget'];del data['runtime'];(sd/'installation.json').write_text(json.dumps(data));deployment.deploy(sd,source)
 def test_explicit_flat_and_nested_build_directories(self):
  for nested in [False,True]:
   with self.subTest(nested=nested),tempfile.TemporaryDirectory() as tmp:
    source,sd=self.fixture(Path(tmp));directory=source/'compact'
    for app in ['xhcc','xhccm','xhccn','xhlinker']:
     path=directory/app/f'{app}.wasm' if nested else directory/f'{app}.wasm'
     path.parent.mkdir(parents=True,exist_ok=True);path.write_bytes(memory_module(4,initial=2))
    deployment.deploy(sd,source,budget='compact',build_dir='compact')
    self.assertEqual((sd/'xhcc.wasm').read_bytes(),memory_module(4,initial=2))
 def test_unknown_manifest_fields_still_rejected(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd=self.fixture(Path(tmp));deployment.deploy(sd,source)
   data=json.loads((sd/'installation.json').read_text());data['unknown']=True;(sd/'installation.json').write_text(json.dumps(data))
   self.assertRaises(ValueError,deployment.deploy,sd,source)
if __name__=='__main__':unittest.main()
