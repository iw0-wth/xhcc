/* Bounded generic engine-program interpreter. No target encoding lives here. */
#include "xh_engine_program_internal.h"
#include <limits.h>
#include <string.h>

typedef struct {
  uint8_t *data;
  uint32_t size, capacity;
} VmBuffer;
typedef struct {
  uint32_t buffer, offset, bound;
} VmLabel;
typedef struct {
  uint32_t v[10];
} VmFixup;
typedef struct {
  uint32_t id, size, type;
} VmSection;
typedef struct {
  uint32_t section, offset, size;
} VmSpan;
typedef struct {
  uint32_t regs[16], pc, end;
} VmFrame;
typedef struct {
  const XhEngineProgram *p;
  XhEngineConfig config;
  const XhEngineIrModule *module;
  uint32_t limits[32], fuel, phase, current, failed, resolved;
  uint32_t buffers, capacity, labels, fixups, events, sections, symbols, relocs,
      extents, payload, spans;
  size_t heap, peak;
  uint8_t *private_data;
  uint32_t cpu;
  VmBuffer buffer[32];
  VmLabel label[1024];
  VmFixup fixup[1024];
  VmSection section[32];
  uint32_t symbol[128], reloc_symbol[256];
  VmSpan span[1024];
  VmFrame frames[16];
} Vm;
#define VM_ALIGN 8u
#define VM_CONTEXT_MAX 262144u
static int span_ok(uint32_t o, uint32_t n, uint32_t s) {
  return o <= s && n <= s - o;
}
static int fail(Vm *v, uint32_t code) {
  if (!v->failed && v->config.services.diag)
    v->config.services.diag(v->config.services.user, code,
                            "engine program runtime failure");
  v->failed = 1;
  return -1;
}
static int charge(Vm *v, uint64_t n) {
  if (n > v->fuel)
    return fail(v, 1);
  v->fuel -= (uint32_t)n;
  return 0;
}
static int64_t signed_bits(uint32_t n) {
  return n < UINT32_C(0x80000000) ? (int64_t)n
                                  : (int64_t)n - INT64_C(4294967296);
}
static int zero_except(const uint32_t *w, uint32_t mask) {
  unsigned i;
  for (i = 0; i < 8; i++)
    if (!(mask & (1u << i)) && w[i])
      return 0;
  return 1;
}
static const uint8_t *memory(Vm *v, uint32_t kind, uint32_t off, uint32_t n) {
  if (kind > 1)
    return NULL;
  if (!span_ok(off, n, kind ? v->p->ro_length : v->limits[XH_EP_PRIVATE_BYTES]))
    return NULL;
  return (kind ? (v->p->ro ? v->p->ro : (const uint8_t *)"")
               : v->private_data) +
         off;
}
static VmBuffer *buffer(Vm *v, uint32_t id) {
  return id && id <= v->buffers ? &v->buffer[id - 1] : NULL;
}
static VmLabel *label(Vm *v, uint32_t id) {
  return id && id <= v->labels ? &v->label[id - 1] : NULL;
}
static int overlap(uint32_t a, uint32_t n, uint32_t b, uint32_t m) {
  return n && m && (uint64_t)a + n > b && (uint64_t)b + m > a;
}
static void put(uint8_t *p, uint32_t n, uint32_t x, uint32_t be) {
  uint32_t i;
  for (i = 0; i < n; i++)
    p[be ? n - 1 - i : i] = (uint8_t)(x >> (8 * i));
}
static void *allocate(Vm *v, size_t n) {
  void *p;
  if (n > VM_CONTEXT_MAX - v->heap || v->p->allocation_bytes + v->heap + n >
                                          v->limits[XH_EP_TOTAL_HEAP_BYTES]) {
    fail(v, 2);
    return NULL;
  }
  p = v->config.services.alloc(v->config.services.user, n, VM_ALIGN);
  if (!p) {
    fail(v, 2);
    return NULL;
  }
  v->heap += n;
  if (v->heap > v->peak)
    v->peak = v->heap;
  return p;
}
/* Bounded shortest-form UTF-8 reader; no locale or borrowed C string. */
static int name_read(Vm *v, uint32_t kind, uint32_t off, uint32_t n,
                     char out[65]) {
  const uint8_t *p;
  uint32_t i = 0, c, k, x, min;
  if (!n || n > 64 || (p = memory(v, kind, off, n)) == NULL)
    return -1;
  while (i < n) {
    c = p[i++];
    if (!c)
      return -1;
    if (c < 128)
      continue;
    if (c >= 194 && c <= 223) {
      k = 1;
      x = c & 31;
      min = 128;
    } else if (c >= 224 && c <= 239) {
      k = 2;
      x = c & 15;
      min = 2048;
    } else if (c >= 240 && c <= 244) {
      k = 3;
      x = c & 7;
      min = 65536;
    } else
      return -1;
    if (k > n - i)
      return -1;
    while (k--) {
      c = p[i++];
      if ((c & 192) != 128)
        return -1;
      x = (x << 6) | (c & 63);
    }
    if (x < min || x > 0x10ffff || (x >= 0xd800 && x <= 0xdfff))
      return -1;
  }
  memcpy(out, p, n);
  out[n] = 0;
  return 0;
}
static int procedure(const XhEngineProgram *p, uint32_t start, uint32_t *end) {
  uint32_t i;
  for (i = 0; i < p->procedure_count; i++)
    if (p->procedures[i].start == start) {
      *end = start + p->procedures[i].count;
      return 0;
    }
  return -1;
}
static int query(Vm *v, uint32_t prop, const uint32_t *w, uint32_t *out) {
  const XhEngineIrModule *m = v->module;
  const XhEngineIrFunction *f;
  uint32_t i;
  if (v->phase != 2 || !m || !zero_except(w, 6))
    return -1;
  if (prop >= 1 && prop <= 5) {
    if (w[1] || w[2])
      return -1;
    switch (prop) {
    case 1:
      *out = m->version;
      break;
    case 2:
      *out = m->required_features;
      break;
    case 3:
      *out = m->flags;
      break;
    case 4:
      *out = m->entry_symbol_id;
      break;
    default:
      *out = m->function_count;
    }
    return 0;
  }
  if (prop == 56 || prop == 57) {
    if (w[2] || w[1] > 2)
      return -1;
    *out = prop == 56 ? (w[1] ? 32 : 0) : (w[1] == 1);
    return 0;
  }
  if (prop == 23) {
    if (w[2] || charge(v, m->function_count))
      return -1;
    *out = UINT32_MAX;
    for (i = 0; i < m->function_count; i++)
      if (m->functions[i].symbol_id == w[1]) {
        *out = i;
        break;
      }
    return 0;
  }
  if (w[1] >= m->function_count)
    return -1;
  f = &m->functions[w[1]];
  if (prop == 58 || prop == 59) {
    uint32_t len = 0;
    if (f->name)
      while (len <= XH_ENGINE_IR_MAX_NAME_BYTES && f->name[len]) ++len;
    if (len > XH_ENGINE_IR_MAX_NAME_BYTES || (prop == 58 ? w[2] != 0 : w[2] >= len))
      return -1;
    *out = prop == 58 ? len : (uint32_t)(unsigned char)f->name[w[2]];
    return 0;
  }
  if (prop >= 16 && prop <= 22) {
    if (w[2])
      return -1;
    switch (prop) {
    case 16:
      *out = f->symbol_id;
      break;
    case 17:
      *out = f->flags;
      break;
    case 18:
      *out = f->return_type;
      break;
    case 19:
      *out = f->param_count;
      break;
    case 20:
      *out = f->local_count;
      break;
    case 21:
      *out = f->code_count;
      break;
    default:
      *out = f->block_count;
    }
    return 0;
  }
  if (prop == 32) {
    if (w[2] >= f->local_count || !f->local_types)
      return -1;
    *out = f->local_types[w[2]];
    return 0;
  }
  if (prop >= 40 && prop <= 42) {
    const XhEngineIrBlock *b;
    if (w[2] >= f->block_count || !f->blocks)
      return -1;
    b = &f->blocks[w[2]];
    *out = prop == 40   ? b->block_id
           : prop == 41 ? b->first_instruction
                        : b->instruction_count;
    return 0;
  }
  if (prop >= 48 && prop <= 50) {
    const XhEngineIrInstruction *c;
    if (w[2] >= f->code_count || !f->code)
      return -1;
    c = &f->code[w[2]];
    *out = prop == 48 ? c->opcode : prop == 49 ? c->type : c->operand;
    return 0;
  }
  return -1;
}
static int config_get(Vm *v, uint32_t s, uint32_t *out) {
  const XhEngineProgram *p = v->p;
  switch (s) {
  case 1:
    *out = v->cpu;
    break;
  case 2:
    *out = p->cpu_metadata[v->cpu].features;
    break;
  case 3:
    *out = p->cpu_metadata[v->cpu].ro_offset;
    break;
  case 4:
    *out = p->cpu_metadata[v->cpu].ro_length;
    break;
  case 5:
    *out = v->current;
    break;
  case 6:
    *out = v->config.output_profile;
    break;
  case 7:
    *out = p->desc.engine_id;
    break;
  case 8:
    *out = p->abi_id;
    break;
  case 9:
    *out = v->limits[0];
    break;
  case 10:
    *out = v->limits[8] < v->limits[9] ? v->limits[8] : v->limits[9];
    break;
  case 11:
    *out = v->phase;
    break;
  case 16:
    *out = p->desc.model.byte_bits;
    break;
  case 17:
    *out = p->desc.model.pointer_bytes;
    break;
  case 18:
    *out = p->desc.model.scalar_bits;
    break;
  case 19:
    *out = p->desc.model.word_bytes;
    break;
  case 20:
    *out = p->desc.model.little_endian;
    break;
  case 21:
    *out = p->desc.model.stack_alignment;
    break;
  case 24:
    *out = p->desc.format.kind;
    break;
  case 25:
    *out = p->desc.format.machine;
    break;
  case 26:
    *out = p->desc.format.flags;
    break;
  default:
    return -1;
  }
  return 0;
}
static int buf_op(Vm *v, uint32_t op, const uint32_t *w, uint32_t *out) {
  VmBuffer *b;
  const uint8_t *src;
  uint32_t n;
  *out = 0;
  if (op == 0) {
    if (v->resolved || !zero_except(w, 2) || !w[1] ||
        v->buffers >= v->limits[1] || w[1] > v->limits[2] - v->capacity ||
        charge(v, w[1]))
      return -1;
    b = &v->buffer[v->buffers];
    b->data = allocate(v, w[1]);
    if (!b->data)
      return -1;
    memset(b->data, 0, w[1]);
    b->capacity = w[1];
    v->capacity += w[1];
    *out = ++v->buffers;
    return 0;
  }
  b = buffer(v, w[1]);
  if (!b)
    return -1;
  if (op == 2) {
    if (!zero_except(w, 2))
      return -1;
    *out = b->size;
    return 0;
  }
  if (v->resolved)
    return -1;
  if (op == 1) {
    if (!zero_except(w, 6) || w[2] > b->capacity)
      return -1;
    n = w[2] > b->size ? w[2] - b->size : 0;
    if (charge(v, n))
      return -1;
    if (n)
      memset(b->data + b->size, 0, n);
    b->size = w[2];
    return 0;
  }
  if (op >= 3 && op <= 5) {
    n = 1u << (op - 3);
    if (!zero_except(w, 14) || !span_ok(w[2], n, b->size) || charge(v, n))
      return -1;
    put(b->data + w[2], n, w[3], 0);
    return 0;
  }
  if (op == 6) {
    if (!zero_except(w, 62) || !span_ok(w[2], w[5], b->size) ||
        (src = memory(v, w[3], w[4], w[5])) == NULL || charge(v, w[5]))
      return -1;
    if (w[5])
      memcpy(b->data + w[2], src, w[5]);
    return 0;
  }
  return -1;
}
static int label_op(Vm *v, uint32_t op, const uint32_t *w, uint32_t *out) {
  VmLabel *l;
  VmBuffer *b;
  *out = 0;
  if ((v->resolved && op != 2) || charge(v, 1))
    return -1;
  if (op == 0) {
    if (!zero_except(w, 2) || !buffer(v, w[1]) || v->labels >= v->limits[3])
      return -1;
    l = &v->label[v->labels];
    l->buffer = w[1];
    *out = ++v->labels;
    return 0;
  }
  l = label(v, w[1]);
  if (!l)
    return -1;
  if (op == 1) {
    b = buffer(v, l->buffer);
    if (!zero_except(w, 6) || l->bound || w[2] > b->size)
      return -1;
    l->bound = 1;
    l->offset = w[2];
    return 0;
  }
  if (op == 2) {
    if (!zero_except(w, 2) || !l->bound)
      return -1;
    *out = l->offset;
    return 0;
  }
  return -1;
}
static int fix_value(Vm *v, const VmFixup *f, uint32_t *out) {
  VmLabel *l = label(v, f->v[4]),
          *base = f->v[5] == UINT32_MAX ? NULL : label(v, f->v[5]);
  int64_t x, div = INT64_C(1) << f->v[7], lo, hi;
  uint32_t bits = f->v[2] * 8;
  if (!l || !l->bound || (base && !base->bound))
    return -1;
  x = (int64_t)l->offset - (base ? (int64_t)base->offset : 0) +
      signed_bits(f->v[6]);
  if (x % div)
    return -1;
  x /= div;
  if (f->v[8]) {
    lo = -(INT64_C(1) << (bits - 1));
    hi = (INT64_C(1) << (bits - 1)) - 1;
  } else {
    lo = 0;
    hi = (INT64_C(1) << bits) - 1;
  }
  if (x < lo || x > hi)
    return -1;
  *out = (uint32_t)x;
  return 0;
}
static int fix_op(Vm *v, uint32_t op, const uint32_t *w, uint32_t *out) {
  uint32_t i, j, x;
  VmFixup f;
  VmBuffer *b;
  VmLabel *l, *base;
  const uint8_t *p;
  uint64_t cost;
  *out = 0;
  if (v->resolved)
    return -1;
  if (op == 0) {
    if (!zero_except(w, 6) || w[2] != 40 ||
        (p = memory(v, 0, w[1], 40)) == NULL || v->fixups >= v->limits[4])
      return -1;
    for (i = 0; i < 10; i++)
      f.v[i] = xh_ep_u32(p + 4 * i);
    b = buffer(v, f.v[0]);
    l = label(v, f.v[4]);
    base = f.v[5] == UINT32_MAX ? NULL : label(v, f.v[5]);
    if (!b || !l || l->buffer != f.v[0] ||
        (f.v[5] != UINT32_MAX && (!base || base->buffer != f.v[0])) ||
        (f.v[2] != 1 && f.v[2] != 2 && f.v[2] != 4) ||
        (f.v[3] != 1 && f.v[3] != 2) || f.v[7] > 31 || f.v[8] > 1 || f.v[9] ||
        !span_ok(f.v[1], f.v[2], b->size) || charge(v, 40 + v->fixups))
      return -1;
    for (i = 0; i < v->fixups; i++)
      if (v->fixup[i].v[0] == f.v[0] &&
          overlap(f.v[1], f.v[2], v->fixup[i].v[1], v->fixup[i].v[2]))
        return -1;
    v->fixup[v->fixups++] = f;
    return 0;
  }
  if (op != 1 || v->phase != 3 || v->events || !zero_except(w, 0))
    return -1;
  cost = v->labels + v->fixups;
  for (i = 0; i < v->fixups; i++)
    cost += v->fixup[i].v[2];
  if (charge(v, cost))
    return -1;
  for (i = 0; i < v->labels; i++) {
    b = buffer(v, v->label[i].buffer);
    if (!v->label[i].bound || !b || v->label[i].offset > b->size)
      return -1;
  }
  for (i = 0; i < v->fixups; i++) {
    b = buffer(v, v->fixup[i].v[0]);
    /* A buffer may have shrunk since APPEND. Recheck every patch before the
     * first write, so a late invalid patch cannot partially resolve a set. */
    if (!b || !span_ok(v->fixup[i].v[1], v->fixup[i].v[2], b->size) ||
        fix_value(v, &v->fixup[i], &x))
      return -1;
  }
  for (j = 0; j < v->fixups; j++) {
    f = v->fixup[j];
    if (fix_value(v, &f, &x))
      return -1;
    b = buffer(v, f.v[0]);
    put(b->data + f.v[1], f.v[2], x, f.v[3] == 2);
  }
  v->resolved = 1;
  return 0;
}
static VmSection *section(Vm *v, uint32_t id) {
  uint32_t i;
  for (i = 0; i < v->sections; i++)
    if (v->section[i].id == id)
      return &v->section[i];
  return NULL;
}
static int event_op(Vm *v, uint32_t op, const uint32_t *w, uint32_t *out) {
  uint32_t d[11], n, i, name_len = 0;
  const uint8_t *p;
  char name[65];
  XhEngineEvent e;
  VmSection *s = NULL;
  VmBuffer *b = NULL;
  uint64_t cost;
  *out = 0;
  if (v->phase != 3 || !v->resolved || !zero_except(w, 6) || op < 1 || op > 4 ||
      v->events >= v->limits[10])
    return -1;
  n = op == 1 ? 36 : op == 2 ? 20 : op == 3 ? 44 : 24;
  if (w[2] != n || (p = memory(v, 0, w[1], n)) == NULL)
    return -1;
  for (i = 0; i < n / 4; i++)
    d[i] = xh_ep_u32(p + i * 4);
  memset(&e, 0, sizeof e);
  e.kind = op;
  if (op == 1) {
    if (d[8] || !d[0] || section(v, d[0]) || !d[2] || (d[2] & (d[2] - 1)) ||
        d[2] > 65536 || (d[3] != 1 && d[3] != 2) || (d[4] & ~7u) ||
        v->sections >= v->limits[5] || d[1] > v->limits[8] - v->extents ||
        name_read(v, d[5], d[6], d[7], name))
      return -1;
    name_len = d[7];
    e.as.section.id = d[0];
    e.as.section.size = d[1];
    e.as.section.alignment = d[2];
    e.as.section.type = d[3];
    e.as.section.flags = d[4];
    e.as.section.name = name;
  } else if (op == 2) {
    s = section(v, d[0]);
    b = buffer(v, d[2]);
    if (!s || s->type != 1 || !b || !span_ok(d[1], d[4], s->size) ||
        !span_ok(d[3], d[4], b->size) || d[4] > v->limits[9] - v->payload ||
        v->spans >= 1024)
      return -1;
    for (i = 0; i < v->spans; i++)
      if (v->span[i].section == d[0] &&
          overlap(d[1], d[4], v->span[i].offset, v->span[i].size))
        return -1;
    e.as.bytes.section_id = d[0];
    e.as.bytes.offset = d[1];
    e.as.bytes.size = d[4];
    e.as.bytes.data = b->data + d[3];
  } else if (op == 3) {
    if (d[10] || !d[0] || v->symbols >= v->limits[6] || d[4] > 2 || d[5] > 1 ||
        d[6] > 2 || name_read(v, d[7], d[8], d[9], name))
      return -1;
    for (i = 0; i < v->symbols; i++)
      if (v->symbol[i] == d[0])
        return -1;
    if (d[1]) {
      s = section(v, d[1]);
      if (!s || !span_ok(d[2], d[3], s->size))
        return -1;
    } else if (d[2] || d[3] || !d[4])
      return -1;
    name_len = d[9];
    e.as.symbol.id = d[0];
    e.as.symbol.section_id = d[1];
    e.as.symbol.offset = d[2];
    e.as.symbol.size = d[3];
    e.as.symbol.binding = d[4];
    e.as.symbol.visibility = d[5];
    e.as.symbol.type = d[6];
    e.as.symbol.name = name;
  } else {
    s = section(v, d[0]);
    if (!s || s->type != 1 || !d[2] || !span_ok(d[1], d[4], s->size) ||
        v->relocs >= v->limits[7])
      return -1;
    for (i = 0; i < v->p->desc.format.relocation_count; i++)
      if (v->p->relocations[i].kind_id == d[3] &&
          v->p->relocations[i].width == d[4])
        break;
    if (i == v->p->desc.format.relocation_count)
      return -1;
    e.as.reloc.section_id = d[0];
    e.as.reloc.offset = d[1];
    e.as.reloc.symbol_id = d[2];
    e.as.reloc.kind = d[3];
    e.as.reloc.width = d[4];
    e.as.reloc.addend = (int32_t)signed_bits(d[5]);
  }
  cost = (uint64_t)n + (name_len ? name_len + 1 : 0) + (op == 2 ? d[4] : 0) +
         1 + v->sections + v->symbols + v->relocs + v->events;
  if (charge(v, cost))
    return -1;
  v->events++;
  if (!v->config.sink.emit || v->config.sink.emit(v->config.sink.user, &e) != 0)
    return -1;
  if (op == 1) {
    s = &v->section[v->sections++];
    s->id = d[0];
    s->size = d[1];
    s->type = d[3];
    v->extents += d[1];
  } else if (op == 2) {
    VmSpan *t = &v->span[v->spans++];
    t->section = d[0];
    t->offset = d[1];
    t->size = d[4];
    v->payload += d[4];
  } else if (op == 3)
    v->symbol[v->symbols++] = d[0];
  else
    v->reloc_symbol[v->relocs++] = d[2];
  return 0;
}
static int window_op(Vm *v, uint32_t op, uint32_t sub, const uint32_t *w,
                     uint32_t *out) {
  uint32_t n, x;
  const uint8_t *src;
  uint8_t *dst;
  char digits[10];
  if (op == 19)
    return charge(v, 1) || query(v, sub, w, out) ? -1 : 0;
  if (op == 21) {
    if (!zero_except(w, 0) || charge(v, 1))
      return -1;
    switch (sub) {
    case 0:
      *out = v->fuel;
      break;
    case 1:
      *out = v->buffers;
      break;
    case 2:
      *out = v->capacity;
      break;
    case 3:
      *out = v->labels;
      break;
    case 4:
      *out = v->fixups;
      break;
    case 5:
      *out = v->events;
      break;
    case 6:
      *out = v->sections;
      break;
    case 7:
      *out = v->symbols;
      break;
    case 8:
      *out = v->relocs;
      break;
    case 9:
      *out = v->extents;
      break;
    case 10:
      *out = v->payload;
      break;
    default:
      return -1;
    }
    return 0;
  }
  if (op == 22)
    return buf_op(v, sub, w, out);
  if (op == 23)
    return label_op(v, sub, w, out);
  if (op == 24)
    return fix_op(v, sub, w, out);
  if (op == 25)
    return event_op(v, sub, w, out);
  *out = 0;
  if (op == 26) {
    if (sub > 1 || !zero_except(w, sub ? 30 : 10) ||
        !span_ok(w[1], w[3], v->limits[0]))
      return -1;
    dst = v->private_data + w[1];
    if (sub) {
      src = memory(v, w[4], w[2], w[3]);
      if (!src || (!w[4] && overlap(w[1], w[3], w[2], w[3])))
        return -1;
    } else
      src = NULL;
    if (charge(v, w[3]))
      return -1;
    if (w[3]) {
      if (sub)
        memcpy(dst, src, w[3]);
      else
        memset(dst, 0, w[3]);
    }
    return 0;
  }
  if (op == 27) {
    if (sub || !zero_except(w, 14) || !span_ok(w[1], w[2], v->limits[0]))
      return -1;
    x = w[3];
    n = 0;
    do {
      digits[n++] = (char)('0' + x % 10);
      x /= 10;
    } while (x);
    if (w[2] < n || charge(v, n))
      return -1;
    for (x = 0; x < n; x++)
      v->private_data[w[1] + x] = (uint8_t)digits[n - x - 1];
    *out = n;
    return 0;
  }
  return -1;
}
static int run(Vm *v, uint32_t entry) {
  VmFrame *f = &v->frames[0];
  uint32_t depth = 1, op, a, b, imm, x, y, z, w[8], i, selector, width;
  uint64_t addr;
  const uint8_t *p;
  if (v->failed)
    return -1;
  memset(f, 0, sizeof *f);
  f->pc = entry;
  if (procedure(v->p, entry, &f->end))
    return fail(v, 3);
  if (v->phase == 2)
    f->regs[0] = v->current;
  for (;;) {
    if (f->pc >= f->end || charge(v, 1))
      return fail(v, 3);
    p = v->p->code + 16u * f->pc++;
    op = xh_ep_u32(p);
    a = xh_ep_u32(p + 4);
    b = xh_ep_u32(p + 8);
    imm = xh_ep_u32(p + 12);
    if (a >= 16)
      return fail(v, 3);
    x = f->regs[b & 15];
    y = f->regs[(b >> 16) & 15];
    z = 0;
    switch (op) {
    case 1:
      f->regs[a] = imm;
      break;
    case 2:
      f->regs[a] = f->regs[b];
      break;
    case 3:
      f->regs[a] = x + y;
      break;
    case 4:
      f->regs[a] = x - y;
      break;
    case 5:
      f->regs[a] = x * y;
      break;
    case 6:
      f->regs[a] = x & y;
      break;
    case 7:
      f->regs[a] = x | y;
      break;
    case 8:
      f->regs[a] = x ^ y;
      break;
    case 9:
      if (y >= 32)
        return fail(v, 4);
      f->regs[a] = x << y;
      break;
    case 10:
      if (y >= 32)
        return fail(v, 4);
      f->regs[a] = x >> y;
      if (imm && y && (x & 0x80000000u))
        f->regs[a] |= UINT32_MAX << (32 - y);
      break;
    case 11:
      switch (imm) {
      case 0:
        z = x == y;
        break;
      case 1:
        z = x != y;
        break;
      case 2:
        z = x < y;
        break;
      case 3:
        z = x <= y;
        break;
      case 4:
        z = (x ^ 0x80000000u) < (y ^ 0x80000000u);
        break;
      case 5:
        z = (x ^ 0x80000000u) <= (y ^ 0x80000000u);
        break;
      default:
        return fail(v, 3);
      }
      f->regs[a] = z;
      break;
    case 12:
      f->pc = imm;
      break;
    case 13:
      if ((f->regs[a] != 0) == (b != 0))
        f->pc = imm;
      break;
    case 14:
      if (depth >= v->limits[12] || depth >= 16)
        return fail(v, 5);
      {
        VmFrame *child = &v->frames[depth++];
        memcpy(child->regs, f->regs, sizeof child->regs);
        child->pc = imm;
        if (procedure(v->p, imm, &child->end))
          return fail(v, 3);
        f = child;
      }
      break;
    case 15:
      z = f->regs[a];
      if (depth == 1)
        return z ? fail(v, 6) : 0;
      f = &v->frames[--depth - 1];
      f->regs[0] = z;
      break;
    case 16:
      return fail(v, imm);
    case 17:
    case 18:
      selector = b >> 16;
      width = 1u << (selector % 3);
      addr = (uint64_t)x + imm;
      if (addr > UINT32_MAX || charge(v, width))
        return fail(v, 7);
      if (op == 17) {
        p = memory(v, selector >= 3, (uint32_t)addr, width);
        if (!p)
          return fail(v, 7);
        for (i = 0; i < width; i++)
          z |= (uint32_t)p[i] << (8 * i);
        f->regs[a] = z;
      } else {
        if (selector > 2 || !span_ok((uint32_t)addr, width, v->limits[0]))
          return fail(v, 7);
        put(v->private_data + (uint32_t)addr, width, f->regs[a], 0);
      }
      break;
    case 20:
      if (charge(v, 1) || config_get(v, imm, &z))
        return fail(v, 8);
      f->regs[a] = z;
      break;
    default:
      if (op < 19 || op > 27 || a > 8)
        return fail(v, 3);
      memcpy(w, &f->regs[a], sizeof w);
      if (window_op(v, op, imm, w, &z))
        return fail(v, 9);
      f->regs[a] = z;
      break;
    }
  }
}
XhEngineStatus xh_engine_program_vm_preflight(const XhEngineDesc *d,
                                              const XhEngineConfig *c,
                                              const XhEngineIrModule *m) {
  const XhEngineProgram *p;
  uint32_t i;
  uint64_t code = 0, blocks = 0, locals = 0;
  (void)c;
  if (!d || !(p = (const XhEngineProgram *)d->implementation) || !m ||
      !m->functions)
    return XH_ENGINE_INVALID;
  if (m->function_count > p->limits[13])
    return XH_ENGINE_LIMIT;
  for (i = 0; i < m->function_count; i++) {
    const XhEngineIrFunction *f = &m->functions[i];
    if (f->param_count > p->limits[14] || f->local_count > p->limits[15] ||
        f->code_count > p->limits[16] || f->block_count > p->limits[17])
      return XH_ENGINE_LIMIT;
    code += f->code_count;
    blocks += f->block_count;
    locals += f->local_count;
  }
  if (code > p->limits[18] || blocks > p->limits[19] || locals > p->limits[20])
    return XH_ENGINE_LIMIT;
  return XH_ENGINE_OK;
}
static uint32_t min_limit(uint32_t a, uint32_t b, uint32_t def) {
  if (!b)
    b = def;
  return a < b ? a : b;
}
int xh_engine_program_vm_open(const XhEngineDesc *d, const XhEngineConfig *c,
                              void **out) {
  Vm *v;
  const XhEngineProgram *p;
  uint32_t i;
  if (!out)
    return -1;
  *out = NULL;
  if (!d || !c || !(p = (const XhEngineProgram *)d->implementation) ||
      !c->services.alloc || !c->services.free)
    return -1;
  if (sizeof(Vm) > VM_CONTEXT_MAX || p->allocation_bytes > p->limits[22] ||
      sizeof(Vm) > p->limits[22] - p->allocation_bytes)
    return -1;
  v = c->services.alloc(c->services.user, sizeof *v, VM_ALIGN);
  if (!v)
    return -1;
  memset(v, 0, sizeof *v);
  v->p = p;
  v->config = *c;
  memcpy(v->limits, p->limits, sizeof v->limits);
  v->heap = v->peak = sizeof *v;
  v->fuel = v->limits[11];
  v->current = UINT32_MAX;
  v->phase = 1;
  *out = v;
  v->limits[5] = min_limit(v->limits[5], c->limits.sections, 32);
  v->limits[6] = min_limit(v->limits[6], c->limits.symbols, 128);
  v->limits[7] = min_limit(v->limits[7], c->limits.relocations, 256);
  v->limits[8] = min_limit(v->limits[8], c->limits.bytes, 65536);
  v->limits[9] = min_limit(v->limits[9], c->limits.bytes, 65536);
  for (i = 0; i < p->desc.cpu_count; i++) {
    if (c->cpu_id && !strcmp(c->cpu_id, p->cpus[i].cpu_id))
      break;
  }
  if (i == p->desc.cpu_count)
    return fail(v, 10);
  v->cpu = i;
  if (charge(v, v->limits[0]))
    return -1;
  v->private_data = allocate(v, v->limits[0]);
  if (!v->private_data)
    return -1;
  memset(v->private_data, 0, v->limits[0]);
  return run(v, p->entries[0]);
}
int xh_engine_program_vm_compile_function(void *ctx, const XhEngineIrModule *m,
                                          const XhEngineIrFunction *f) {
  Vm *v = ctx;
  uint32_t i, code = 0, blocks = 0, locals = 0;
  int result;
  if (!v || v->failed || !m || !f || !m->functions ||
      m->function_count > v->limits[13])
    return v ? fail(v, 11) : -1;
  for (i = 0; i < m->function_count; i++) {
    const XhEngineIrFunction *q = &m->functions[i];
    if (q->param_count > v->limits[14] || q->local_count > v->limits[15] ||
        q->code_count > v->limits[16] || q->block_count > v->limits[17])
      return fail(v, 11);
    code += q->code_count;
    blocks += q->block_count;
    locals += q->local_count;
  }
  if (code > v->limits[18] || blocks > v->limits[19] || locals > v->limits[20])
    return fail(v, 11);
  for (i = 0; i < m->function_count; i++)
    if (f == &m->functions[i])
      break;
  if (i == m->function_count)
    return fail(v, 11);
  v->phase = 2;
  v->current = i;
  v->module = m;
  result = run(v, v->p->entries[1]);
  v->module = NULL;
  v->current = UINT32_MAX;
  return result;
}
int xh_engine_program_vm_finalize(void *ctx) {
  Vm *v = ctx;
  uint32_t i, j;
  if (!v || v->failed)
    return -1;
  v->phase = 3;
  v->current = UINT32_MAX;
  v->module = NULL;
  if (run(v, v->p->entries[2]))
    return -1;
  for (i = 0; i < v->relocs; i++) {
    for (j = 0; j < v->symbols; j++)
      if (v->symbol[j] == v->reloc_symbol[i])
        break;
    if (j == v->symbols)
      return fail(v, 12);
  }
  return 0;
}
void xh_engine_program_vm_close(void *ctx, int success) {
  Vm *v = ctx;
  uint32_t i;
  XhEngineServices s;
  if (!v)
    return;
  (void)success;
  s = v->config.services;
  for (i = v->buffers; i; i--)
    if (v->buffer[i - 1].data)
      s.free(s.user, v->buffer[i - 1].data, v->buffer[i - 1].capacity,
             VM_ALIGN);
  if (v->private_data)
    s.free(s.user, v->private_data, v->limits[0], VM_ALIGN);
  s.free(s.user, v, sizeof *v, VM_ALIGN);
}
