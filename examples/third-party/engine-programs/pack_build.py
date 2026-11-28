"""Offline external target compiler construction, using the shared wire assembler.

Only this package knows emitted ISA opcodes, widths and ABI representations.
The VM sees ordinary neutral queries, integer operations, private storage and buffers.
"""
from pathlib import Path
import struct
import sys
ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / 'tools'))
from engine_program_asm import ProgramBuilder

class R(int):
    """A VM register operand (ordinary integers mean immediate constants)."""

def build_package(isa='simple32', variant=False):
    word = isa == 'word32'
    cpus = ['word32-a', 'word32-b'] if word else ['simple32-base', 'simple32-fast']
    tables = []
    for cpu in range(2):
        widths = [0,8 if word else (5 if cpu else (12 if variant else 8)),8 if word else 2,8 if word else 2,8 if word else 1,8 if word else 1,8 if word else 5,8 if word else 5,8 if word else 5,8 if word else 1]
        # Neutral opcode IDs: CONST,GET,SET,BINARY,DROP,BRANCH,BRANCH_IF,CALL,RETURN.
        ops = [0,0x1100+cpu if word else (0x12 if variant and not cpu else (0x11 if cpu else 0x10)),0x2200+cpu if word else 0x20,0x2300+cpu if word else 0x21,0,0x3000+cpu if word else 0x40,0x4000+cpu if word else 0x50,0x4100+cpu if word else 0x51,0x5000+cpu if word else 0x60,0x6000+cpu if word else 0x70]
        binary = [0,0x7100+cpu if word else 0x30,0x7200+cpu if word else 0x31,0x7300+cpu if word else 0x32,0x7400+cpu if word else 0x33,0x7500+cpu if word else 0x34,0x7600+cpu if word else 0x35]
        tables.append(struct.pack('<30I', *(widths+ops+binary+[4 if word or not cpu else 1,16 if word else 4,0x57333200+cpu if word else 0xa3])))
    ro = b''.join(tables) + b'.textf_'
    p = ProgramBuilder(engine_id=0x573332 if word else 0x533332,name='external-'+isa,
        cpus=[dict(name=n,features=i,ro_offset=i*120,ro_length=120) for i,n in enumerate(cpus)],
        model=(8,4,32,4,1,8),format_kind=1,machine=0xff01 if word else 0xff00,
        abi_id=2 if word else 1,relocations=[(1,1,4)],rodata=ro)
    # Memory: global state, function directory, per-instruction offsets, block
    # offsets, relocation records, event scratch, and decimal symbol-name scratch.
    # Every module fact used by finalize is copied during a function callback.
    uid = 0
    def e(op,a=0,b=0,imm=0): p.emit(op,int(a),int(b),imm)
    def li(r,v): e('MOV',r,v,0) if isinstance(v,R) else e('LI',r,0,v & 0xffffffff)
    def alu(op,d,a,b):
        li(6,a);li(7,b);e(op,d,6|(7<<16))
    def load(d,addr,ro=False,width=2):
        li(15,addr);e('LOAD',d,15|((width+(3 if ro else 0))<<16))
    def store(addr,v,width=2):
        li(15,addr)
        if isinstance(v,R): e('STORE',v,15|(width<<16))
        else: li(7,v);e('STORE',7,15|(width<<16))
    def pack(op,sub,values):
        # Snapshot values in scratch before clearing the eight argument slots.
        for j,v in enumerate(values): store(6000+j*4,v)
        for j in range(8): li(j,0)
        for j in range(len(values)): load(j+1,6000+j*4)
        e(op,0,0,sub)
    def query(prop,d=R(14),fn=R(8),item=0):
        pack('IRGET',prop,[fn,item]);li(d,R(0));return d
    def cfg(prop,d): e('CONFIGGET',d,0,prop)
    def label(s): p.label(s)
    def fresh(s):
        nonlocal uid
        uid+=1;return s+str(uid)
    def jump(s): e('JMP',imm=s)
    def cond(a,cmp,b,target,yes=True):
        li(6,a);li(7,b);e('CMP',5,6|(7<<16),cmp);e('JCC',5,1 if yes else 0,target)
    def success(): store(52,R(10));li(0,0);e('RET')
    def counter(at): load(14,at);alu('ADD',14,R(14),1);store(at,R(14))
    def table(d,base,index):
        alu('MUL',14,index,4);alu('ADD',14,R(14),R(13));alu('ADD',14,R(14),base);load(d,R(14),True)
    def put(value,width=0):
        pack('BUF',3+width,[R(12),R(10),value]);alu('ADD',10,R(10),1<<width)
    def record_event(kind,values):
        for j,v in enumerate(values): store(5000+j*4,v)
        pack('EVENT',kind,[5000,len(values)*4])
    def directory(d,fn,field):
        alu('MUL',d,fn,24);alu('ADD',d,R(d),128+field)
    def repeat_loop(count,body):
        store(124,count);start=fresh('loop');end=fresh('end');li(9,0);label(start);load(14,124);cond(R(9),2,R(14),end,False);body();alu('ADD',9,R(9),1);jump(start);label(end)
    # r8 function, r9 instruction/local index, r10 output cursor,
    # r11 computed end, r12 buffer, r13 selected CPU table.
    p.proc('open');pack('BUF',0,[16384]);store(0,R(0));success()
    p.proc('function');store(76,R(0));li(8,R(0));load(12,0);cfg(3,13)
    load(10,4);store(80,R(10));query(21,14);store(84,R(14));query(20,14);store(88,R(14))
    # Copy module names / symbols / import metadata without retaining IR pointers.
    store(92,R(8));load(14,28);metadata_done=fresh('metadatacopied');cond(R(14),1,0,metadata_done)
    pack('IRGET',5,[]);store(8,R(0));li(8,0)
    md=fresh('metadata');mdend=fresh('metadataend');label(md);load(14,8);cond(R(8),2,R(14),mdend,False)
    for prop,field in [(16,0),(17,4)]:
        query(prop,11);directory(14,R(8),field);store(R(14),R(11))
    # Directory fields +16/+20 hold an explicit byte range in private memory.
    # Names occupy [8192,9216), away from pass offsets, relocs and scratch.
    query(58,11);directory(14,R(8),20);store(R(14),R(11));store(32,R(11))
    alu('MUL',11,R(8),64);alu('ADD',11,R(11),8192);store(36,R(11));directory(14,R(8),16);store(R(14),R(11))
    li(9,0);nl=fresh('namebytes');ne=fresh('nameend');label(nl);load(14,32);cond(R(9),2,R(14),ne,False)
    query(59,11,R(8),R(9));load(14,36);alu('ADD',14,R(14),R(9));store(R(14),R(11),0);alu('ADD',9,R(9),1);jump(nl);label(ne)
    alu('ADD',8,R(8),1);jump(md);label(mdend);store(28,1);label(metadata_done);load(8,92)
    # First pass computes offsets from the externally supplied CPU width table.
    load(11,88);alu('MUL',11,R(11),4 if word else 1)
    alu('ADD',11,R(11),16 if word else 4);alu('ADD',11,R(11),R(10))
    def first():
        alu('MUL',14,R(9),4);alu('ADD',14,R(14),1024);store(R(14),R(11));query(48,14,R(8),R(9));table(14,0,R(14));alu('ADD',11,R(11),R(14))
    load(14,84);store(96,R(14));repeat_loop(R(14),first)
    directory(14,R(8),8);load(10,80);store(R(14),R(10));directory(14,R(8),12);alu('SUB',6,R(11),R(10));store(R(14),R(6));store(4,R(11))
    pack('BUF',1,[R(12),R(11)])
    # Resolve block IDs to instruction byte offsets.
    query(22,11);store(100,R(11));li(9,0);bl=fresh('blocks');be=fresh('blocksend');label(bl);load(14,100);cond(R(9),2,R(14),be,False)
    query(41,11,R(8),R(9));alu('MUL',14,R(11),4);alu('ADD',14,R(14),1024);load(11,R(14));alu('MUL',14,R(9),4);alu('ADD',14,R(14),2048);store(R(14),R(11));alu('ADD',9,R(9),1);jump(bl);label(be)
    e('CALL',imm='prologue');load(10,52);li(9,0);loop=fresh('encode');end=fresh('encoded');label(loop);load(14,84);cond(R(9),2,R(14),end,False)
    for prop,addr in [(48,60),(49,64),(50,68)]: query(prop,14,R(8),R(9));store(addr,R(14))
    load(14,60);table(11,40,R(14));load(14,60);table(14,0,R(14));store(72,R(14))
    targets={i:fresh('op') for i in range(1,10)}
    for op,t in targets.items(): load(14,60);cond(R(14),0,op,t)
    e('TRAP',imm=101)
    done=fresh('opdone')
    for op,t in targets.items():
        label(t)
        if op==8: e('CALL',imm='call_lowering');load(10,52)
        elif op==9: e('CALL',imm='return_lowering');load(10,52)
        elif op==4:
            load(14,68);table(11,80,R(14));load(14,68);signed=fresh('signed');bn=fresh('binary')
            cond(R(14),0,5,signed);jump(bn);label(signed);load(14,64);cond(R(14),0,1,bn);table(11,80,6);label(bn);put(R(11),2 if word else 0)
            if word: put(0,2)
        else:
            put(R(11),2 if word else 0)
            if op==1:
                if not word:
                    cfg(2,14);fast=fresh('fastconst');cond(R(14),1,0,fast)
                    put(4);put(0);put(0);label(fast)
                load(14,68);put(R(14),2)
                if variant and not word:
                    cfg(2,14);vskip=fresh('vskip');cond(R(14),1,0,vskip)
                    put(0,2);label(vskip)
            elif op in (2,3): load(14,68);put(R(14),2 if word else 0)
            elif op in (6,7):
                load(14,68);alu('MUL',14,R(14),4);alu('ADD',14,R(14),2048);load(14,R(14));load(11,80);alu('SUB',14,R(14),R(11));put(R(14),2)
            elif word: put(0,2)
        jump(done)
    label(done);alu('ADD',9,R(9),1);jump(loop);label(end);success()
    # ABI procedure calls have observable necessary output and persistent coverage.
    p.proc('prologue');counter(16);load(10,80);alu('ADD',14,R(13),116);load(14,R(14),True);put(R(14),2 if word else 0)
    for prop in (19,20,18): query(prop,14);put(R(14),2 if word else 0)
    li(9,0);pl=fresh('locals');pe=fresh('localsend');label(pl);load(14,88);cond(R(9),2,R(14),pe,False);query(32,14,R(8),R(9));put(R(14),2 if word else 0);alu('ADD',9,R(9),1);jump(pl);label(pe);success()
    p.proc('call_lowering');counter(20);put(R(11),2 if word else 0)
    # Relocations record array-index event IDs, independently of IR symbol IDs.
    load(14,12);alu('MUL',14,R(14),8);alu('ADD',14,R(14),2304);store(R(14),R(10));store(104,R(14))
    load(14,68);query(23,11,R(14));alu('ADD',11,R(11),1);load(14,104);alu('ADD',14,R(14),4);store(R(14),R(11));counter(12);put(0,2);success()
    p.proc('return_lowering');counter(24);put(R(11),2 if word else 0)
    if word: put(0,2)
    success()
    p.proc('finalize');load(12,0)
    # A caller requires the call-lowering role, independently of declaration.
    load(14,12);no_calls=fresh('nocalls');cond(R(14),0,0,no_calls)
    load(14,20);called=fresh('called');cond(R(14),1,0,called);e('TRAP',imm=103);label(called);label(no_calls)
    for at in (16,24):
        ok=fresh('covered');load(14,at);cond(R(14),1,0,ok);e('TRAP',imm=102);label(ok)
    pack('FIXUP',1,[])
    load(11,4);record_event(1,[1,R(11),1,1,5,1,240,5,0]);record_event(2,[1,0,R(12),0,R(11)])
    li(8,0);sl=fresh('symbols');se=fresh('symbolsend');label(sl);load(14,8);cond(R(8),2,R(14),se,False)
    directory(14,R(8),20);load(11,R(14));store(112,R(11));directory(14,R(8),16);load(11,R(14));store(40,R(11))
    load(14,112);named=fresh('named');cond(R(14),1,0,named)
    directory(14,R(8),0);load(11,R(14));pack('FORMAT',0,[5102,10,R(11)]);alu('ADD',14,R(0),2);store(112,R(14));store(40,5100);store(5100,ord('f'),0);store(5101,ord('_'),0);label(named)
    directory(14,R(8),4);load(11,R(14));alu('AND',11,R(11),3);store(116,R(11));li(9,1);imp=fresh('import');mapped=fresh('mapped');alu('AND',14,R(11),1);cond(R(14),1,0,imp)
    directory(14,R(8),8);load(10,R(14));directory(14,R(8),12);load(11,R(14));jump(mapped);label(imp);li(9,0);li(10,0);li(11,0);label(mapped)
    load(14,116);cond(R(14),0,0,(local:=fresh('local')));li(13,1);jump((binding:=fresh('binding')));label(local);li(13,0);label(binding)
    alu('ADD',14,R(8),1);store(120,R(14));load(14,112);load(5,40);load(6,120);record_event(3,[R(6),R(9),R(10),R(11),R(13),0,2,0,R(5),R(14),0])
    alu('ADD',8,R(8),1);jump(sl);label(se)
    li(9,0);rl=fresh('relocs');re=fresh('relocsend');label(rl);load(14,12);cond(R(9),2,R(14),re,False);alu('MUL',14,R(9),8);alu('ADD',14,R(14),2304);load(10,R(14));alu('ADD',14,R(14),4);load(11,R(14));record_event(4,[1,R(10),R(11),1,4,0]);alu('ADD',9,R(9),1);jump(rl);label(re);success()
    p.entry(open='open',function='function',finalize='finalize');p.abi(prologue='prologue',call_lowering='call_lowering',return_lowering='return_lowering')
    return p.build()

if __name__ == '__main__':
    import argparse
    a=argparse.ArgumentParser();a.add_argument('output',type=Path);a.add_argument('--isa',choices=['simple32','word32'],default='simple32');a.add_argument('--variant',action='store_true');args=a.parse_args();args.output.write_bytes(build_package(args.isa,args.variant))
