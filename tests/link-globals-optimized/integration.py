"""Build/run native-only full core for the ordered real object corpus."""
import argparse, hashlib, json, os, pathlib, subprocess, time
from run import ROOT,HERE
p=argparse.ArgumentParser();p.add_argument('--cc',required=True);p.add_argument('--corpus',type=pathlib.Path,required=True);a=p.parse_args()
a.corpus=a.corpus.resolve();line=next(x for x in a.corpus.read_text().splitlines() if x.startswith('links-out-002/firmware.elf:'))
objects=[str(a.corpus.parent/x) for x in line.split(':',1)[1].split()]
sources=['src/link/elf_read.c','src/link/arm_elf_reloc.c','src/link/rv_elf_reloc.c','src/link/ld_script.c','src/backend/rules/relocation.c','src/platform/wasi/flash_fs_host.c']
flags=['-std=c99','-O2','-Wall','-Wextra','-Werror','-DXH_ELF_LINK_MAX_OBJECTS=256','-DXH_ELF_LINK_MAX_SECTIONS=4096','-DXH_ELF_LINK_MAX_SYMBOLS=32768','-DXH_ELF_LINK_MAX_NAMES=1048576','-DXH_ELF_LINK_MAX_MEMORY=4194304','-DXH_ELF_LINK_MAX_OUTPUT=2097152','-I'+str(ROOT/'include')]
compiled=[]
for i,source in enumerate([str(HERE/'integration.c')]+sources):
    out=HERE/f'integration-dep-{i}.o'
    # Existing dense source style in dependencies triggers GCC 15 indentation
    # warnings. The changed core and this harness remain strict -Werror.
    exception=['-Wno-misleading-indentation'] if source in sources else []
    subprocess.run([a.cc,*flags,*exception,'-c',str(ROOT/source),'-o',str(out)],check=True);compiled.append(str(out))
results={}
for label,source in [('original',HERE/'elf_link.original.c'),('optimized',ROOT/'src/link/elf_link.c')]:
    obj=HERE/f'integration-{label}.o';exe=HERE/f'integration-{label}.exe';output=HERE/f'integration-{label}.elf'
    exception=['-Wno-misleading-indentation'] if label=='original' else []
    subprocess.run([a.cc,*flags,*exception,'-c',str(source),'-o',str(obj)],check=True)
    subprocess.run([a.cc,*compiled,str(obj),'-o',str(exe)],check=True)
    begin=time.perf_counter();r=subprocess.run([str(exe),str(output),str(a.corpus.parent/'stm32f405-xhcc.ld'),*objects],capture_output=True,text=True,check=True,cwd=ROOT)
    results[label]={'seconds':time.perf_counter()-begin,'report':r.stdout.strip(),'sha256':hashlib.sha256(output.read_bytes()).hexdigest(),'bytes':output.stat().st_size}
assert results['original']['sha256']==results['optimized']['sha256']
# Independently verify the full real link fits the cited 3 MiB guest heap cap.
env=dict(os.environ,XH_TEST_MAX_MEMORY=str(3*1024*1024))
r=subprocess.run([str(HERE/'integration-optimized.exe'),str(HERE/'integration-3mib.elf'),str(a.corpus.parent/'stm32f405-xhcc.ld'),*objects],capture_output=True,text=True,check=True,cwd=ROOT,env=env)
assert hashlib.sha256((HERE/'integration-3mib.elf').read_bytes()).hexdigest()==results['optimized']['sha256']
results['optimized_3mib']={'report':r.stdout.strip(),'limit':3*1024*1024}
(HERE/'integration-results.json').write_text(json.dumps(results,indent=2)+'\n');print(json.dumps(results,indent=2))
