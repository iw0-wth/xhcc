"""Install sibling WASI commands and manifest-managed external data into SD.

Updates replace individual files atomically; installation.json commits last.
Only unchanged stale files named in the previous manifest are removed. User
files and modified stale files are preserved. This is not a multi-file filesystem
transaction: an interruption may require rerunning deployment.
"""
from pathlib import Path, PurePosixPath
import argparse
import hashlib
import json
import os
import re
import tempfile
import importlib.util

ROOT=Path(__file__).resolve().parents[1]
_audit_spec=importlib.util.spec_from_file_location('xhcc_deploy_wasm_audit',ROOT/'tools/wasm_audit.py')
_wasm_audit=importlib.util.module_from_spec(_audit_spec);_audit_spec.loader.exec_module(_wasm_audit)
BUDGET_MAX_MIB=_wasm_audit.BUDGET_MAX_MIB
EXAMPLES={
 'first.c':'int first(void){return 17;}\n',
 'second.c':'int second(void){return 25;}\n',
 'entry.c':'int first(void); int second(void); int entry(void){return first()+second();}\n',
 'memory.ld':'ENTRY(entry)\nMEMORY { FLASH(rx) : ORIGIN = 0x08004000, LENGTH = 128K RAM(rw) : ORIGIN = 0x20002000, LENGTH = 32K }\nSECTIONS { .text : { *(.text*) *(.rodata*) } > FLASH .data : { _sdata = .; *(.data*) _edata = .; } > RAM AT> FLASH .bss (NOLOAD) : { _sbss = .; *(.bss*) *(COMMON) _ebss = .; } > RAM }\n',
 'Makefile.link':'CC ?= arm-none-eabi-gcc\nCFLAGS = -O0 -mcpu=cortex-m3\nOBJECTS = first.o second.o entry.o\nall: firmware.elf\nfirmware.elf: $(OBJECTS)\n\t$(CC) --entry entry --text-address 0x08004000 --data-address 0x20002000 $(OBJECTS) -o $@\n%.o: %.c\n\t$(CC) $(CFLAGS) -c $< -o $@\n',
 'Makefile.rvlink':'CC = riscv32-unknown-elf-gcc\nLD = xhlinker\nOBJECTS = first.rv.o second.rv.o entry.rv.o\nall: firmware.rv.elf\nfirmware.rv.elf: $(OBJECTS)\n\t$(LD) --target riscv32 --entry entry --text-address 0x10000 --data-address 0x20000000 $(OBJECTS) -o $@\n%.rv.o: %.c\n\t$(CC) -O0 -c $< -o $@\n',
 'Makefile':'CC ?= arm-none-eabi-gcc\nCFLAGS ?= -O1 -mcpu=cortex-m3\nOBJECTS = first.o second.o\n.PHONY: all clean\nall: $(OBJECTS)\n%.o: %.c\n\t$(CC) $(CFLAGS) -c $< -o $@\nclean:\n\trm -f $(OBJECTS)\n',
 'Makefile.extended':'MODE ?= arm\nSOURCES = first.c second.c\nOBJECTS := $(addsuffix .o,$(basename $(SOURCES)))\nifeq ($(MODE),rv32)\nCC = riscv32-unknown-elf-gcc\nCFLAGS = -O0\nelse\nCC = arm-none-eabi-gcc\nCFLAGS = -O1 -mcpu=cortex-m3\nendif\n.PHONY: all prepare\nall: $(OBJECTS)\nprepare:\n\tmkdir -p output\n%.o: %.c | prepare\n\t$(CC) $(CFLAGS) -c $< -o $@\n'}

def linked(path):
 return path.is_symlink() or (hasattr(path,'is_junction') and path.is_junction())

def reject_links(path):
 for component in [path,*path.parents]:
  if linked(component):raise ValueError(f'symlink/junction deployment path rejected: {component}')

def relative_name(name):
 if not isinstance(name,str) or not name or '\\' in name or ':' in name or '\x00' in name:
  raise ValueError('invalid managed relative path')
 parts=name.split('/')
 if PurePosixPath(name).is_absolute() or any(p in ('','.','..') or p.rstrip(' .')!=p for p in parts):raise ValueError(f'invalid managed relative path: {name}')
 if name=='installation.json':raise ValueError('manifest cannot manage itself')
 return name

def destination(root,name):
 relative_name(name);path=root.joinpath(*name.split('/'));reject_links(path)
 if not path.resolve().is_relative_to(root):raise ValueError(f'managed path escapes destination: {name}')
 if path.exists() and not path.is_file():raise ValueError(f'managed target is not a regular file: {name}')
 return path

def digest(data):return hashlib.sha256(data).hexdigest()

def read_previous(root):
 path=root/'installation.json';reject_links(path)
 if not path.exists():return {}
 def unique(pairs):
  result={}
  for key,value in pairs:
   if key in result:raise ValueError('duplicate installation manifest key')
   result[key]=value
  return result
 data=json.loads(path.read_text(encoding='utf-8'),object_pairs_hook=unique)
 if not isinstance(data,dict) or not {'layout','files'}<=set(data) or set(data)-{'layout','files','budget','runtime'} or data['layout']!='xhcc.sd.v1' or not isinstance(data['files'],dict):raise ValueError('invalid installation manifest schema')
 previous=data['files'];folded=set()
 for name,entry in previous.items():
  destination(root,name)
  if name.casefold() in folded:raise ValueError('case-colliding managed paths')
  folded.add(name.casefold())
  if not isinstance(entry,dict) or set(entry)!={'bytes','sha256'} or type(entry['bytes']) is not int or entry['bytes']<0 or not isinstance(entry['sha256'],str) or not re.fullmatch('[0-9a-f]{64}',entry['sha256']):raise ValueError('invalid installation file metadata')
 return previous

def source_files(root,build_dir=None,budget='general',runtime='host'):
 if runtime=='nuttx-13.1.1' and build_dir is None:raise ValueError('NuttX runtime requires an explicit isolated --build-dir')
 files={};applications={}
 maximum=BUDGET_MAX_MIB[budget]
 directory=Path(build_dir) if build_dir is not None else root/'build/wasm'
 if not directory.is_absolute():directory=root/directory
 for app in ['xhcc','xhccm','xhccn','xhlinker']:
  path=directory/f'{app}.wasm'
  # tools/build.py --all also emits app-named subdirectories.
  if not path.is_file() and (directory/app/path.name).is_file():path=directory/app/path.name
  if not path.is_file():raise ValueError(f'build {app} first: {path}')
  report=_wasm_audit.audit(path,max_mib=maximum)
  files[path.name]=path.read_bytes()
  if runtime=='nuttx-13.1.1':
   metadata_path=path.parent/'build-config.json'
   if not metadata_path.is_file():raise ValueError(f'NuttX module metadata missing: {metadata_path}')
   metadata=json.loads(metadata_path.read_text(encoding='utf-8'))
   if not isinstance(metadata,dict) or metadata.get('schema')!='xhcc.build-config.v1' or metadata.get('runtime')!=runtime or metadata.get('app')!=app or metadata.get('output_policy')!='no-replace' or metadata.get('artifact_sha256')!=digest(files[path.name]) or '-DXH_NUTTX_13_1_1=1' not in metadata.get('compile_flags',[]):raise ValueError(f'NuttX module runtime/macro/hash metadata mismatch: {path}')
  applications[path.name]={'maximum_bytes':report['memories'][0]['maximum_bytes'],'sha256':digest(files[path.name])}
 for package in sorted((root/'packages').iterdir()):
  if not package.is_dir() or not (package/'package.ini').is_file():continue
  reject_links(package)
  for path in sorted(package.rglob('*')):
   reject_links(path)
   if not path.is_file() or path.suffix.lower() in ('.wasm','.pyc') or '__pycache__' in path.parts:continue
   files['packages/'+path.relative_to(root/'packages').as_posix()]=path.read_bytes()
 for name,text in EXAMPLES.items():files['examples/make-demo/'+name]=text.encode('utf-8')
 if runtime=='nuttx-13.1.1':
  templates=root/'runtime'/runtime
  if not templates.is_dir():raise ValueError(f'NuttX runtime templates missing: {templates}')
  for path in sorted(templates.rglob('*')):
   reject_links(path)
   if path.is_file():files['runtime/'+runtime+'/'+path.relative_to(templates).as_posix()]=path.read_bytes()
  lock=root/'docs/nuttx-13.1.1.lock.json'
  files['runtime/'+runtime+'/runtime-lock.json']=lock.read_bytes()
 return files,{'preset':budget,'max_mib':maximum,'source':'deployment-cli-policy','applications':applications}

def atomic_write(path,data):
 reject_links(path);path.parent.mkdir(parents=True,exist_ok=True);reject_links(path.parent)
 temp=None
 try:
  with tempfile.NamedTemporaryFile(prefix='.xhcc-install-',dir=path.parent,delete=False) as stream:
   temp=Path(stream.name);stream.write(data);stream.flush();os.fsync(stream.fileno())
  reject_links(path);os.replace(temp,path);temp=None
 finally:
  if temp is not None:
   # temp is the exact regular file created by this invocation, in the checked parent.
   reject_links(temp);temp.unlink(missing_ok=True)

def deploy(sd,source_root=ROOT,budget='general',build_dir=None,runtime='host'):
 if runtime not in ('host','nuttx-13.1.1'):raise ValueError(f'unknown runtime: {runtime}')
 if budget not in BUDGET_MAX_MIB:raise ValueError(f'unknown memory budget: {budget}')
 root=Path(os.path.abspath(sd));reject_links(root)
 if root.exists() and not root.is_dir():raise ValueError('SD root is not a directory')
 files,policy=source_files(Path(source_root).resolve(),build_dir,budget,runtime);previous=read_previous(root)
 folded=set()
 # Validate every new and stale target before the first mutation.
 for name in files:
  destination(root,name)
  if name.casefold() in folded:raise ValueError('case-colliding source paths')
  folded.add(name.casefold())
 stale=[];preserved=[]
 for name,entry in previous.items():
  if name in files:continue
  path=destination(root,name)
  if path.is_file():
   data=path.read_bytes()
   if len(data)==entry['bytes'] and digest(data)==entry['sha256']:stale.append(name)
   else:preserved.append(name)
 manifest={name:{'bytes':len(data),'sha256':digest(data)} for name,data in sorted(files.items())}
 root.mkdir(parents=True,exist_ok=True)
 for name,data in files.items():atomic_write(destination(root,name),data)
 for name in stale:
  path=destination(root,name) # resolved absolute target verified immediately before deletion
  data=path.read_bytes();entry=previous[name]
  if len(data)==entry['bytes'] and digest(data)==entry['sha256']:path.unlink()
  else:preserved.append(name)
 runtime_config={'runtime':runtime,'required_environment':{'XHCC_OUTPUT_POLICY':'no-replace'} if runtime=='nuttx-13.1.1' else {},'output_naming':'versioned-exclusive' if runtime=='nuttx-13.1.1' else 'replaceable'}
 atomic_write(root/'installation.json',(json.dumps({'layout':'xhcc.sd.v1','files':manifest,'budget':policy,'runtime':runtime_config},indent=2)+'\n').encode('utf-8'))
 return {'installed':len(manifest),'removed':stale,'preserved_modified':preserved}

def main():
 parser=argparse.ArgumentParser(description=__doc__)
 parser.add_argument('--sd',type=Path,default=ROOT.parent/'sd/xhcc')
 parser.add_argument('--budget',choices=BUDGET_MAX_MIB,default='general',help='trusted maximum memory policy; does not require an exact module size')
 parser.add_argument('--build-dir',type=Path,help='Wasm directory (flat or app subdirectories); default: build/wasm')
 parser.add_argument('--runtime',choices=['host','nuttx-13.1.1'],default='host')
 args=parser.parse_args()
 try:result=deploy(args.sd,budget=args.budget,build_dir=args.build_dir,runtime=args.runtime)
 except (ValueError,OSError,json.JSONDecodeError) as error:parser.exit(1,f'deploy_sd: {error}\n')
 print(f"Installed {result['installed']} managed files into {args.sd}; removed {len(result['removed'])} stale files; preserved {len(result['preserved_modified'])} modified stale files")
if __name__=='__main__':main()
