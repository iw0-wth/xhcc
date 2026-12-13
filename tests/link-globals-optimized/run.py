"""Native differential test of the frozen and current actual linker C implementations.
No firmware build or device access. Run with Python and --cc pointing at native GCC.
"""
import argparse, hashlib, json, pathlib, random, re, struct, subprocess, time, zlib
ROOT = pathlib.Path(__file__).resolve().parents[2]
HERE = pathlib.Path(__file__).resolve().parent
WRAPPER = r'''
static unsigned long long comparisons,lookups;
static int counted_strcmp(const char *a,const char *b){comparisons++;return strcmp(a,b);}
#define strcmp counted_strcmp
SOURCE
#undef strcmp
#include <time.h>
int main(int argc,char **argv){
    Link l;FILE *f;unsigned n,k,j;char err[256]={0};clock_t t;int rc;size_t before;
    if(argc!=4)return 2;
    { Link probe;Sym syms[3];Obj *owner=NULL;
      memset(&probe,0,sizeof(probe));probe.objects=5;
      probe.obj[1].base=0;probe.obj[1].ny=2;probe.obj[1].sym=syms;
      probe.obj[2].base=2;probe.obj[3].base=4;probe.obj[3].ny=1;probe.obj[3].sym=syms+2;probe.obj[4].base=5;
      if(symbol(&probe,0,&owner)!=syms || owner!=&probe.obj[1] ||
         symbol(&probe,1,NULL)!=syms+1 || symbol(&probe,2,NULL) || symbol(&probe,3,NULL) ||
         symbol(&probe,4,&owner)!=syms+2 || owner!=&probe.obj[3] || symbol(&probe,5,NULL))return 11;
    }
    memset(&l,0,sizeof(l));l.limit=(size_t)strtoull(argv[3],NULL,10);l.err=err;l.errcap=sizeof(err);
    f=fopen(argv[1],"rb");if(!f)return 3;
    if(fread(&n,4,1,f)!=1 || n>XH_ELF_LINK_MAX_OBJECTS)return 4;
    for(k=0;k<n;k++){
        Obj *o=&l.obj[k];unsigned names;
        if(fread(&o->ny,4,1,f)!=1 || fread(&names,4,1,f)!=1)return 5;
        o->base=l.total_symbols;o->names=(char *)malloc(names?names:1);o->sym=(Sym *)calloc(o->ny?o->ny:1,sizeof(Sym));
        if(fread(o->names,1,names,f)!=names)return 6;
        for(j=0;j<o->ny;j++){
            uint32_t v[8];Sym *s=&o->sym[j];if(fread(v,4,8,f)!=8)return 7;
            s->name=v[0];s->value=v[1];s->size=v[2];s->resolved=v[3];s->winner=(int32_t)v[4];s->shndx=(uint16_t)v[5];s->bind=(uint8_t)v[6];s->type=(uint8_t)v[7];
        }
        l.total_symbols+=o->ny;l.objects++;
    }
    fclose(f);
    for(k=0;k<l.total_symbols;k++)if(!symbol(&l,k,NULL))return 9;
    if(symbol(&l,l.total_symbols,NULL) || symbol(&l,UINT32_MAX,NULL))return 10;
    before=l.used;comparisons=lookups=0;t=clock();rc=globals(&l);t=clock()-t;
    f=fopen(argv[2],"wb");if(!f)return 8;
    fwrite(&rc,sizeof(rc),1,f);fwrite(err,1,sizeof(err),f);
    for(k=0;k<n;k++)for(j=0;j<l.obj[k].ny;j++)fwrite(&l.obj[k].sym[j],sizeof(Sym),1,f);
    fclose(f);
    printf("{\"rc\":%d,\"symbols\":%u,\"seconds\":%.6f,\"comparisons\":%llu,\"lookups\":%llu,\"peak\":%llu,\"leaked\":%llu}\n",rc,l.total_symbols,(double)t/CLOCKS_PER_SEC,comparisons,lookups,(unsigned long long)l.peak,(unsigned long long)(l.used-before));
    return 0;
}
'''
def compile_one(cc, label, source):
    text = source.read_text(encoding='utf-8')
    # Compile the complete translation unit first; Windows PE linkers retain
    # public entry points even with gc-sections, so the runnable harness then
    # includes verbatim types and only the tested static function regions.
    warning_exception=['-Wno-error=misleading-indentation'] if label=='original' else []
    subprocess.run([cc, '-std=c99', '-O2', '-Wall', '-Wextra', '-Werror', *warning_exception, '-I'+str(ROOT/'include'), '-c', str(source), '-o', str(HERE/(label+'.o'))], check=True)
    prefix=text[:text.index('static int plus(')]
    lookup_start=text.index('static Obj *owner_for_symbol(') if 'static Obj *owner_for_symbol(' in text else text.index('static Sym *symbol(')
    lookup=text[lookup_start:text.index('static int scan(')]
    glob_start=text.index('static int global_index_less(') if 'static int global_index_less(' in text else text.index('static int globals(')
    text=prefix+lookup+text[glob_start:text.index('static int resolve(')]
    text=re.sub(r'static const Target (?:arm|rv)_target=.*?;\n','',text)
    if label=='original':text=text[:text.index('static void *take(')]+text[text.index('static Sym *symbol('):]
    text = text.replace('static Sym *symbol(Link *l,unsigned index,Obj **owner) {', 'static Sym *symbol(Link *l,unsigned index,Obj **owner) { lookups++;')
    # Include std headers before the strcmp macro, then the actual translation unit.
    generated = '#include <string.h>\n#include <stdio.h>\n#include <stdlib.h>\n' + WRAPPER.replace('SOURCE', text)
    p = HERE / (label + '.generated.c'); p.write_text(generated, encoding='utf-8')
    exe = HERE / (label + '.exe')
    subprocess.run([cc, '-std=c99', '-O2', '-Wall', '-Wextra', '-Werror', '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-DXH_ELF_LINK_MAX_OBJECTS=256', '-DXH_ELF_LINK_MAX_SYMBOLS=65536', '-I'+str(ROOT/'include'), str(p), '-o', str(exe)], check=True)
    return exe

def symbol(name, bind=1, shndx=1, value=4, size=1, resolved=0, winner=-1):
    return (name, value, size, resolved, winner & 0xffffffff, shndx, bind, 0)

def write_case(objects, dest):
    out = bytearray(struct.pack('<I', len(objects)))
    for syms in objects:
        names=bytearray(); records=[]
        for s in syms:
            offset=len(names);names += s[0].encode()+b'\0';records.append((offset,)+s[1:])
        out += struct.pack('<II',len(syms),len(names))+names
        for record in records: out += struct.pack('<8I',*record)
    dest.write_bytes(out)

def elf_objects(makefile):
    line=next(x for x in makefile.read_text().splitlines() if x.startswith('links-out-002/firmware.elf:'))
    paths=[makefile.parent/x for x in line.split(':',1)[1].split()]
    objects=[]; crc=0; total=0; manifest=[]
    for path in paths:
        b=path.read_bytes();crc=zlib.crc32(b,crc);total+=len(b)
        manifest.append({'path':path.relative_to(makefile.parent).as_posix(),'bytes':len(b),'sha256':hashlib.sha256(b).hexdigest()})
        shoff=struct.unpack_from('<I',b,32)[0]; ents,num=struct.unpack_from('<HH',b,46)
        sh=[struct.unpack_from('<10I',b,shoff+i*ents) for i in range(num)]
        tab=next((s for s in sh if s[1]==2),None); syms=[]
        if tab:
            strings=sh[tab[6]]; names=b[strings[4]:strings[4]+strings[5]]
            for off in range(tab[4],tab[4]+tab[5],16):
                name,value,size,info,other,ndx=struct.unpack_from('<IIIBBH',b,off)
                end=names.index(0,name); syms.append((names[name:end].decode(),value,size,0,0xffffffff,ndx,info>>4,info&15))
        objects.append(syms)
    (HERE/'corpus-manifest.json').write_text(json.dumps(manifest,indent=2)+'\n')
    return objects,{'objects':len(paths),'bytes':total,'ordered_crc32':f'{crc:08x}'}

def main():
    p=argparse.ArgumentParser();p.add_argument('--cc',required=True);p.add_argument('--corpus',type=pathlib.Path);p.add_argument('--fuzz',type=int,default=1000);a=p.parse_args()
    exes=[compile_one(a.cc,'original',HERE/'elf_link.original.c'),compile_one(a.cc,'optimized',ROOT/'src/link/elf_link.c')]
    summary={'oracle_sha256':hashlib.sha256((HERE/'elf_link.original.c').read_bytes()).hexdigest(),'cases':0,'results':{}}
    def check(label,objects,benchmark=False):
        inp=HERE/'case.bin';write_case(objects,inp);stats=[];outputs=[]
        n=sum(map(len,objects))
        for tag,exe in zip(('original','optimized'),exes):
            out=HERE/(tag+'.state');r=subprocess.run([str(exe),str(inp),str(out),str(max(4*n,1))],check=True,capture_output=True,text=True)
            stats.append(json.loads(r.stdout));outputs.append(out.read_bytes())
        if outputs[0]!=outputs[1]:raise AssertionError(f'state mismatch: {label}')
        if stats[1]['leaked'] or stats[1]['peak']!=(4*n if n else 0):raise AssertionError(f'budget {label}')
        summary['cases']+=1
        if benchmark:
            assert stats[1]['comparisons'] <= 2*n*n.bit_length()+2*n
            assert stats[1]['lookups'] <= 4*n*n.bit_length()+12*n
            summary['results'][label]=stats
    cases=[[],[[]],[[],[symbol('x')],[]],[[symbol('z'),symbol('a'),symbol('z'),symbol('a')]],
           [[symbol('z',shndx=0xfff2,value=8,size=2),symbol('a'),symbol('z',shndx=0xfff2,value=16,size=9),symbol('a')]],
           [[symbol('z',bind=0,shndx=0xfff2,value=3),symbol('z',bind=2),symbol('z',bind=2)]],
           [[symbol('',shndx=0xfff2,value=3),symbol('x',shndx=0),symbol('x',bind=2)]],
           [[symbol('z'),symbol('a',shndx=0xfff2,value=3),symbol('z')]],
           [[symbol('z',shndx=0xfff2,value=3),symbol('z'),symbol('z')]],
           [[symbol('z'),symbol('z'),symbol('z',shndx=0xfff2,value=3)]],
           [[symbol('x',bind=2),symbol('x',bind=2),symbol('u',shndx=0),symbol('u',shndx=0)]]]
    for i,c in enumerate(cases):check(f'edge-{i}',c)
    rng=random.Random(0x4e414d45)
    for i in range(a.fuzz):
        objs=[[] for _ in range(rng.randrange(1,15))]
        for j in range(rng.randrange(0,180)):
            objs[rng.randrange(len(objs))].append(symbol(rng.choice(['','a','b','z','omega',str(j)]),rng.randrange(3),rng.choice([0,1,0xfff2]),rng.choice([0,1,2,3,4,65536,65537]),rng.randrange(100),rng.randrange(100)))
        check(f'fuzz-{i}',objs)
    for i in range(500):
        objs=[[] for _ in range(rng.randrange(1,15))]
        for j in range(rng.randrange(0,180)):
            objs[rng.randrange(len(objs))].append(symbol(rng.choice(['','a','b','z','omega',str(j)]),rng.choice([0,2]),rng.choice([0,1,0xfff2]),rng.choice([1,2,4,8,65536]),rng.randrange(100),rng.randrange(100)))
        check(f'success-fuzz-{i}',objs)
    for label,names in [('sorted',[f'n{i:06}' for i in range(12000)]),('reverse',[f'n{i:06}' for i in range(11999,-1,-1)]),('all-equal',['x']*12000)]:
        check(label,[[symbol(name,bind=2) for name in names]],True)
    if a.corpus:
        objs,meta=elf_objects(a.corpus);summary['corpus']=meta;check('corpus',objs,True)
        # Exact allocation boundary, including failure with no mutation and no leak.
        inp=HERE/'case.bin';write_case(objs,inp);n=sum(map(len,objs))
        r=subprocess.run([str(exes[1]),str(inp),str(HERE/'budget.state'),str(4*n-1)],check=True,capture_output=True,text=True)
        stat=json.loads(r.stdout);state=(HERE/'budget.state').read_bytes()
        assert stat['rc']==-1 and stat['peak']==0 and stat['leaked']==0 and b'ELF link memory budget exceeded' in state
        expected=bytearray()
        for obj in objs:
            offset=0
            for s in obj:
                expected += struct.pack('<IIIIiHBBB3x',offset,s[1],s[2],s[3],-1,s[5],s[6],s[7],0)
                offset += len(s[0].encode())+1
        assert state[260:]==expected, 'allocation failure mutated symbol state'
        summary['budget_below']=stat
        assert summary['results']['corpus'][1]['rc']==0, 'adjacent exact budget must succeed'
    (HERE/'results.json').write_text(json.dumps(summary,indent=2)+'\n')
    print(json.dumps(summary,indent=2))
if __name__=='__main__':main()
