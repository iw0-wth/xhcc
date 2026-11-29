"""Independent ELF32 consumer and bounded target interpreters, never host linked."""
import struct

def elf_object(data):
    assert data[:7] == b'\x7fELF\x01\x01\x01'
    machine=struct.unpack_from('<H',data,18)[0]
    shoff=struct.unpack_from('<I',data,32)[0]
    shsize,count,names=struct.unpack_from('<HHH',data,46)
    sections=[struct.unpack_from('<10I',data,shoff+i*shsize) for i in range(count)]
    def content(i):
        s=sections[i];return data[s[4]:s[4]+s[5]]
    def string(b,i): return b[i:b.index(b'\0',i)].decode()
    sn=content(names);byname={string(sn,s[0]):i for i,s in enumerate(sections)}
    ti=byname['.text'];text=content(ti);syi=byname['.symtab'];sysec=sections[syi];strings=content(sysec[6]);syms=[]
    for off in range(0,sysec[5],16):
        n,v,z,info,vis,idx=struct.unpack_from('<IIIBBH',content(syi),off)
        syms.append(dict(name=string(strings,n),offset=v,size=z,bind=info>>4,defined=idx==ti))
    rel=[]
    if '.rela.text' in byname:
        b=content(byname['.rela.text'])
        for off in range(0,len(b),12):
            at,info,add=struct.unpack_from('<IIi',b,off);assert info&255==1
            rel.append((at,info>>8,add))
    return dict(machine=machine,text=text,symbols=syms,relocations=rel)

def link(objects):
    image=bytearray();symbols=[];bases=[]
    for obj in objects:
        bases.append(len(image));image.extend(obj['text'])
        symbols.extend(dict(s,offset=s['offset']+bases[-1],origin=len(bases)-1) for s in obj['symbols'] if s['defined'])
    for oi,obj in enumerate(objects):
        for at,si,add in obj['relocations']:
            ref=obj['symbols'][si]
            candidates=[s for s in symbols if s['name']==ref['name'] and (s['origin']==oi if not ref['bind'] else s['bind'])]
            assert len(candidates)==1,(ref,candidates)
            struct.pack_into('<I',image,bases[oi]+at,candidates[0]['offset']+add)
    return image,symbols

def execute(image,symbols,cpu,entry='f_1',variant=False,image_base=0):
    # PCs, symbols and encoded CALL targets retain their real virtual addresses.
    # Translate only memory accesses; never rewrite the linked ROM contents.
    def offset(address, size):
        at=address-image_base
        assert 0<=at and at+size<=len(image), (address,size,image_base,len(image))
        return at
    def read(address,size):
        at=offset(address,size);return image[at:at+size]
    def unpack(fmt,address):
        return struct.unpack_from(fmt,image,offset(address,struct.calcsize(fmt)))
    word=cpu.startswith('word32');fast=cpu.endswith(('fast','b'));frames=[];stack=[]
    byaddr={s['offset']:s for s in symbols}
    def enter(target):
        s=byaddr[target];pc=target
        if word:
            magic,params,locals_,ret=unpack('<4I',pc);assert magic==0x57333200+fast;pc+=16
            types=unpack('<'+'I'*locals_,pc);pc+=locals_*4
        else:
            magic,params,locals_,ret=read(pc,4);assert magic==0xa3;pc+=4;types=read(pc,locals_);pc+=locals_
        assert params<=len(stack) and all(t in (1,2) for t in types)
        args=stack[-params:] if params else []
        if params: del stack[-params:]
        frames.append([target,target+s['size'],pc,args+[0]*(locals_-params),[],ret])
    enter(next(s['offset'] for s in symbols if s['name']==entry))
    for _ in range(10000):
        f=frames[-1];start,end,pc,locals_,stack,ret=f
        assert pc<end
        if word:
            op,arg=unpack('<II',pc);pc+=8;op-=fast
            mapping={0x1100:'const',0x2200:'get',0x2300:'set',0x3000:'drop',0x4000:'br',0x4100:'brif',0x5000:'call',0x6000:'ret',0x7100:'add',0x7200:'sub',0x7300:'mul',0x7400:'eq',0x7500:'lti',0x7600:'ltu'}
            op=mapping[op]
        else:
            op=read(pc,1)[0];pc+=1;arg=0
            if op in (0x10,0x11,0x12):
                assert op==(0x11 if fast else (0x12 if variant else 0x10))
                if not fast: assert read(pc,3)==b'\x04\0\0';pc+=3
                arg=unpack('<I',pc)[0];pc+=4
                if op==0x12: pc+=4
                op='const'
            elif op in (0x20,0x21):arg=read(pc,1)[0];pc+=1;op='get' if op==0x20 else 'set'
            elif op in (0x50,0x51,0x60):arg=unpack('<I',pc)[0];pc+=4;op={0x50:'br',0x51:'brif',0x60:'call'}[op]
            else: op={0x30:'add',0x31:'sub',0x32:'mul',0x33:'eq',0x34:'lti',0x35:'ltu',0x40:'drop',0x70:'ret'}[op]
        f[2]=pc
        if op=='const': stack.append(arg)
        elif op=='get': stack.append(locals_[arg])
        elif op=='set': locals_[arg]=stack.pop()
        elif op=='drop': stack.pop()
        elif op in ('br','brif'):
            if op=='br' or stack.pop(): f[2]=start+arg
        elif op=='call':enter(arg)
        elif op=='ret':
            assert len(stack)==bool(ret)
            value=stack.pop() if ret else 0;frames.pop()
            if not frames:return value
            stack=frames[-1][4]
            if ret:stack.append(value)
        else:
            b=stack.pop();a=stack.pop()
            value={'add':lambda:a+b,'sub':lambda:a-b,'mul':lambda:a*b,'eq':lambda:int(a==b),'lti':lambda:int((a^0x80000000)<(b^0x80000000)),'ltu':lambda:int(a<b)}[op]()
            stack.append(value&0xffffffff)
    raise AssertionError('target fuel exhausted')
