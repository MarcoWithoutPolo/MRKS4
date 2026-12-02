// Render state of a draw (see render_state.hpp).

#include "render_state.hpp"

#include "ps4/gnm_raster.h"

#include <cstdio>
#include <cstring>

namespace ps4::gnm {

RenderState decode_render_state(const std::vector<uint32_t>& regs) {
    RenderState s;
    s.primitive = regs[reg::kVgtPrimitiveType] & 0x3Fu;
    s.target_mask = regs[reg::kCbTargetMask];
    for (uint32_t t = 0; t < 8; ++t) {
        const uint32_t base = reg::kCbColor0Base + t * reg::kCbColorStride;
        ColorTarget& c = s.targets[t];
        c.address = static_cast<uint64_t>(regs[base]) << 8;
        c.pitch = ((regs[base + 1] & 0x7FFu) + 1) * 8;
        const uint64_t slice_pixels = (static_cast<uint64_t>(regs[base + 2] & 0x3FFFFFu) + 1) * 64;
        c.height = static_cast<uint32_t>(slice_pixels / c.pitch);
        const uint32_t info = regs[base + 4];
        c.format = (info >> 2) & 0x1Fu;
        c.number = (info >> 8) & 7u;
        c.swap = (info >> 11) & 3u;
        c.tile_index = regs[base + 5] & 0x1Fu;
        c.blend = regs[reg::kCbBlend0Control + t];
        // CB_COLORn_VIEW.SLICE_START [10:0]: a draw into slice n of an array or cube target
        // writes the surface n slices on (each SLICE.TILE_MAX + 1 tiles of 8x8): kept as a
        // target of its own at that address (cube views assemble the six; see the renderer).
        c.slice = regs[base + 3] & 0x7FFu;
        c.address = color_slice_address(c.address, c.slice, regs[base + 2], c.format);
    }
    for (int i = 0; i < 6; ++i) std::memcpy(&s.viewport[i], &regs[reg::kPaClVportXscale + i], 4);
    s.vte = regs[reg::kPaClVteCntl];
    s.mode = regs[reg::kPaSuScModeCntl];
    s.clip_control = regs[reg::kPaClClipCntl];
    s.poly_offset_format = regs[reg::kPaSuPolyOffsetDbFmtCntl];
    for (int i = 0; i < 5; ++i) std::memcpy(&s.poly_offset[i], &regs[reg::kPaSuPolyOffsetClamp + i], 4);
    s.depth_control = regs[reg::kDbDepthControl];
    s.z_info = regs[reg::kDbZInfo];
    s.htile = (s.z_info & (1u << 29)) != 0 ? static_cast<uint64_t>(regs[reg::kDbHtileDataBase]) << 8 : 0;
    s.color_control = regs[reg::kCbColorControl];
    s.col_format = regs[reg::kSpiShaderColFormat];
    s.ps_input_ena = regs[reg::kSpiPsInputEna];
    s.ps_input_addr = regs[reg::kSpiPsInputAddr];
    s.screen_scissor[0] = regs[reg::kPaScScreenScissorTl];
    s.screen_scissor[1] = regs[reg::kPaScScreenScissorBr];
    s.window_offset = regs[reg::kPaScWindowOffset];
    s.window_scissor[0] = regs[reg::kPaScWindowScissorTl];
    s.window_scissor[1] = regs[reg::kPaScWindowScissorBr];
    s.generic_scissor[0] = regs[reg::kPaScGenericScissorTl];
    s.generic_scissor[1] = regs[reg::kPaScGenericScissorBr];
    s.vport_scissor[0] = regs[reg::kPaScVportScissor0Tl];
    s.vport_scissor[1] = regs[reg::kPaScVportScissor0Br];
    s.sc_mode_cntl_0 = regs[reg::kPaScModeCntl0];
    s.z_format = s.z_info & 3u;
    s.z_read = static_cast<uint64_t>(regs[reg::kDbZReadBase]) << 8;
    s.z_write = static_cast<uint64_t>(regs[reg::kDbZWriteBase]) << 8;
    const uint32_t size = regs[reg::kDbDepthSize];
    s.depth_pitch = ((size & 0x7FFu) + 1) * 8;
    s.depth_height = (((size >> 11) & 0x7FFu) + 1) * 8;
    s.render_control = regs[reg::kDbRenderControl];
    std::memcpy(&s.depth_clear, &regs[reg::kDbDepthClear], 4);
    std::memcpy(&s.depth_bounds[0], &regs[reg::kDbDepthBoundsMin], 4);
    std::memcpy(&s.depth_bounds[1], &regs[reg::kDbDepthBoundsMax], 4);
    s.stencil_format = regs[reg::kDbStencilInfo] & 1u;
    s.stencil_read = static_cast<uint64_t>(regs[reg::kDbStencilReadBase]) << 8;
    s.stencil_write = static_cast<uint64_t>(regs[reg::kDbStencilWriteBase]) << 8;
    s.stencil_control = regs[reg::kDbStencilControl];
    s.stencil_ref = regs[reg::kDbStencilRefMask];
    s.stencil_ref_bf = regs[reg::kDbStencilRefMaskBf];
    s.stencil_clear = regs[reg::kDbStencilClear] & 0xFFu;
    return s;
}

std::string describe(const RenderState& s) {
    char b[900];
    const ColorTarget& c = s.targets[0];
    std::snprintf(b, sizeof b,
                  "prim 0x%x ps_in 0x%x/0x%x mask 0x%x rt0 0x%llx %ux%u fmt %u num %u swap %u tile %u slice %u blend 0x%08x col_fmt 0x%x "
                  "vp [%g %g %g %g %g %g] vte 0x%x mode 0x%x depth 0x%x stencil 0x%x ref 0x%x/0x%x z_info 0x%x z 0x%llx bounds %g %g color_ctl 0x%x "
                  "poly_offset fmt 0x%x clamp %g front %g %g back %g %g scissor screen %08x %08x offset %08x window %08x %08x generic %08x %08x vport %08x %08x mode0 %08x clip 0x%x",
                  s.primitive, s.ps_input_ena, s.ps_input_addr, s.target_mask, static_cast<unsigned long long>(c.address), c.pitch, c.height, c.format,
                  c.number, c.swap, c.tile_index, c.slice, c.blend, s.col_format, s.viewport[0], s.viewport[1], s.viewport[2],
                  s.viewport[3], s.viewport[4], s.viewport[5], s.vte, s.mode, s.depth_control, s.stencil_control, s.stencil_ref,
                  s.stencil_ref_bf, s.z_info, static_cast<unsigned long long>(s.z_write), s.depth_bounds[0], s.depth_bounds[1], s.color_control,
                  s.poly_offset_format, s.poly_offset[0], s.poly_offset[1], s.poly_offset[2], s.poly_offset[3], s.poly_offset[4],
                  s.screen_scissor[0], s.screen_scissor[1], s.window_offset, s.window_scissor[0], s.window_scissor[1], s.generic_scissor[0],
                  s.generic_scissor[1], s.vport_scissor[0], s.vport_scissor[1], s.sc_mode_cntl_0, s.clip_control);
    return b;
}

}  // namespace ps4::gnm
