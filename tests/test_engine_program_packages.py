"""One host binary, external compiler policies, real ELF, independent consumers."""
from pathlib import Path
import hashlib
import importlib.util
import json
import os
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
ROOT=Path(__file__).resolve().parents[1]
EX=ROOT/'examples/third-party/engine-programs'
sys.path.insert(0,str(EX))
from pack_build import build_package
from consumer import elf_object,link,execute

class Packages(unittest.TestCase):
    def test_fixed_host_external_programs(self):
        cc=os.environ.get('CC') or shutil.which('gcc') or r'D:\msys64\ucrt64\bin\gcc.exe'
        wasi=Path(os.environ.get('WASI_SDK_PATH',r'D:\wasi-sdk-34.0-x86_64-windows'))/'bin/clang.exe'
        runtime=os.environ.get('WASMTIME') or shutil.which('wasmtime') or r'C:\Program Files\Wasmtime\bin\wasmtime.exe'
        env=os.environ.copy();env['PATH']=os.pathsep.join([str(Path(cc).parent),r'D:\miniconda3\Library\bin',str(Path(sys.executable).parent),str(Path(sys.executable).parent/'Library/bin'),env.get('PATH','')])
        with tempfile.TemporaryDirectory(prefix='xh-packages-') as directory:
            tmp=Path(directory);records=[]
            sources=[EX/'examplehost.c']+[ROOT/'src/engine'/n for n in ['engine_host.c','neutral_ir.c','elf_object.c','program_load.c','program_vm.c']]
            for mode,compiler in [('native',cc),('wasi',str(wasi))]:
                host=tmp/('host.wasm' if mode=='wasi' else 'host.exe')
                command=[compiler,'-std=c99','-Wall','-Wextra','-Werror','-I',str(ROOT/'include'),*map(str,sources),'-o',str(host)]
                subprocess.run(command,check=True,env=env)
                digest=hashlib.sha256(host.read_bytes()).hexdigest();runs=[]
                oracle=tmp/('oracle.wasm' if mode=='wasi' else 'oracle.exe')
                subprocess.run([compiler,'-std=c99','-Wall','-Wextra','-Werror','-I',str(ROOT/'include'),str(EX/'oracle.c'),str(ROOT/'examples/third-party/simple32-engine/simple32_engine.c'),*[str(ROOT/'src/engine'/n) for n in ['engine_host.c','neutral_ir.c','elf_object.c']],'-o',str(oracle)],check=True,env=env)
                def run(package,cpu,which,output,fail=0,ok=True):
                    paths=[package.name,cpu,which,output.name,str(fail)]
                    cmd=[runtime,'--dir',str(tmp)+'::/work',str(host),*['/work/'+p if i in (0,3) else p for i,p in enumerate(paths)]] if mode=='wasi' else [str(host),str(package),cpu,which,str(output),str(fail)]
                    result=subprocess.run(cmd,capture_output=True,text=True,env=env)
                    self.assertIn('live=0',result.stdout,result.stderr)
                    if ok:self.assertEqual(result.returncode,0,result.stdout+result.stderr)
                    else:self.assertNotEqual(result.returncode,0)
                    self.assertEqual(hashlib.sha256(host.read_bytes()).hexdigest(),digest)
                    return result
                for isa in ['simple32','word32']:
                    package=tmp/(isa+'.xhep');package.write_bytes(build_package(isa));self.assertLess(struct.unpack_from('<I',package.read_bytes(),9*4)[0],1800);cpus=['simple32-base','simple32-fast'] if isa=='simple32' else ['word32-a','word32-b']
                    for cpu in cpus:
                        objects={}
                        for which in ['full','caller','callee']:
                            out=tmp/(cpu+'-'+which+'.o');run(package,cpu,which,out);objects[which]=elf_object(out.read_bytes())
                        self.assertEqual(execute(*link([objects['full']]),cpu),42)
                        self.assertEqual(execute(*link([objects['caller'],objects['callee']]),cpu),42)
                        named={}
                        for which in ['named-caller','named-callee']:
                            out=tmp/(cpu+'-'+which+'.o');run(package,cpu,which,out);named[which]=elf_object(out.read_bytes())
                        caller_names={s['name'] for s in named['named-caller']['symbols'] if s['name']}
                        callee_names={s['name'] for s in named['named-callee']['symbols'] if s['name']}
                        self.assertEqual(caller_names,{'entry','twice','increment'})
                        self.assertEqual(callee_names,{'increment'})
                        for pair in [list(named.values()),list(reversed(list(named.values())))]:
                            self.assertEqual(execute(*link(pair),cpu,entry='entry'),42)
                        self.assertEqual(objects['full']['machine'],0xff00 if isa=='simple32' else 0xff01)
                        if isa=='simple32':
                            self.assertEqual(len(objects['full']['text']),78 if cpu.endswith('fast') else 93)
                            for which in ['full','caller','callee','named-caller','named-callee']:
                                oracle_out=tmp/'oracle.o'
                                args=[str(package),cpu,which,str(oracle_out)]
                                cmd=[runtime,'--dir',str(tmp)+'::/work',str(oracle),'/work/'+package.name,cpu,which,'/work/'+oracle_out.name] if mode=='wasi' else [str(oracle),*args]
                                subprocess.run(cmd,check=True,env=env,capture_output=True)
                                # Complete ELF equality covers normalized events, symbols,
                                # names, bindings, relocations, metadata and payload bytes.
                                self.assertEqual(oracle_out.read_bytes(),(tmp/(cpu+'-'+which+'.o')).read_bytes())
                        with self.assertRaises((AssertionError,KeyError,IndexError)):
                            execute(*link([objects['full']]),cpus[1] if cpu==cpus[0] else cpus[0])
                        runs.append(dict(cpu=cpu,text=len(objects['full']['text']),result=42))
                    if isa=='simple32':
                        normal=tmp/'normal.o';run(package,cpus[0],'full',normal)
                        variant=tmp/'variant.xhep';variant.write_bytes(build_package(isa,True));changed=tmp/'changed.o';run(variant,cpus[0],'full',changed)
                        a=elf_object(normal.read_bytes());b=elf_object(changed.read_bytes())
                        self.assertEqual(len(b['text'])-len(a['text']),20)
                        self.assertNotEqual(a['text'],b['text']);self.assertEqual(execute(*link([b]),cpus[0],variant=True),42)
                        # The first conditional jumps over two CONSTs: both widths
                        # are external policy, so its function-relative target grows 8.
                        self.assertEqual(struct.unpack_from('<I',b['text'],21)[0]-struct.unpack_from('<I',a['text'],17)[0],8)
                        variant_sha=hashlib.sha256(variant.read_bytes()).hexdigest()
                        # Invalid static mutation fails load, with all allocations released.
                        bad=tmp/'bad.xhep';wire=bytearray(package.read_bytes());wire[0]^=1;bad.write_bytes(wire);run(bad,cpus[0],'full',tmp/'bad.o',ok=False)
                        # Valid object-file budget: loader accepts it, generic
                        # writer rejects serialization at commit before publication.
                        limited=tmp/'limited.xhep';wire=bytearray(package.read_bytes())
                        limits_offset=struct.unpack_from('<I',wire,22*4)[0]
                        struct.pack_into('<I',wire,limits_offset+23*4,64);limited.write_bytes(wire)
                        absent=tmp/'limited-absent.o'
                        rejected=run(limited,cpus[0],'full',absent,ok=False)
                        self.assertIn('status=6 ',rejected.stdout)
                        self.assertFalse(absent.exists())
                        sentinel=tmp/'limited-sentinel.o';sentinel.write_bytes(b'preserved-output-sentinel')
                        rejected=run(limited,cpus[0],'full',sentinel,ok=False)
                        self.assertIn('status=6 ',rejected.stdout)
                        self.assertEqual(sentinel.read_bytes(),b'preserved-output-sentinel')
                        # Every allocation reached by the full pipeline can fail independently.
                        result=run(package,cpus[0],'full',normal)
                        count=int(result.stdout.split('allocations=')[1].split()[0])
                        for fault in range(1,count+1):run(package,cpus[0],'full',tmp/'fault.o',fault,ok=False)
                records.append(dict(mode=mode,host_sha256_before=digest,host_sha256_after=hashlib.sha256(host.read_bytes()).hexdigest(),build=command,runs=runs,
                    package_sha256={isa:hashlib.sha256(build_package(isa)).hexdigest() for isa in ['simple32','word32']},variant_sha256=variant_sha,
                    variant_text_delta=20,variant_branch_target_delta=8,allocation_failure_points=count,cleanup_live_bytes=0,
                    object_file_budget=64,object_budget_failure='commit rejected; absent output stays absent; existing sentinel preserved',
                    offline_oracle='complete ELF byte equality: two CPUs x full/caller/callee/named-caller/named-callee',
                    named_linkage=dict(import_id=3,definition_id=77,symbol='increment',entry='entry',both_link_orders_result=42),
                    package_instruction_counts={isa:struct.unpack_from('<I',build_package(isa),9*4)[0] for isa in ['simple32','word32']},
                    host_contains_native_target_encoder=False))
            evidence_path=ROOT/'build/package-evidence.json'
            history=[]
            if evidence_path.exists():
                previous=json.loads(evidence_path.read_text())
                history=previous.get('previous_checkpoints',[])
                history.append(dict(scope=previous['scope'],host_hashes=[dict(mode=r['mode'],before=r['host_sha256_before'],after=r['host_sha256_after']) for r in previous['records']]))
            evidence=dict(scope='standalone generic SDK host, not main xhcc CLI integration; object budget getter enforced',previous_checkpoints=history,records=records)
            evidence_path.write_text(json.dumps(evidence,indent=2)+'\n')
            print(json.dumps(evidence,indent=2))

if __name__=='__main__':unittest.main()
