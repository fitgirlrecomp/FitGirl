/* Independently packed public D3D12 pipeline stream. No runtime private PSO descriptor ABI. */
#include "dxil_fragment.h"
#include "dxil_vertex.h"
#include "dxil_vertex_resource.h"
static const unsigned char stream_pso_iid[16] = {0xf3, 0x30, 0x5a, 0x76, 0x24, 0xf6, 0x6f, 0x4c,
                                                 0xa8, 0x28, 0xac, 0xe9, 0x48, 0x62, 0x24, 0x45};
static const unsigned char stream_root_iid[16] = {0x66, 0x6b, 0x4a, 0xc5, 0xdf, 0x72, 0xe8, 0x4e,
                                                  0x8b, 0xe5, 0xa9, 0x46, 0xa1, 0x42, 0x92, 0x14};
static void emit(unsigned char* bytes, unsigned* at, unsigned tag, const void* data, unsigned size,
                 unsigned align) {
    memcpy(bytes + *at, &tag, 4);
    *at = (*at + 4 + align - 1) & ~(align - 1);
    memcpy(bytes + *at, data, size);
    *at = (*at + size + 7) & ~7;
}
static int make_stream(object* dev, object* root, const XrgPipelineDesc* d, void** out,
                       unsigned control) {
    unsigned long long storage[256] = {0};
    unsigned char* bytes = (void*)storage;
    unsigned at = 0;
    struct {
        const void* code;
        unsigned long long size;
    } vs = {dxil_vs, sizeof dxil_vs}, ps = {dxil_ps, sizeof dxil_ps};
    if (control == 1) {
        vs.code = dxil_ps;
        vs.size = sizeof dxil_ps;
        ps.code = dxil_vs;
        ps.size = sizeof dxil_vs;
    }
    if (control == 4) {
        vs.code = dxil_vs_resource;
        vs.size = sizeof dxil_vs_resource;
    }
    emit(bytes, &at, 0, &root, 8, 8);
    emit(bytes, &at, 1, &vs, 16, 8);
    emit(bytes, &at, 2, &ps, 16, 8);
    unsigned blend[82] = {0};
    blend[2] = d->blend_enable;
    blend[4] = d->src_blend == 6 ? 5 : 2;
    blend[5] = d->dst_blend == 7 ? 6 : 1;
    blend[6] = 1;
    blend[7] = 1;
    blend[8] = 2;
    blend[9] = 1;
    ((unsigned char*)blend)[44] = 15;
    emit(bytes, &at, 8, blend, sizeof blend, 4);
    unsigned raster[11] = {3, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0};
    emit(bytes, &at, 10, raster, sizeof raster, 4);
    unsigned depth[13] = {d->depth_test, d->depth_write, d->depth_compare + 1};
    emit(bytes, &at, 11, depth, sizeof depth, 4);
    struct element {
        const char* name;
        unsigned index, format, slot, offset, classification, step;
    } elements[] = {{"POSITION", 0, 16, 0, 0, 0, 0}, {"TEXCOORD", 0, 16, 0, 8, 0, 0}};
    if (control == 3)
        elements[1].name = "COLOR";
    struct {
        const void* data;
        unsigned count;
    } layout = {elements, 2};
    emit(bytes, &at, 12, &layout, sizeof layout, 8);
    unsigned topology = 3;
    emit(bytes, &at, 14, &topology, 4, 4);
    unsigned formats[9] = {28, 0, 0, 0, 0, 0, 0, 0, 1};
    emit(bytes, &at, 15, formats, sizeof formats, 4);
    unsigned format = 40;
    emit(bytes, &at, 16, &format, 4, 4);
    unsigned samples[2] = {1, 0};
    emit(bytes, &at, 17, samples, 8, 4);
    struct {
        unsigned long long size;
        const void* data;
    } stream = {control == 2 ? at - 1 : at, bytes};
    return ((int (*)(object*, const void*, const void*, void**))dev->vtable[86])(
        dev, &stream, stream_pso_iid, out);
}
