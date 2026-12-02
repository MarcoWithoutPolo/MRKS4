#pragma once
// Render state of a draw, decoded from the GFX7 context registers (stage G3).
//
// Register offsets, fields and enum values are from the Linux amdgpu headers gfx_7_2_d.h,
// gfx_7_2_sh_mask.h and gfx_7_2_enum.h (facts only).

#include <cstdint>
#include <string>
#include <vector>

namespace ps4::gnm {

namespace reg {
inline constexpr uint32_t kDbStencilClear = 0xA00A, kDbDepthClear = 0xA00B, kDbStencilInfo = 0xA011;
// DB_DEPTH_BOUNDS_MIN / MAX (floats): with DB_DEPTH_CONTROL.DEPTH_BOUNDS_ENABLE (bit 3), a
// pixel whose stored depth lies outside [min, max] is discarded.
inline constexpr uint32_t kDbDepthBoundsMin = 0xA008, kDbDepthBoundsMax = 0xA009;
inline constexpr uint32_t kDbStencilReadBase = 0xA013, kDbStencilWriteBase = 0xA015;
inline constexpr uint32_t kDbStencilControl = 0xA10B, kDbStencilRefMask = 0xA10C, kDbStencilRefMaskBf = 0xA10D;
inline constexpr uint32_t kDbHtileDataBase = 0xA005;  // 256-byte units
inline constexpr uint32_t kDbRenderControl = 0xA000, kDbDepthView = 0xA002, kDbZInfo = 0xA010, kDbZReadBase = 0xA012,
                          kDbZWriteBase = 0xA014, kDbDepthSize = 0xA016;
inline constexpr uint32_t kPaScScreenScissorTl = 0xA00C, kPaScScreenScissorBr = 0xA00D;
inline constexpr uint32_t kPaScWindowOffset = 0xA080, kPaScWindowScissorTl = 0xA081, kPaScWindowScissorBr = 0xA082;
inline constexpr uint32_t kCbTargetMask = 0xA08E, kCbShaderMask = 0xA08F;
inline constexpr uint32_t kPaScGenericScissorTl = 0xA090, kPaScGenericScissorBr = 0xA091;
inline constexpr uint32_t kPaScVportScissor0Tl = 0xA094, kPaScVportScissor0Br = 0xA095;
inline constexpr uint32_t kPaScModeCntl0 = 0xA292;
inline constexpr uint32_t kCbBlendRed = 0xA105;  // + GREEN, BLUE, ALPHA
inline constexpr uint32_t kPaClVportXscale = 0xA10F;  // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
inline constexpr uint32_t kSpiVsOutConfig = 0xA1B1, kSpiPsInputEna = 0xA1B3, kSpiPsInputAddr = 0xA1B4;
inline constexpr uint32_t kSpiShaderPosFormat = 0xA1C3, kSpiShaderZFormat = 0xA1C4, kSpiShaderColFormat = 0xA1C5;
inline constexpr uint32_t kCbBlend0Control = 0xA1E0;  // one per target
inline constexpr uint32_t kDbDepthControl = 0xA200, kCbColorControl = 0xA202, kDbShaderControl = 0xA203;
inline constexpr uint32_t kPaClClipCntl = 0xA204, kPaSuScModeCntl = 0xA205, kPaClVteCntl = 0xA206, kPaClVsOutCntl = 0xA207;
// PA_SU_POLY_OFFSET_DB_FMT_CNTL, then CLAMP, FRONT_SCALE, FRONT_OFFSET, BACK_SCALE, BACK_OFFSET.
inline constexpr uint32_t kPaSuPolyOffsetDbFmtCntl = 0xA2DE, kPaSuPolyOffsetClamp = 0xA2DF;
inline constexpr uint32_t kCbColor0Base = 0xA318;  // BASE, PITCH, SLICE, VIEW, INFO, ATTRIB; next target +0xF
inline constexpr uint32_t kCbColorStride = 0xF;
inline constexpr uint32_t kVgtPrimitiveType = 0xC242;
}  // namespace reg

// VGT_DI_PRIM_TYPE.
inline constexpr uint32_t kPrimPointList = 1, kPrimLineList = 2, kPrimLineStrip = 3, kPrimTriList = 4, kPrimTriFan = 5,
                          kPrimTriStrip = 6, kPrimPatch = 9, kPrimRectList = 0x11, kPrimQuadList = 0x13;

struct ColorTarget {
    uint64_t address = 0;   // CB_COLORn_BASE << 8
    uint32_t pitch = 0;     // pixels: (PITCH.TILE_MAX + 1) * 8
    uint32_t height = 0;    // pixels: (SLICE.TILE_MAX + 1) * 64 / pitch
    uint32_t format = 0;    // INFO.FORMAT (ColorFormat)
    uint32_t number = 0;    // INFO.NUMBER_TYPE (SurfaceNumber)
    uint32_t swap = 0;      // INFO.COMP_SWAP (SurfaceSwap)
    uint32_t tile_index = 0;  // ATTRIB.TILE_MODE_INDEX
    uint32_t blend = 0;     // CB_BLENDn_CONTROL
    uint32_t slice = 0;     // VIEW.SLICE_START (`address` is that slice's: color_slice_address)
};

struct RenderState {
    uint32_t primitive = 0;
    uint32_t target_mask = 0;  // CB_TARGET_MASK: 4 bits per target
    ColorTarget targets[8];
    float viewport[6] = {};    // x scale, x offset, y scale, y offset, z scale, z offset
    uint32_t vte = 0;          // PA_CL_VTE_CNTL
    uint32_t mode = 0;         // PA_SU_SC_MODE_CNTL (culling, face, polygon offset enables)
    // PA_CL_CLIP_CNTL: CLIP_DISABLE bit 16, DX_CLIP_SPACE_DEF bit 19 (clip z from 0, else from
    // -w), ZCLIP_NEAR_DISABLE bit 26, ZCLIP_FAR_DISABLE bit 27 (Linux amdgpu sid.h).
    uint32_t clip_control = 0;
    uint32_t poly_offset_format = 0;  // PA_SU_POLY_OFFSET_DB_FMT_CNTL
    float poly_offset[5] = {};        // clamp, front scale, front offset, back scale, back offset
    uint32_t depth_control = 0;  // DB_DEPTH_CONTROL
    uint32_t z_info = 0;
    uint64_t htile = 0;  // DB_HTILE_DATA_BASE, when DB_Z_INFO.TILE_SURFACE_ENABLE (bit 29) is set
    uint32_t color_control = 0;
    uint32_t col_format = 0;   // SPI_SHADER_COL_FORMAT
    uint32_t ps_input_ena = 0, ps_input_addr = 0;  // SPI_PS_INPUT_ENA / _ADDR
    uint32_t screen_scissor[2] = {};  // TL, BR
    // PA_SC_WINDOW_OFFSET, the window, generic and viewport 0 scissors (TL, BR) and
    // PA_SC_MODE_CNTL_0 (see scissor_rect in ps4/gnm_raster.h).
    uint32_t window_offset = 0, window_scissor[2] = {}, generic_scissor[2] = {}, vport_scissor[2] = {}, sc_mode_cntl_0 = 0;
    // Depth: DB_Z_INFO FORMAT [1:0] (Z_16 1, Z_24 2, Z_32_FLOAT 3), bases << 8, DB_DEPTH_SIZE
    // PITCH_TILE_MAX [10:0] and HEIGHT_TILE_MAX [21:11] in 8-pixel units.
    uint32_t z_format = 0;
    uint64_t z_read = 0, z_write = 0;
    uint32_t depth_pitch = 0, depth_height = 0;
    uint32_t render_control = 0;  // DB_RENDER_CONTROL: DEPTH_CLEAR_ENABLE bit 0, STENCIL_CLEAR_ENABLE bit 1
    float depth_clear = 1.0f;     // DB_DEPTH_CLEAR
    float depth_bounds[2] = {0.0f, 1.0f};  // DB_DEPTH_BOUNDS_MIN, _MAX
    uint32_t stencil_format = 0;  // DB_STENCIL_INFO FORMAT bit 0
    // Stencil: bases << 8; DB_STENCIL_CONTROL (fail, z-pass, z-fail ops [3:0] [7:4] [11:8],
    // back faces [15:12] [19:16] [23:20]; StencilOp); DB_STENCILREFMASK(_BF): test value
    // [7:0], mask [15:8], write mask [23:16], op value [31:24]. DB_DEPTH_CONTROL holds the
    // enable (bit 0), back-face enable (bit 7) and functions [10:8] / [22:20].
    uint64_t stencil_read = 0, stencil_write = 0;
    uint32_t stencil_control = 0, stencil_ref = 0, stencil_ref_bf = 0;
    uint32_t stencil_clear = 0;  // DB_STENCIL_CLEAR [7:0]
};

RenderState decode_render_state(const std::vector<uint32_t>& regs);
/// One line describing the state (for PS4RL_TRACE_DRAWS).
std::string describe(const RenderState& s);

}  // namespace ps4::gnm
