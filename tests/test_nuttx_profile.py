"""Frozen runtime plans and deployment proof reject host artifacts."""
from pathlib import Path
import hashlib,importlib.util,json,subprocess,sys,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('profile_deploy_tests',ROOT/'tests/test_deploy_sd.py');fixtures=importlib.util.module_from_spec(spec);spec.loader.exec_module(fixtures)
deployment=fixtures.deployment
class NuttXProfile(unittest.TestCase):
 def plan(self,*args):
  result=subprocess.run([sys.executable,'tools/build.py','--print-artifacts',*args],cwd=ROOT,capture_output=True,text=True)
  self.assertEqual(result.returncode,0,result.stderr);return json.loads(result.stdout)
 def test_default_general_and_runtime_isolation(self):
  host=self.plan();self.assertEqual(host['runtime'],'host');self.assertTrue(host['publish_production']);self.assertEqual(host['memory_bytes'],33554432)
  for budget in ['general','compact','large']:
   for options in [(),('--profile','expanded')]:
    with self.subTest(budget=budget,options=options):
     plan=self.plan('--runtime','nuttx-13.1.1','--budget',budget,*options)
     self.assertFalse(plan['publish_production']);self.assertEqual(plan['output_policy'],'no-replace');self.assertEqual(plan['runtime_compile_defines'],['-DXH_NUTTX_13_1_1=1']);self.assertEqual(plan['output_naming'],'versioned-exclusive')
     self.assertEqual(plan['freeze']['nuttx_commit'],'4268617f28ad0ed7e900a081ea1b33c9347458b3')
     for artifact in plan['artifacts']:self.assertIn(('nuttx-13.1.1',budget),list(zip(Path(artifact['path']).parts,Path(artifact['path']).parts[1:])))
  self.assertEqual(self.plan('--runtime','nuttx-13.1.1')['memory_bytes'],33554432)
 def fixture(self,base):
  source,sd=fixtures.DeploySd().fixture(base);directory=source/'freeze'
  for app in ['xhcc','xhccm','xhccn','xhlinker']:
   folder=directory/app;folder.mkdir(parents=True);data=fixtures.memory_module();(folder/(app+'.wasm')).write_bytes(data)
   metadata={'schema':'xhcc.build-config.v1','runtime':'nuttx-13.1.1','app':app,'output_policy':'no-replace','compile_flags':['-DXH_NUTTX_13_1_1=1'],'artifact_sha256':hashlib.sha256(data).hexdigest()}
   (folder/'build-config.json').write_text(json.dumps(metadata))
  (source/'runtime/nuttx-13.1.1').mkdir(parents=True);(source/'runtime/nuttx-13.1.1/env.sh').write_text('XHCC_OUTPUT_POLICY=no-replace\n');(source/'docs').mkdir();(source/'docs/nuttx-13.1.1.lock.json').write_text('{}')
  return source,sd,directory
 def test_requires_explicit_directory_and_proof_for_every_module(self):
  with tempfile.TemporaryDirectory() as tmp:
   source,sd,directory=self.fixture(Path(tmp))
   self.assertRaisesRegex(ValueError,'explicit isolated',deployment.deploy,sd,source,runtime='nuttx-13.1.1')
   self.assertRaisesRegex(ValueError,'metadata missing',deployment.deploy,sd,source,build_dir='build/wasm',runtime='nuttx-13.1.1')
   for app in ['xhcc','xhccm','xhccn','xhlinker']:
    path=directory/app/'build-config.json';original=path.read_text()
    for field,value in [('runtime','host'),('compile_flags',[]),('artifact_sha256','0'*64),('app','wrong')]:
     metadata=json.loads(original);metadata[field]=value;path.write_text(json.dumps(metadata))
     self.assertRaisesRegex(ValueError,'metadata mismatch',deployment.deploy,sd,source,build_dir=directory,runtime='nuttx-13.1.1');self.assertFalse(sd.exists())
    path.write_text(original)
   deployment.deploy(sd,source,build_dir=directory,runtime='nuttx-13.1.1')
   manifest=json.loads((sd/'installation.json').read_text());self.assertEqual(manifest['runtime'],{'runtime':'nuttx-13.1.1','required_environment':{'XHCC_OUTPUT_POLICY':'no-replace'},'output_naming':'versioned-exclusive'})
   self.assertIn('runtime/nuttx-13.1.1/env.sh',manifest['files']);self.assertIn('runtime/nuttx-13.1.1/runtime-lock.json',manifest['files'])
   deployment.deploy(sd,source,build_dir=directory,runtime='nuttx-13.1.1')
   deployment.deploy(sd,source);self.assertFalse((sd/'runtime/nuttx-13.1.1/env.sh').exists())
if __name__=='__main__':unittest.main()
