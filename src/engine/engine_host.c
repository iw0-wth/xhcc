#include "xh_engine.h"

static int name_ok(const char *s) {
    uint32_t n;
    if (!s || !s[0]) return 0;
    for (n = 0; n <= XH_ENGINE_NAME_MAX; ++n) if (!s[n]) return 1;
    return 0;
}
static int same_name(const char *a, const char *b) {
    uint32_t n;
    for (n = 0; n <= XH_ENGINE_NAME_MAX; ++n) {
        if (a[n] != b[n]) return 0;
        if (!a[n]) return 1;
    }
    return 0;
}
static int power2(uint32_t n) { return n && !(n & (n - 1)); }
static int model_ok(const XhEngineModel *m) {
    return m->byte_bits == 8 && m->pointer_bytes == 4 &&
        m->scalar_bits == 32 && m->word_bytes == 4 &&
        m->little_endian == 1 && power2(m->stack_alignment);
}
static int model_equal(const XhEngineModel *a, const XhEngineModel *b) {
    return a->byte_bits == b->byte_bits && a->pointer_bytes == b->pointer_bytes &&
        a->scalar_bits == b->scalar_bits && a->word_bytes == b->word_bytes &&
        a->little_endian == b->little_endian && a->stack_alignment == b->stack_alignment;
}
static int width_ok(uint32_t n) { return n == 1 || n == 2 || n == 4 || n == 8; }
XhEngineStatus xh_engine_desc_validate(const XhEngineDesc *d) {
    uint32_t n, k;
    if (!d) return XH_ENGINE_INVALID;
    /* Read only the common prefix before rejecting an old binary descriptor. */
    if (d->api_version != XH_ENGINE_API_VERSION) return XH_ENGINE_UNSUPPORTED;
    if (d->struct_size != sizeof(*d)) return XH_ENGINE_INVALID;
    if (d->ir_version != XH_ENGINE_IR_VERSION || !model_ok(&d->model))
        return XH_ENGINE_UNSUPPORTED;
    if (!d->engine_id || !name_ok(d->name) || !d->open ||
        !d->compile_function || !d->finalize || !d->close)
        return XH_ENGINE_INVALID;
    if (!d->cpu_count || d->cpu_count > XH_ENGINE_MAX_CPUS || !d->cpus ||
        d->format.relocation_count > XH_ENGINE_MAX_RELOC_KINDS ||
        (d->format.relocation_count && !d->format.relocations)) return XH_ENGINE_INVALID;
    if (d->format.kind != XH_ENGINE_FORMAT_RAW &&
        d->format.kind != XH_ENGINE_FORMAT_ELF32_RELA) return XH_ENGINE_UNSUPPORTED;
    if (d->format.object_class != XH_ENGINE_CLASS32 ||
        d->format.endian != XH_ENGINE_ENDIAN_LITTLE) return XH_ENGINE_UNSUPPORTED;
    if (!d->format.machine) return XH_ENGINE_INVALID;
    for (n = 0; n < d->cpu_count; ++n) {
        if (!name_ok(d->cpus[n].cpu_id)) return XH_ENGINE_INVALID;
        if (!model_ok(&d->cpus[n].model) ||
            !model_equal(&d->cpus[n].model, &d->model)) return XH_ENGINE_UNSUPPORTED;
        for (k = 0; k < n; ++k)
            if (same_name(d->cpus[n].cpu_id, d->cpus[k].cpu_id)) return XH_ENGINE_DUPLICATE;
    }
    for (n = 0; n < d->format.relocation_count; ++n) {
        const XhEngineRelocKind *r = &d->format.relocations[n];
        if (!r->kind_id || !width_ok(r->width) ||
            (d->format.kind == XH_ENGINE_FORMAT_ELF32_RELA && r->object_type > 255))
            return XH_ENGINE_INVALID;
        for (k = 0; k < n; ++k)
            if (r->kind_id == d->format.relocations[k].kind_id) return XH_ENGINE_DUPLICATE;
    }
    /* Capability masks may advertise extensions unknown to this host; only
     * requirements of a validated module are tested against these masks. */
    return XH_ENGINE_OK;
}
static int registry_ok(const XhEngineRegistry *r) {
    return r && r->capacity <= XH_ENGINE_MAX_ENGINES &&
        r->count <= r->capacity && (!r->capacity || r->items);
}
XhEngineStatus xh_engine_registry_init(XhEngineRegistry *r,
                                      const XhEngineDesc **storage, uint32_t cap) {
    if (!r || cap > XH_ENGINE_MAX_ENGINES || (cap && !storage)) return XH_ENGINE_INVALID;
    r->items = storage; r->count = 0; r->capacity = cap;
    return XH_ENGINE_OK;
}
XhEngineStatus xh_engine_register(XhEngineRegistry *r, const XhEngineDesc *d) {
    uint32_t n;
    XhEngineStatus status = xh_engine_desc_validate(d);
    if (!registry_ok(r)) return XH_ENGINE_INVALID;
    if (status != XH_ENGINE_OK) return status;
    for (n = 0; n < r->count; ++n) {
        if (!r->items[n]) return XH_ENGINE_INVALID;
        if (r->items[n]->engine_id == d->engine_id || same_name(r->items[n]->name, d->name))
            return XH_ENGINE_DUPLICATE;
    }
    if (r->count == r->capacity) return XH_ENGINE_LIMIT;
    r->items[r->count++] = d;
    return XH_ENGINE_OK;
}
const XhEngineDesc *xh_engine_find_id(const XhEngineRegistry *r, uint32_t id) {
    uint32_t n;
    if (registry_ok(r)) for (n = 0; n < r->count; ++n)
        if (r->items[n] && r->items[n]->engine_id == id) return r->items[n];
    return NULL;
}
const XhEngineDesc *xh_engine_find_name(const XhEngineRegistry *r, const char *name) {
    uint32_t n;
    if (registry_ok(r) && name_ok(name)) for (n = 0; n < r->count; ++n)
        if (r->items[n] && same_name(r->items[n]->name, name)) return r->items[n];
    return NULL;
}

typedef struct Section { uint32_t id, size, type; } Section;
typedef struct Guard {
    const XhEngineSink *sink;
    const XhEngineFormat *format;
    XhEngineLimits limits;
    uint32_t failed, sections, symbols, relocs, extents, bytes;
    Section section[XH_ENGINE_MAX_SECTIONS];
    uint32_t symbol[XH_ENGINE_MAX_SYMBOLS];
    uint32_t reference[XH_ENGINE_MAX_RELOCS];
} Guard;
static const Section *section_find(const Guard *g, uint32_t id) {
    uint32_t n;
    for (n = 0; n < g->sections; ++n) if (g->section[n].id == id) return &g->section[n];
    return NULL;
}
static int symbol_find(const Guard *g, uint32_t id) {
    uint32_t n;
    for (n = 0; n < g->symbols; ++n) if (g->symbol[n] == id) return 1;
    return 0;
}
static int within(const Section *s, uint32_t offset, uint32_t size) {
    return s && offset <= s->size && size <= s->size - offset;
}
static int emit_guard(void *user, const XhEngineEvent *e) {
    Guard *g = (Guard *)user;
    const Section *s;
    uint32_t n;
    const XhEngineRelocKind *reloc = NULL;
    int valid = 0;
    if (g->failed) return -1;
    if (!e) { g->failed = 1; return -1; }
    switch (e->kind) {
    case XH_ENGINE_SECTION:
        valid = e->as.section.id && name_ok(e->as.section.name) &&
            power2(e->as.section.alignment) && e->as.section.alignment <= XH_ENGINE_MAX_ALIGNMENT &&
            (e->as.section.type == XH_ENGINE_SECTION_PROGBITS ||
             e->as.section.type == XH_ENGINE_SECTION_NOBITS) &&
            !(e->as.section.flags & ~(XH_ENGINE_SECTION_ALLOC | XH_ENGINE_SECTION_WRITE | XH_ENGINE_SECTION_EXEC)) &&
            !section_find(g, e->as.section.id) &&
            g->sections < g->limits.sections &&
            e->as.section.size <= g->limits.bytes - g->extents;
        if (valid) {
            g->section[g->sections].id = e->as.section.id;
            g->section[g->sections].type = e->as.section.type;
            g->section[g->sections++].size = e->as.section.size;
            g->extents += e->as.section.size;
        }
        break;
    case XH_ENGINE_BYTES:
        s = section_find(g, e->as.bytes.section_id);
        valid = s && s->type == XH_ENGINE_SECTION_PROGBITS &&
            within(s, e->as.bytes.offset, e->as.bytes.size) &&
            (!e->as.bytes.size || e->as.bytes.data) &&
            e->as.bytes.size <= g->limits.bytes - g->bytes;
        if (valid) g->bytes += e->as.bytes.size;
        break;
    case XH_ENGINE_SYMBOL:
        s = section_find(g, e->as.symbol.section_id);
        valid = e->as.symbol.id && !symbol_find(g, e->as.symbol.id) &&
            g->symbols < g->limits.symbols && name_ok(e->as.symbol.name) &&
            e->as.symbol.binding <= XH_ENGINE_BIND_WEAK &&
            e->as.symbol.visibility <= XH_ENGINE_VIS_HIDDEN &&
            e->as.symbol.type <= XH_ENGINE_SYMBOL_FUNC &&
            (e->as.symbol.section_id || e->as.symbol.binding != XH_ENGINE_BIND_LOCAL) &&
            (e->as.symbol.section_id ? within(s, e->as.symbol.offset, e->as.symbol.size) :
                (!e->as.symbol.offset && !e->as.symbol.size));
        if (valid) g->symbol[g->symbols++] = e->as.symbol.id;
        break;
    case XH_ENGINE_RELOC:
        s = section_find(g, e->as.reloc.section_id);
        for (n = 0; n < g->format->relocation_count; ++n)
            if (g->format->relocations[n].kind_id == e->as.reloc.kind)
                reloc = &g->format->relocations[n];
        valid = s && s->type == XH_ENGINE_SECTION_PROGBITS &&
            e->as.reloc.symbol_id && reloc && e->as.reloc.width == reloc->width &&
            within(s, e->as.reloc.offset, e->as.reloc.width) &&
            g->relocs < g->limits.relocations;
        if (valid) g->reference[g->relocs++] = e->as.reloc.symbol_id;
        break;
    default: break;
    }
    if (!valid || g->sink->emit(g->sink->user, e) != 0) {
        g->failed = 1; return -1;
    }
    return 0;
}
static XhEngineStatus preflight(const XhEngineDesc *d, const XhEngineIrModule *m) {
    uint32_t f, n, needed;
    XhEngineIrStatus ir = xh_engine_ir_validate(m, NULL);
    if (ir == XH_ENGINE_IR_UNSUPPORTED) return XH_ENGINE_UNSUPPORTED;
    if (ir == XH_ENGINE_IR_LIMIT) return XH_ENGINE_LIMIT;
    if (ir != XH_ENGINE_IR_OK) return XH_ENGINE_INVALID;
    if ((m->flags & XH_ENGINE_IR_MODULE_HAS_ENTRY) && !(d->flags & XH_ENGINE_CAP_ENTRY))
        return XH_ENGINE_UNSUPPORTED;
    for (f = 0; f < m->function_count; ++f) {
        const XhEngineIrFunction *fn = &m->functions[f];
        needed = fn->flags & (XH_ENGINE_IR_FUNCTION_IMPORT | XH_ENGINE_IR_FUNCTION_EXPORT);
        if (needed & ~d->flags) return XH_ENGINE_UNSUPPORTED;
        if (!(d->type_mask & XH_ENGINE_BIT(fn->return_type))) return XH_ENGINE_UNSUPPORTED;
        for (n = 0; n < fn->local_count; ++n)
            if (!(d->type_mask & XH_ENGINE_BIT(fn->local_types[n]))) return XH_ENGINE_UNSUPPORTED;
        for (n = 0; n < fn->code_count; ++n) {
            const XhEngineIrInstruction *i = &fn->code[n];
            if (!(d->opcode_mask & XH_ENGINE_BIT(i->opcode)) ||
                !(d->type_mask & XH_ENGINE_BIT(i->type))) return XH_ENGINE_UNSUPPORTED;
            if (i->opcode == XH_ENGINE_IR_BINARY &&
                !(d->binary_mask & XH_ENGINE_BIT(i->operand))) return XH_ENGINE_UNSUPPORTED;
        }
    }
    return XH_ENGINE_OK;
}
XhEngineStatus xh_engine_compile(const XhEngineDesc *d, const XhEngineConfig *c,
                                const XhEngineIrModule *m) {
    XhEngineStatus status = xh_engine_desc_validate(d);
    XhEngineConfig guarded;
    Guard g = {0};
    void *ctx = NULL;
    uint32_t n;
    if (status != XH_ENGINE_OK) return status;
    if (!c) return XH_ENGINE_INVALID;
    if (c->api_version != XH_ENGINE_API_VERSION) return XH_ENGINE_UNSUPPORTED;
    if (c->struct_size != sizeof(*c)) return XH_ENGINE_INVALID;
    if (!model_ok(&c->target_model) ||
        !model_equal(&c->target_model, &d->model) || c->output_profile != XH_ENGINE_OUTPUT_OBJECT ||
        !(d->output_profiles & XH_ENGINE_BIT(c->output_profile))) return XH_ENGINE_UNSUPPORTED;
    if (!name_ok(c->cpu_id) || !c->services.alloc || !c->services.free || !c->services.diag ||
        !c->sink.begin || !c->sink.emit || !c->sink.commit || !c->sink.abort)
        return XH_ENGINE_INVALID;
    for (n = 0; n < d->cpu_count; ++n)
        if (same_name(c->cpu_id, d->cpus[n].cpu_id)) break;
    if (n == d->cpu_count) return XH_ENGINE_UNSUPPORTED;
    g.limits.sections = c->limits.sections ? c->limits.sections : XH_ENGINE_MAX_SECTIONS;
    g.limits.symbols = c->limits.symbols ? c->limits.symbols : XH_ENGINE_MAX_SYMBOLS;
    g.limits.relocations = c->limits.relocations ? c->limits.relocations : XH_ENGINE_MAX_RELOCS;
    g.limits.bytes = c->limits.bytes ? c->limits.bytes : XH_ENGINE_MAX_BYTES;
    if (g.limits.sections > XH_ENGINE_MAX_SECTIONS || g.limits.symbols > XH_ENGINE_MAX_SYMBOLS ||
        g.limits.relocations > XH_ENGINE_MAX_RELOCS || g.limits.bytes > XH_ENGINE_MAX_BYTES)
        return XH_ENGINE_LIMIT;
    status = preflight(d, m);
    if (status != XH_ENGINE_OK) return status;
    if (d->preflight) {
        status = d->preflight(d, c, m);
        switch (status) {
        case XH_ENGINE_OK: break;
        case XH_ENGINE_INVALID: case XH_ENGINE_UNSUPPORTED:
        case XH_ENGINE_LIMIT: case XH_ENGINE_DUPLICATE:
        case XH_ENGINE_FAILED: case XH_ENGINE_SINK_FAILED:
            return status;
        default: return XH_ENGINE_FAILED;
        }
    }
    g.sink = &c->sink;
    g.format = &d->format;
    guarded = *c;
    guarded.sink.user = &g; guarded.sink.emit = emit_guard;
    guarded.sink.begin = NULL; guarded.sink.commit = NULL; guarded.sink.abort = NULL;
    status = XH_ENGINE_SINK_FAILED;
    if (c->sink.begin(c->sink.user) != 0) goto failed;
    status = XH_ENGINE_FAILED;
    if (d->open(d, &guarded, &ctx) != 0 || !ctx) goto failed;
    if (g.failed) { status = XH_ENGINE_SINK_FAILED; goto failed; }
    for (n = 0; n < m->function_count; ++n) {
        if (m->functions[n].flags & XH_ENGINE_IR_FUNCTION_IMPORT) continue;
        if (d->compile_function(ctx, m, &m->functions[n]) != 0) goto failed;
        if (g.failed) { status = XH_ENGINE_SINK_FAILED; goto failed; }
    }
    if (d->finalize(ctx) != 0) goto failed;
    status = XH_ENGINE_SINK_FAILED;
    if (g.failed) goto failed;
    for (n = 0; n < g.relocs; ++n) if (!symbol_find(&g, g.reference[n])) goto failed;
    if (c->sink.commit(c->sink.user) != 0) goto failed;
    g.failed = 1; /* close cannot emit after commit or during cleanup. */
    d->close(ctx, 1);
    return XH_ENGINE_OK;
failed:
    g.failed = 1;
    if (ctx) d->close(ctx, 0);
    c->sink.abort(c->sink.user);
    return status;
}
