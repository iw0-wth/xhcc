"""Exact engine wire V1 encoder. This module contains no target ISA policy.

Procedure and label names resolve to instruction indices, never byte offsets.
The resulting data still requires the C loader's independent validation.
"""
from __future__ import annotations
import struct

NEUTRAL_IR_VERSION = 2
QUERY_EPOCH = 2

OPS = {name: i + 1 for i, name in enumerate((
    'LI MOV ADD SUB MUL AND OR XOR SHL SHR CMP JMP JCC CALL RET TRAP '
    'LOAD STORE IRGET CONFIGGET COUNTER BUF LABEL FIXUP EVENT MEM FORMAT').split())}
DEFAULT_LIMITS = [65536,32,65536,1024,1024,32,128,256,65536,65536,1024,
                  1048576,16,16,8,32,256,32,4096,512,512,131072,524288,131072] + [0]*8
EFFECTS = {18:1,22:3,23:6,24:7,25:11,26:1,27:1}

def words(values):
    values = list(values)
    if any(not isinstance(x, int) or x < 0 or x > 0xffffffff for x in values):
        raise ValueError('wire word must be unsigned32')
    return struct.pack('<' + 'I'*len(values), *values)

class ProgramBuilder:
    def __init__(self, *, engine_id=1, name='program', cpus=None,
                 model=(8,4,32,4,1,4), opcode_mask=1022, binary_mask=62,
                 type_mask=7, capabilities=7, format_kind=0, machine=1,
                 format_flags=0, abi_id=1, relocations=(), limits=None, rodata=b''):
        self.engine_id, self.name = engine_id, name
        self.cpus = list(cpus if cpus is not None else [dict(name='base')])
        self.model = tuple(model)
        if len(self.model) != 6: raise ValueError('model needs six fields')
        self.opcode_mask, self.binary_mask, self.type_mask = opcode_mask,binary_mask,type_mask
        self.capabilities, self.format_kind = capabilities,format_kind
        self.machine, self.format_flags, self.abi_id = machine,format_flags,abi_id
        self.relocations = list(relocations)
        self.limits = list(DEFAULT_LIMITS if limits is None else limits)
        if len(self.limits) != 32: raise ValueError('limits needs exactly 32 words')
        self.rodata = bytes(rodata)
        self.instructions, self.procedures, self.symbols = [], [], {}
        self.entries, self.abi_entries = None, None
        self.required_ops = self.required_effects = None

    def _symbol(self, name):
        if name in self.symbols: raise ValueError('duplicate symbol: '+name)
        self.symbols[name] = len(self.instructions)

    def proc(self, name):
        if self.procedures and self.procedures[-1][1] == len(self.instructions):
            raise ValueError('empty procedure')
        self._symbol(name)
        self.procedures.append((name, len(self.instructions)))
        return self

    def label(self, name):
        self._symbol(name)
        return self

    def emit(self, op, a=0, b=0, imm=0):
        if not self.procedures: raise ValueError('declare procedure before emitting')
        if isinstance(op,str): op=OPS[op.upper()]
        self.instructions.append((op,a,b,imm))
        return self

    def entry(self, *, open, function, finalize):
        self.entries=(open,function,finalize)
        return self

    def abi(self, *, prologue, call_lowering, return_lowering):
        self.abi_entries=(prologue,call_lowering,return_lowering)
        return self

    def build(self):
        if not self.procedures or self.procedures[-1][1] == len(self.instructions):
            raise ValueError('missing or empty procedure')
        strings=bytearray()
        def string(value):
            data=value.encode('utf8') if isinstance(value,str) else bytes(value)
            if not 1<=len(data)<=64 or b'\0' in data: raise ValueError('invalid name')
            data.decode('utf8')
            result=(len(strings),len(data)); strings.extend(data); return result
        def resolve(value):
            return self.symbols[value] if isinstance(value,str) else value
        name=string(self.name)
        cpus=[]
        for cpu in self.cpus:
            if isinstance(cpu,str): cpu=dict(name=cpu)
            cpus.extend((*string(cpu['name']),*self.model,cpu.get('features',0),
                         cpu.get('ro_offset',0),cpu.get('ro_length',0),0))
        code=[]; mask=effects=0
        for op,a,b,imm in self.instructions:
            if not 1<=op<=27: raise ValueError('unknown operation')
            code.extend((op,a,b,resolve(imm)))
            mask |= 1<<(op-1); effects |= EFFECTS.get(op,0)
        mask = mask if self.required_ops is None else self.required_ops
        effects = effects if self.required_effects is None else self.required_effects
        manifest=(self.engine_id,*name,*self.model,self.opcode_mask,self.binary_mask,
                  self.type_mask,self.capabilities,2,self.format_kind,32,1,self.machine,
                  self.format_flags,self.abi_id,mask,0,effects,0)
        procs=[]
        for i,(_,begin) in enumerate(self.procedures):
            end=self.procedures[i+1][1] if i+1<len(self.procedures) else len(self.instructions)
            procs.extend((begin,end-begin))
        default=self.procedures[0][0]
        entries=[resolve(x) for x in (self.entries or (default,)*3)]
        abi=[]
        for role,entry in enumerate(self.abi_entries or (default,)*3,1): abi.extend((role,resolve(entry)))
        sections=[words(manifest),words(self.limits),words(cpus),
                  words(x for row in self.relocations for x in row),bytes(strings),
                  words(procs),words(abi),words(code),self.rodata]
        header=[0]*64
        header[:20]=[0x50454858,1,256,0,3,NEUTRAL_IR_VERSION,QUERY_EPOCH,0,16,len(self.instructions),
                     len(self.procedures),len(self.cpus),len(self.relocations),3,
                     *entries,0xffffffff,0xffffffff,0]
        data=bytearray(256)
        for i,section in enumerate(sections):
            if section:
                data.extend(b'\0'*((-len(data))%4))
                header[20+i*2:22+i*2]=[len(data),len(section)]
                data.extend(section)
        header[3]=len(data)
        data[:256]=words(header)
        return bytes(data)

Program = ProgramBuilder
