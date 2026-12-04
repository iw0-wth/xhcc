"""Object cache correctness using small actual WASI SDK translation units."""
from pathlib import Path
import importlib.util,os,subprocess,sys,tempfile,unittest
ROOT=Path(__file__).resolve().parents[1]
spec=importlib.util.spec_from_file_location('build_cache',ROOT/'tools/build_cache.py');cachemodule=importlib.util.module_from_spec(spec);spec.loader.exec_module(cachemodule)
SDK=Path(os.environ.get('WASI_SDK_PATH',r'D:\wasi-sdk-34.0-x86_64-windows'))
class BuildCache(unittest.TestCase):
 @classmethod
 def setUpClass(cls):
  if os.name=='nt':
   pd=Path(sys.executable).parent;os.environ['PATH']=str(pd)+os.pathsep+str(pd/'Library/bin')+os.pathsep+os.environ.get('PATH','')
  cls.identity=cachemodule.compiler_identity(SDK/'bin/clang.exe')
 def test_hits_invalidation_and_corrupt_cache_recompile(self):
  with tempfile.TemporaryDirectory(prefix='xh-cache-') as tmp:
   root=Path(tmp);(root/'include').mkdir();header=root/'include/value.h';header.write_text('#define VALUE 17\n');source=root/'probe.c';source.write_text('#include "value.h"\nint value(void){return VALUE;}\n');output=root/'probe.o';flags=['--target=wasm32-wasip1','-Oz','-g0','-I'+str(root/'include')];calls=[]
   def run(cmd):calls.append(cmd);p=subprocess.run(cmd,capture_output=True,text=True);self.assertEqual(p.returncode,0,p.stderr)
   def current():return cachemodule.ObjectCache(root/'cache',self.identity,cachemodule.header_snapshot(root,root/'no-sdk'))
   cache=current();self.assertFalse(cache.compile(source,flags,output,run));original=output.read_bytes();self.assertTrue(cache.compile(source,flags,root/'second.o',run));self.assertEqual(len(calls),1);self.assertEqual((root/'second.o').read_bytes(),original)
   header.write_text('#define VALUE 19\n');cache=current();self.assertFalse(cache.compile(source,flags,output,run));self.assertNotEqual(output.read_bytes(),original)
   source.write_text('#include "value.h"\nint value(void){return VALUE+1;}\n');self.assertFalse(cache.compile(source,flags,output,run))
   self.assertFalse(cache.compile(source,[*flags,'-DCHANGED=1'],output,run))
   changed_identity=dict(self.identity,version=self.identity['version']+' fixturechange');other=cachemodule.ObjectCache(root/'cache',changed_identity,cache.headers);self.assertFalse(other.compile(source,flags,output,run))
   # Corrupt exactly the entry for the next query; digest validation must miss.
   key=cachemodule.object_key(source,flags,self.identity,cache.headers);entry=root/'cache'/key[:2]/(key+'.o');entry.write_bytes(b'corrupt');before=len(calls);self.assertFalse(cache.compile(source,flags,output,run));self.assertEqual(len(calls),before+1);self.assertNotEqual(output.read_bytes(),b'corrupt')
 def test_cache_and_no_cache_objects_are_identical(self):
  with tempfile.TemporaryDirectory(prefix='xh-cache-same-') as tmp:
   root=Path(tmp);source=root/'probe.c';source.write_text('int add(int a,int b){return a+b;}\n');flags=['--target=wasm32-wasip1','-Oz','-g0','-ffunction-sections'];headers=cachemodule.header_snapshot(root,root/'no-sdk')
   def run(cmd):subprocess.run(cmd,check=True,capture_output=True)
   cached=cachemodule.ObjectCache(root/'cache',self.identity,headers);uncached=cachemodule.ObjectCache(root/'cache',self.identity,headers,False);output=root/'probe.o';cached.compile(source,flags,output,run);first=output.read_bytes();cached.compile(source,flags,output,run);self.assertEqual(output.read_bytes(),first);uncached.compile(source,flags,output,run);self.assertEqual(output.read_bytes(),first);self.assertEqual(cached.hits,1);self.assertEqual(uncached.misses,1)
class ExpandedBuildPlan(unittest.TestCase):
 def run_plan(self,*args):return subprocess.run([sys.executable,'tools/build.py',*args],cwd=ROOT,capture_output=True,text=True)
 def test_profiles_paths_and_budget_validation_without_build(self):
  import json
  help=self.run_plan('--help');self.assertEqual(help.returncode,0);self.assertIn('--arena-kib',help.stdout);self.assertIn('--asm-kib',help.stdout)
  default=self.run_plan('--app','xhccn','--print-artifacts');self.assertEqual(default.returncode,0,default.stderr);a=json.loads(default.stdout);self.assertEqual(a['profile'],'default');self.assertTrue(a['publish_production']);self.assertEqual(a['budget_preset'],'general');self.assertEqual(a['arena_bytes'],16777216);self.assertEqual(a['asm_bytes'],2097152);self.assertEqual(a['memory_bytes'],33554432)
  for options in [('--profile','expanded','--arena-kib','2048','--memory-mib','8'),('--arena-kib','2048','--memory-mib','8'),('--memory-mib','64'),('--asm-kib','512')]:
   p=self.run_plan('--app','xhccn','--print-artifacts',*options);self.assertEqual(p.returncode,0,p.stderr);plan=json.loads(p.stdout);self.assertEqual(plan['profile'],'expanded');self.assertFalse(plan['publish_production']);self.assertIn('expanded',Path(plan['artifacts'][0]['path']).parts)
  for options in [('--arena-kib','0'),('--memory-mib','0'),('--arena-kib','4096','--memory-mib','4'),('--asm-kib','0'),('--asm-kib','1048577'),('--arena-kib','3072','--asm-kib','1024','--memory-mib','4')]:self.assertNotEqual(self.run_plan('--print-artifacts',*options).returncode,0)
 def test_assembly_budget_isolated_plan_preserves_production(self):
  import json,hashlib
  protected=[ROOT/'build/wasm'/f'{app}.wasm' for app in ['xhcc','xhccm','xhccn','xhlinker']]
  before={str(path):hashlib.sha256(path.read_bytes()).digest() for path in protected if path.exists()}
  p=self.run_plan('--arena-kib','4096','--memory-mib','16','--asm-kib','512','--app','xhccn','--print-artifacts');self.assertEqual(p.returncode,0,p.stderr);plan=json.loads(p.stdout);self.assertEqual(plan['asm_bytes'],524288);self.assertEqual(plan['arena_bytes'],4194304);self.assertEqual(plan['memory_bytes'],16777216);self.assertFalse(plan['publish_production']);self.assertIn('expanded',Path(plan['artifacts'][0]['path']).parts)
  self.assertEqual(before,{name:hashlib.sha256(Path(name).read_bytes()).digest() for name in before})
 def test_machine_code_budget_plan_and_cache_identity(self):
  import json
  default=self.run_plan('--app','xhccn','--print-artifacts');self.assertEqual(default.returncode,0,default.stderr);self.assertEqual(json.loads(default.stdout)['code_bytes'],1048576)
  p=self.run_plan('--arena-kib','4096','--memory-mib','16','--asm-kib','512','--code-kib','256','--app','xhccn','--print-artifacts');self.assertEqual(p.returncode,0,p.stderr);plan=json.loads(p.stdout);self.assertEqual(plan['code_bytes'],262144);self.assertEqual(plan['profile'],'expanded');self.assertFalse(plan['publish_production'])
  for args in [('--code-kib','0'),('--code-kib','1048577'),('--arena-kib','3072','--asm-kib','512','--code-kib','512','--memory-mib','4')]:self.assertNotEqual(self.run_plan('--print-artifacts',*args).returncode,0)
  with tempfile.TemporaryDirectory() as tmp:
   source=Path(tmp)/'source.c';source.write_text('int f(void){return 1;}');identity={'path':'fixture','sha256':'0','version':'fixture'};a=cachemodule.object_key(source,['-DARK_CODE_BUF_SIZE=32768'],identity,'headers',{});b=cachemodule.object_key(source,['-DARK_CODE_BUF_SIZE=262144'],identity,'headers',{});self.assertNotEqual(a,b)
 def test_project_linker_profile_isolated_and_bounded(self):
  import json
  p=self.run_plan('--budget','compact','--app','xhlinker','--print-artifacts');self.assertEqual(p.returncode,0,p.stderr);default=json.loads(p.stdout);self.assertEqual(default['linker_profile'],'default');self.assertEqual(default['linker_compile_defines'],[]);self.assertEqual(default['linker_limits']['objects'],32);self.assertEqual(default['linker_limits']['heap_bytes'],524288)
  p=self.run_plan('--app','xhlinker','--linker-profile','project','--memory-mib','32','--print-artifacts');self.assertEqual(p.returncode,0,p.stderr);project=json.loads(p.stdout);self.assertEqual(project['profile'],'expanded');self.assertFalse(project['publish_production']);self.assertEqual(project['linker_limits'],{'objects':256,'sections':2048,'symbols':32768,'names_bytes':1048576,'heap_bytes':4194304,'output_bytes':2097152});self.assertEqual(len(project['linker_compile_defines']),6);self.assertIn('-DXH_ELF_LINK_MAX_MEMORY=4194304',project['linker_compile_defines'])
  self.assertNotEqual(self.run_plan('--linker-profile','unbounded','--print-artifacts').returncode,0)
 def test_arena_compile_flag_changes_object_cache_key(self):
  with tempfile.TemporaryDirectory() as tmp:
   source=Path(tmp)/'source.c';source.write_text('int f(void){return 1;}');identity={'path':'fixture','sha256':'0','version':'fixture'}
   a=cachemodule.object_key(source,['-DARK_POOL_SIZE=1048576'],identity,'headers',{});b=cachemodule.object_key(source,['-DARK_POOL_SIZE=2097152'],identity,'headers',{});self.assertNotEqual(a,b)
   c=cachemodule.object_key(source,['-DARK_ASM_BUF_SIZE=131072'],identity,'headers',{});d=cachemodule.object_key(source,['-DARK_ASM_BUF_SIZE=524288'],identity,'headers',{});self.assertNotEqual(c,d)
 def test_runtime_macro_changes_cache_identity(self):
  with tempfile.TemporaryDirectory() as tmp:
   source=Path(tmp)/'source.c';source.write_text('int f(void){return 1;}');identity={'path':'fixture','sha256':'0','version':'fixture'}
   host=cachemodule.object_key(source,[],identity,'headers',{});nuttx=cachemodule.object_key(source,['-DXH_NUTTX_13_1_1=1'],identity,'headers',{});self.assertNotEqual(host,nuttx)
class BudgetPresets(unittest.TestCase):
 def plan(self,*args):
  import json
  result=subprocess.run([sys.executable,'tools/build.py','--print-artifacts',*args],cwd=ROOT,capture_output=True,text=True)
  self.assertEqual(result.returncode,0,result.stderr);return json.loads(result.stdout)
 def test_nine_native_and_wasm_preset_plans(self):
  presets={'compact':(4,1024,128,32),'general':(32,16384,2048,1024),'large':(64,32768,4096,2048)}
  for budget,values in presets.items():
   for mode in [(),('--native',),('--native','--profile','expanded')]:
    with self.subTest(budget=budget,mode=mode):
     plan=self.plan('--budget',budget,*mode);self.assertEqual(tuple(plan[key] for key in ['memory_bytes','arena_bytes','asm_bytes','code_bytes']),(values[0]*1048576,*(v*1024 for v in values[1:])))
     self.assertEqual(plan['make_memory_bytes'],{'compact':65536,'general':2097152,'large':4194304}[budget]);self.assertEqual(plan['budget_preset'],budget);self.assertTrue(all(value=='preset:'+budget for value in plan['budget_sources'].values()))
     self.assertEqual(plan['publish_production'],budget=='general' and not mode)
     parts=Path(plan['artifacts'][0]['path']).parts
     if '--profile' in mode:self.assertIn('expanded',parts)
     elif budget!='general':self.assertIn(budget,parts)
 def test_override_precedence_and_same_value_production(self):
  plan=self.plan('--arena-kib','16384');self.assertTrue(plan['publish_production']);self.assertEqual(plan['budget_sources']['arena_kib'],'explicit')
  plan=self.plan('--budget','compact','--arena-kib','2048','--memory-mib','8');self.assertEqual(plan['arena_bytes'],2097152);self.assertEqual(plan['asm_bytes'],131072);self.assertFalse(plan['publish_production']);self.assertEqual(plan['profile'],'expanded')
  plan=self.plan('--profile','expanded');self.assertFalse(plan['publish_production']);self.assertIn('expanded',Path(plan['artifacts'][0]['path']).parts)
 def test_effective_linker_profiles_and_budget_cache_identity(self):
  general=self.plan();self.assertEqual(general['linker_profile'],'general');self.assertEqual(general['linker_limits']['heap_bytes'],12582912);self.assertEqual(general['linker_limits']['sections'],4096)
  small=self.plan('--linker-profile','default');self.assertEqual(small['linker_limits']['heap_bytes'],524288);self.assertFalse(small['publish_production']);self.assertEqual(small['memory_bytes'],33554432)
  with tempfile.TemporaryDirectory() as tmp:
   source=Path(tmp)/'source.c';source.write_text('int f(void){return 1;}');identity={'path':'fixture','sha256':'0','version':'fixture'}
   keys={cachemodule.object_key(source,[f'-DXH_BUILD_BUDGET_CLASS={v}'],identity,'headers',{}) for v in range(3)};self.assertEqual(len(keys),3)
class NoPythonDependencies(unittest.TestCase):
 def test_make_profiles_sdk_headers_and_tool_timestamps(self):
  import shutil,time
  make=Path(os.environ.get('GNU_MAKE',r'D:\msys64\usr\bin\make.exe'))
  if not make.is_file():self.skipTest('GNU Make unavailable')
  with tempfile.TemporaryDirectory(prefix='xh-nopy-deps-') as tmp:
   root=Path(tmp);shutil.copy2(ROOT/'Makefile.nopy',root/'Makefile.nopy');(root/'src').mkdir();(root/'include').mkdir();(root/'src/probe.c').write_text('int f(void){return 1;}\n');sdk=root/'sdk';(sdk/'share/wasi-sysroot/include').mkdir(parents=True);header=sdk/'share/wasi-sysroot/include/runtime.def';header.write_text('first\n')
   cc=root/'cc.sh';opt=root/'opt.sh';validate=root/'validate.sh'
   cc.write_text('#!/bin/sh\nprintf "cc\\n" >> calls.log\nprevious=\nfor arg do\n if [ "$previous" = -o ]; then output="$arg"; fi\n previous="$arg"\ndone\nprintf "%s\\n" "$*" > "$output"\n')
   opt.write_text('#!/bin/sh\nprintf "opt\\n" >> calls.log\ninput="$1"\nprevious=\nfor arg do\n if [ "$previous" = -o ]; then output="$arg"; fi\n previous="$arg"\ndone\ncp "$input" "$output"\n')
   validate.write_text('#!/bin/sh\nprintf "validate\\n" >> calls.log\n')
   # Keep fake tools executable on POSIX as well; this fixture exercises Make
   # decisions, while the two tests above compile actual WASI objects.
   for p in [cc,opt,validate]:p.chmod(0o755)
   env=os.environ.copy();env['PATH']=r'D:\msys64\usr\bin'+os.pathsep+env.get('PATH','')
   base=[str(make),'-f','Makefile.nopy','xhcc','COMMON_SRC=src/probe.c','WASI_SDK_PATH='+sdk.as_posix(),'WASI_CC='+cc.as_posix(),'WASM_OPT='+opt.as_posix(),'WASM_VALIDATE='+validate.as_posix()]
   def run(extra=[]):
    p=subprocess.run([*base,*extra],cwd=root,env=env,capture_output=True,text=True);self.assertEqual(p.returncode,0,p.stdout+p.stderr);return (root/'calls.log').read_text().splitlines()
   first=run(['CFLAGS=-DFIRST=1']);self.assertEqual(first,['cc','cc','opt','validate']);stamp=root/'build/nopy/profiles/compile.profile';before=stamp.stat().st_mtime_ns
   self.assertEqual(run(['CFLAGS=-DFIRST=1']),first);self.assertEqual(stamp.stat().st_mtime_ns,before)
   def update(path,text):time.sleep(0.03);path.write_text(text)
   update(header,'second\n');second=run(['CFLAGS=-DFIRST=1']);self.assertEqual(second.count('cc'),4)
   third=run(['CFLAGS=-DSECOND=1']);self.assertEqual(third.count('cc'),6);self.assertIn('-DSECOND=1',(root/'build/nopy/common/src/probe.o').read_text())
   update(cc,cc.read_text()+'# tool changed\n');fourth=run(['CFLAGS=-DSECOND=1']);self.assertEqual(fourth.count('cc'),8)
   fifth=run(['CFLAGS=-DSECOND=1','LDFLAGS=--new-link-profile']);self.assertEqual(fifth.count('cc'),9)
   update(opt,opt.read_text()+'# optimizer changed\n');sixth=run(['CFLAGS=-DSECOND=1','LDFLAGS=--new-link-profile']);self.assertEqual(sixth.count('cc'),10);self.assertEqual(sixth.count('opt'),6)
   production=root/'build/wasm/xhcc.wasm';production_before=production.read_bytes()
   for budget,memory,arena in [('compact',4194304,1048576),('large',67108864,33554432)]:
    run(['BUDGET='+budget]);artifact=root/f'build/wasm/dev/{budget}/xhcc.wasm';self.assertTrue(artifact.is_file());self.assertIn(f'--max-memory={memory}',artifact.read_text());self.assertEqual(production.read_bytes(),production_before)
    profile=(root/f'build/nopy-{budget}/profiles/compile.profile').read_text();self.assertIn('budget='+budget,profile);self.assertIn(f'-DARK_POOL_SIZE={arena}',profile)
    dry=subprocess.run([*base,'BUDGET='+budget,'-n'],cwd=root,env=env,capture_output=True,text=True);self.assertEqual(dry.returncode,0,dry.stdout+dry.stderr);self.assertIn('Nothing to be done',dry.stdout)
   run(['BUDGET=compact','OUT=build/nopy','CFLAGS=-DSECOND=1','LDFLAGS=--new-link-profile']);self.assertIn('budget=compact',stamp.read_text());self.assertEqual(production.read_bytes(),production_before)
   run(['RUNTIME=nuttx-13.1.1','BUDGET=compact','CFLAGS=-DSECOND=1']);artifact=root/'build/wasm/dev/nuttx-13.1.1/compact/all/xhcc/xhcc.wasm';self.assertTrue(artifact.is_file());self.assertIn('-DXH_NUTTX_13_1_1=1',(root/'build/nopy/nuttx-13.1.1/compact/common/src/probe.o').read_text());self.assertEqual(production.read_bytes(),production_before)
   import json,hashlib
   metadata=json.loads((artifact.parent/'build-config.json').read_text());self.assertEqual(metadata['runtime'],'nuttx-13.1.1');self.assertEqual(metadata['artifact_sha256'],hashlib.sha256(artifact.read_bytes()).hexdigest())
if __name__=='__main__':unittest.main()
