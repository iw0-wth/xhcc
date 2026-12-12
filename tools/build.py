"""Build the shared multi-target xhcc application and external configuration packs."""
from pathlib import Path
import argparse, os, shutil, subprocess, sys, json, hashlib
from build_cache import ObjectCache, compiler_identity, header_snapshot
ROOT=Path(__file__).resolve().parents[1]
TARGETS={'all':(0,'all'),'arm':(1,'arm'),'riscv32':(2,'riscv32'),'x86':(3,'x86'),'x86_64':(4,'x86_64'),'c':(5,'c')}
if os.name=='nt':
    pd=Path(sys.executable).parent
    os.environ['PATH']=os.pathsep.join([str(pd),str(pd/'Library/bin'),os.environ.get('PATH','')])
p=argparse.ArgumentParser(description=__doc__)
p.add_argument('--sdk',default=os.environ.get('WASI_SDK_PATH',r'D:\wasi-sdk-34.0-x86_64-windows'))
p.add_argument('--cc');p.add_argument('--native',action='store_true');p.add_argument('--verbose',action='store_true')
p.add_argument('--target',choices=TARGETS,default='all');p.add_argument('--all',action='store_true')
p.add_argument('--budget',choices=['general','compact','large'],default='general')
p.add_argument('--runtime',choices=['host','nuttx-13.1.1'],default='host')
p.add_argument('--memory-mib',type=int,default=None)
p.add_argument('--arena-kib',type=int,default=None)
p.add_argument('--asm-kib',type=int,default=None)
p.add_argument('--code-kib',type=int,default=None)
p.add_argument('--profile',choices=['default','expanded'],default='default')
p.add_argument('--linker-profile',choices=['auto','default','project','general'],default='auto')
p.add_argument('--print-artifacts',action='store_true',help='print planned artifact paths as JSON without building')
p.add_argument('--app',choices=['xhcc','xhccm','xhccn','xhlinker','both','all-apps'],default='all-apps')
p.add_argument('--no-cache',action='store_true',help='compile every translation unit without object-cache reuse')
p.add_argument('--cache-dir',type=Path,default=ROOT/'build/object-cache')
p.add_argument('--wasm-validate',default=os.environ.get('WASM_VALIDATE') or shutil.which('wasm-validate') or (r'D:\wabt-1.0.42\bin\wasm-validate.exe' if os.name=='nt' else 'wasm-validate'))
p.add_argument('--wasm-opt',default=os.environ.get('WASM_OPT') or shutil.which('wasm-opt') or (r'D:\binaryen-version_133\bin\wasm-opt.exe' if os.name=='nt' else 'wasm-opt'))
a=p.parse_args()
runtime_defines=['-DXH_NUTTX_13_1_1=1'] if a.runtime=='nuttx-13.1.1' else []
runtime_policy={'runtime':a.runtime,'output_policy':'no-replace' if runtime_defines else 'atomic-replace','output_naming':'versioned-exclusive' if runtime_defines else 'replaceable','selected_policy':'no-replace' if runtime_defines else 'atomic-replace','budget_selection':'explicit' if any(arg=='--budget' or arg.startswith('--budget=') for arg in sys.argv[1:]) else 'default:general','runtime_compile_defines':runtime_defines}
if runtime_defines:
    lock_path=ROOT/'docs/nuttx-13.1.1.lock.json'
    if not lock_path.is_file():p.error(f'NuttX runtime requires offline freeze lock: {lock_path}')
    runtime_policy['freeze']=json.loads(lock_path.read_text(encoding='utf-8'))
budget_presets={'compact':{'memory_mib':4,'arena_kib':1024,'asm_kib':128,'code_kib':32},'general':{'memory_mib':32,'arena_kib':16384,'asm_kib':2048,'code_kib':1024},'large':{'memory_mib':64,'arena_kib':32768,'asm_kib':4096,'code_kib':2048}}
make_memory_bytes={'compact':65536,'general':2097152,'large':4194304}[a.budget]
preset=budget_presets[a.budget]
budget_sources={key:('explicit' if getattr(a,key) is not None else 'preset:'+a.budget) for key in preset}
for key,value in preset.items():
    if getattr(a,key) is None:setattr(a,key,value)
requested_linker_profile=a.linker_profile
a.linker_profile=('default' if a.budget=='compact' else 'general') if a.linker_profile=='auto' else a.linker_profile
if a.arena_kib<1 or a.arena_kib>1024*1024:p.error('--arena-kib must be 1..1048576')
if a.asm_kib<1 or a.asm_kib>1024*1024:p.error('--asm-kib must be 1..1048576')
if a.code_kib<1 or a.code_kib>1024*1024:p.error('--code-kib must be 1..1048576')
if a.memory_mib<1 or a.memory_mib>4096:p.error('--memory-mib must be 1..4096')
if not a.native and (a.arena_kib+a.asm_kib+a.code_kib)*1024>=a.memory_mib*1024*1024:p.error('arena plus assembly and machine-code buffers must be smaller than declared linear memory; other static buffers and actual headroom still require linking and runtime checks')
linker_defaults={'objects':32,'sections':512,'symbols':8192,'names_bytes':131072,'heap_bytes':524288,'output_bytes':524288}
linker_project={'objects':256,'sections':2048,'symbols':32768,'names_bytes':1048576,'heap_bytes':4194304,'output_bytes':2097152}
linker_general={'objects':256,'sections':4096,'symbols':65536,'names_bytes':2097152,'heap_bytes':12582912,'output_bytes':4194304}
linker_limits={'default':linker_defaults,'project':linker_project,'general':linker_general}[a.linker_profile]
linker_defines=[] if a.linker_profile=='default' else [f'-DXH_ELF_LINK_MAX_{key}={value}' for key,value in [('OBJECTS',linker_limits['objects']),('SECTIONS',linker_limits['sections']),('SYMBOLS',linker_limits['symbols']),('NAMES',linker_limits['names_bytes']),('MEMORY',linker_limits['heap_bytes']),('OUTPUT',linker_limits['output_bytes'])]]
expanded=a.profile=='expanded' or any(getattr(a,key)!=value for key,value in preset.items()) or a.linker_profile!=('default' if a.budget=='compact' else 'general')
profile='expanded' if expanded else 'default'
selected_targets=list(TARGETS) if a.all else [a.target]
selected_apps=['xhcc','xhccm','xhccn','xhlinker'] if a.app=='all-apps' else ['xhcc','xhccm'] if a.app=='both' else [a.app]
def artifact_dir(target,app):
    base=ROOT/'build'/('native' if a.native else 'wasm')/'dev'
    if a.runtime!='host':
        base=base/a.runtime/a.budget
        if expanded:base=base/'expanded'
        return base/target/app
    if expanded:return base/'expanded'/target/app
    if a.budget!='general':return base/a.budget/target/app
    base=base/target
    return base/app if app!='xhcc' else base
def artifact_path(target,app):
    return artifact_dir(target,app)/(app+'.exe' if a.native and os.name=='nt' else app if a.native else app+'.wasm')
if a.print_artifacts:
    print(json.dumps({'schema':'xhcc.build-plan.v1',**runtime_policy,'profile':profile,'budget_preset':a.budget,'make_memory_bytes':make_memory_bytes,'budget_sources':budget_sources,'linker_profile_requested':requested_linker_profile,'linker_profile':a.linker_profile,'linker_limits':linker_limits,'linker_compile_defines':linker_defines,'arena_bytes':a.arena_kib*1024,'asm_bytes':a.asm_kib*1024,'code_bytes':a.code_kib*1024,'memory_bytes':a.memory_mib*1024*1024,'publish_production':a.runtime=='host' and a.budget=='general' and not expanded and not a.native,'artifacts':[{'target':t,'app':app,'path':str(artifact_path(t,app)),'metadata':str(artifact_dir(t,app)/'build-config.json')} for t in selected_targets for app in selected_apps]},indent=2));raise SystemExit(0)
cc=a.cc or str(Path(a.sdk)/'bin'/('clang.exe' if os.name=='nt' else 'clang'))
object_cache=ObjectCache(a.cache_dir,compiler_identity(cc),header_snapshot(ROOT,a.sdk),enabled=not a.no_cache)
def run(cmd):
    if a.verbose:print(' '.join(cmd),flush=True)
    r=subprocess.run(cmd)
    if r.returncode:raise SystemExit(r.returncode)
def build(target,app):
    num,package=TARGETS[target]
    out=artifact_dir(target,app)
    out.mkdir(parents=True,exist_ok=True)
    sources=[]
    for source in sorted((ROOT/'src').rglob('*.c')):
        rel=source.relative_to(ROOT/'src').as_posix()
        if app=='xhlinker':
            if rel not in ('link/main.c','link/linker_cli.c','link/link_target.c','link/elf_link.c','link/elf_read.c','link/arm_elf_reloc.c','link/rv_elf_reloc.c','link/ld_script.c','backend/rules/relocation.c','platform/wasi/flash_fs_host.c'):continue
        elif rel=='link/main.c':continue
        if app=='xhccn' and rel.startswith('link/'):continue
        if rel.startswith('stages/'):continue
        if rel.startswith('make/') and app!='xhccm' and rel!='make/sha256.c':continue
        if rel.startswith('backend/riscv32/') and target not in ('all','riscv32'):continue
        if rel.startswith('backend/x86_64/') and target not in ('all','x86','x86_64'):continue
        if rel.startswith('backend/c/') and target not in ('all','c'):continue
        sources.append(source)
    if app!='xhlinker':sources+=sorted((ROOT/'object').glob('*.c'))
    flags=['-std=c99','-Oz','-g0','-ffunction-sections','-fdata-sections','-include',str(ROOT/'include/xh_small.h'),'-I'+str(ROOT/'include'),'-I'+str(ROOT/'object'),f'-DXH_TARGET={num}',f'-DXH_MODULE_TARGET="{target}"','-Wno-unused-value','-Wno-incompatible-pointer-types']
    flags += [f'-DXH_BUILD_BUDGET_CLASS={dict(compact=0,general=1,large=2)[a.budget]}',f'-DXH_BUILD_MEMORY_BYTES={a.memory_mib*1024*1024}']
    flags+=[f'-DARK_POOL_SIZE={a.arena_kib*1024}']
    flags+=[f'-DARK_ASM_BUF_SIZE={a.asm_kib*1024}']
    flags+=[f'-DARK_CODE_BUF_SIZE={a.code_kib*1024}']
    if app=='xhccm':flags+=[f'-DXH_MAKE_MEMORY={make_memory_bytes}']
    flags+=linker_defines+runtime_defines
    if not a.native:flags+=['--target=wasm32-wasip1','-mno-bulk-memory','-mno-sign-ext','-mno-nontrapping-fptoint','-mno-simd128','-mno-atomics']
    objects=[]
    for source in sources:
        obj=out/(source.relative_to(ROOT).as_posix().replace('/','_')+'.o')
        unit_flags=[*flags]
        if app=='xhccm' and source==ROOT/'src/driver.c':unit_flags+=['-DXH_DRIVER_NO_MAIN=1']
        if app=='xhccn' and source.relative_to(ROOT).as_posix() in ('src/driver.c','src/core/compiler.c','src/ir/ipo.c'):unit_flags+=['-DXH_WITH_LINKER=0']
        object_cache.compile(source,unit_flags,obj,run);objects.append(str(obj))
    output=artifact_path(target,app)
    link=[cc,*objects,'-o',str(output)]
    if not a.native:
        budget=a.memory_mib*1024*1024
        link+=['--target=wasm32-wasip1','-Wl,--gc-sections','-Wl,-z,stack-size=131072',f'-Wl,--initial-memory={budget}',f'-Wl,--max-memory={budget}','-Wl,-Map='+str(out/'xhcc.map')]
    run(link)
    if not a.native:
        lowered=out/'xhcc.lowered.wasm'
        run([a.wasm_opt,str(output),'-Oz','--signext-lowering','--llvm-nontrapping-fptoint-lowering','--llvm-memory-copy-fill-lowering','--disable-reference-types','--disable-multivalue','--disable-extended-const','--disable-bulk-memory','--disable-bulk-memory-opt','--disable-sign-ext','--disable-nontrapping-float-to-int','-o',str(lowered)])
        run([a.wasm_validate,'--disable-bulk-memory','--disable-reference-types','--disable-multi-value','--disable-sign-extension','--disable-saturating-float-to-int','--disable-simd','--disable-extended-const','--disable-tail-call','--disable-memory64','--disable-multi-memory',str(lowered)])
        shutil.copy2(output,out/'xhcc.sdk.wasm');os.replace(lowered,output)
        if a.runtime=='host' and target=='all' and a.budget=='general' and not expanded:
            production=ROOT/'build/wasm'/(app+'.wasm')
            production.parent.mkdir(parents=True,exist_ok=True)
            shutil.copy2(output,production)
    metadata={'schema':'xhcc.build-config.v1',**runtime_policy,'profile':profile,'budget_preset':a.budget,'make_memory_bytes':make_memory_bytes,'budget_sources':budget_sources,'linker_profile_requested':requested_linker_profile,'linker_profile':a.linker_profile,'linker_limits':linker_limits,'linker_compile_defines':linker_defines,'target':target,'app':app,'arena_bytes':a.arena_kib*1024,'asm_bytes':a.asm_kib*1024,'code_bytes':a.code_kib*1024,'memory_bytes':a.memory_mib*1024*1024,'stack_bytes':131072,'compiler':object_cache.identity,'compile_flags':flags,'link_command':link,'artifact':str(output),'artifact_sha256':hashlib.sha256(output.read_bytes()).hexdigest(),'artifact_bytes':output.stat().st_size,'map':str(out/'xhcc.map'),'published_production':a.runtime=='host' and target=='all' and a.budget=='general' and not expanded and not a.native,'measurement_note':'Configured bounds only; runtime arena/heap peaks and full RSS are not inferred.'}
    (out/'build-config.json').write_text(json.dumps(metadata,indent=2)+'\n',encoding='utf-8')
    print(f'{app}/{target}: {output} ({output.stat().st_size} bytes)',flush=True)
for target in selected_targets:
    apps=selected_apps
    for app in apps:build(target,app)
print(f'Object cache: {object_cache.hits} hits, {object_cache.misses} compilations',flush=True)
