/* Compile-only independent SDK ABI oracle. Does not establish a console title's vtable. */
#define CINTERFACE
#include <d3d12.h>
#include <stddef.h>

#include "xruntime_graphics.h"
#define SLOT(method, n)                                                                            \
    _Static_assert(offsetof(ID3D12GraphicsCommandListVtbl, method) == (n) * sizeof(void*), #method)
SLOT(DrawInstanced, 12);
SLOT(DrawIndexedInstanced, 13);
SLOT(IASetPrimitiveTopology, 20);
SLOT(RSSetViewports, 21);
SLOT(RSSetScissorRects, 22);
SLOT(SetPipelineState, 25);
_Static_assert(sizeof(D3D12_PIPELINE_STATE_STREAM_DESC) == 16, "stream desc");
_Static_assert(sizeof(D3D12_BLEND_DESC) == 328, "blend");
_Static_assert(sizeof(D3D12_RASTERIZER_DESC) == 44, "rasterizer");
_Static_assert(sizeof(D3D12_DEPTH_STENCIL_DESC) == 52, "depth");
_Static_assert(sizeof(D3D12_INPUT_ELEMENT_DESC) == 32, "vertex metadata");
_Static_assert(sizeof(D3D12_INPUT_LAYOUT_DESC) == 16, "input layout");
/* This MinGW SDK predates the RT_FORMAT_ARRAY helper. Check its public field widths. */
_Static_assert(sizeof(((D3D12_GRAPHICS_PIPELINE_STATE_DESC*)0)->RTVFormats) + sizeof(UINT) == 36,
               "target format array and count widths");
_Static_assert(sizeof(D3D12_VIEWPORT) == sizeof(XrgViewport), "viewport layout");
_Static_assert(sizeof(D3D12_RECT) == sizeof(XrgScissor), "scissor layout");
_Static_assert(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS == 3, "domain stage tag");
_Static_assert(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS == 4, "hull stage tag");
