[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$UpstreamRoot
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Convert-ToLf([string]$Value) {
    return [regex]::Replace($Value, "\r\n", "\n")
}

function Replace-Unique([string]$Text, [string]$Old, [string]$New, [string]$Name) {
    $oldLf = Convert-ToLf $Old
    $newLf = Convert-ToLf $New
    $count = ([regex]::Matches($Text, [regex]::Escape($oldLf))).Count
    if ($count -ne 1) {
        throw "Expected exactly one $Name patch anchor, found $count. Upstream source changed; refusing an unsafe patch."
    }
    return $Text.Replace($oldLf, $newLf)
}

$sourcePath = Join-Path $UpstreamRoot 'src/video/vid_voodoo_banshee.c'
$renderPath = Join-Path $UpstreamRoot 'src/video/vid_voodoo_render.c'
$codegenPath = Join-Path $UpstreamRoot 'src/include/86box/vid_voodoo_codegen_x86-64.h'
$headerSource = Join-Path $PSScriptRoot 'voodoo_simd_avx2.h'
$headerTarget = Join-Path $UpstreamRoot 'src/video/voodoo_simd_avx2.h'

foreach ($path in @($sourcePath, $renderPath, $codegenPath, $headerSource)) {
    if (-not (Test-Path -LiteralPath $path -PathType Leaf)) {
        throw "Required AVX2 patch input not found: $path"
    }
}

$source = Convert-ToLf ([System.IO.File]::ReadAllText($sourcePath))
$renderSource = Convert-ToLf ([System.IO.File]::ReadAllText($renderPath))
$codegenSource = Convert-ToLf ([System.IO.File]::ReadAllText($codegenPath))
$includeLine = '#include "voodoo_simd_avx2.h"'

$scanoutPatched = $source.Contains($includeLine) -and
    $source.Contains('compaq_voodoo3_rgb565_expand(dst, src, count, alpha)') -and
    $source.Contains('compaq_voodoo3_rgb565_lut(dst, src, count, lut, alpha)') -and
    $source.Contains('compaq_voodoo3_rgb565_lookup(p, vram_p, 64, video_16to32)') -and
    $source.Contains('compaq_voodoo3_overlay_bilinear(dst, line0, line1, count, dudx, y_coeff)') -and
    $source.Contains('compaq_voodoo3_overlay_scale_h(dst, src, count, dudx)')
$jitPatched = $renderSource.Contains('pixel_step_stw_avx2') -and
    $renderSource.Contains('_Alignas(32) int64_t tmu0_s') -and
    $codegenSource.Contains('voodoo_codegen_has_avx2') -and
    $codegenSource.Contains('codegen_ymm_load_state')

if ($scanoutPatched -and $jitPatched) {
    Write-Host 'Compaq Voodoo3 AVX2 scanout and 3D JIT patches are already applied.'
    Copy-Item -LiteralPath $headerSource -Destination $headerTarget -Force
    exit 0
}

if ($source.Contains($includeLine) -or $renderSource.Contains('pixel_step_stw_avx2') -or
    $codegenSource.Contains('voodoo_codegen_has_avx2') -or $codegenSource.Contains('codegen_ymm_load_state')) {
    throw 'A partial AVX2 patch was detected; refusing to accept or extend a mixed upstream state.'
}

# --- Scanout AVX2 kernels ----------------------------------------------------

$includeAnchor = '#include <86box/vid_msp3405d.h>'
if (([regex]::Matches($source, [regex]::Escape($includeAnchor))).Count -ne 1) {
    throw 'Could not uniquely locate the Voodoo include block.'
}
$source = $source.Replace($includeAnchor, $includeAnchor + [char]10 + $includeLine)

$oldExpand = @'
    } else {
        for (int x = 0; x < count; x++) {
            memcpy(&c, &src[x * 2], 2);
            dst[x] = ((c & 0x001f) << 3) | ((c & 0x07e0) << 5) | ((c & 0xf800) << 8) | alpha;
        }
    }
'@
$newExpand = @'
    } else {
        int x = compaq_voodoo3_rgb565_expand(dst, src, count, alpha);
        for (; x < count; x++) {
            memcpy(&c, &src[x * 2], 2);
            dst[x] = ((c & 0x001f) << 3) | ((c & 0x07e0) << 5) | ((c & 0xf800) << 8) | alpha;
        }
    }
'@
$source = Replace-Unique $source $oldExpand $newExpand 'RGB565 expansion'

$oldLookup = @'
            } else {
                for (uint8_t xx = 0; xx < 64; xx++)
                    p[xx] = video_16to32[((const uint16_t *) vram_p)[xx]];
            }
'@
$newLookup = @'
            } else {
                int converted = compaq_voodoo3_rgb565_lookup(p, vram_p, 64, video_16to32);
                for (int xx = converted; xx < 64; xx++)
                    p[xx] = video_16to32[((const uint16_t *) vram_p)[xx]];
            }
'@
$source = Replace-Unique $source $oldLookup $newLookup 'tiled RGB565 palette lookup'

$oldClut = @'
#elif defined(__x86_64__)
        if ((count >= 16) && __builtin_cpu_supports("ssse3"))
            x = banshee_565_to_32_ssse3(dst, src, count, lut, alpha);
#endif
'@
$newClut = @'
#elif defined(__x86_64__)
#    if defined(COMPAQ_VOODOO3_ENABLE_AVX2_CLUT)
        if (count >= 8)
            x = compaq_voodoo3_rgb565_lut(dst, src, count, lut, alpha);
#    endif
        if ((x == 0) && (count >= 16) && __builtin_cpu_supports("ssse3"))
            x = banshee_565_to_32_ssse3(dst, src, count, lut, alpha);
#endif
'@
$source = Replace-Unique $source $oldClut $newClut 'RGB565 CLUT AVX2 dispatch'



$oldOverlay = @'
    uint16_t coeffs[4][64];

    for (int x = 0; x < count; x += 64) {
'@
$newOverlay = @'
    uint16_t coeffs[4][64];

    const int vector_end = compaq_voodoo3_overlay_bilinear(dst, line0, line1, count, dudx, y_coeff);
    if (vector_end > 0) {
        for (int x = vector_end; x < count; x++) {
            const uint32_t pos = (uint32_t)x * dudx;
            const uint32_t index = pos >> 20;
            const uint32_t x_coeff = (pos & 0xfffff) >> 4;
            uint32_t top[2];
            uint32_t bottom[2];
            uint16_t coeff[4];
            uint32_t pixel = 0;

            memcpy(top, &line0[index], sizeof(top));
            memcpy(bottom, &line1[index], sizeof(bottom));
            coeff[0] = ((0x10000 - x_coeff) * (0x10000 - y_coeff)) >> 16;
            coeff[1] = (x_coeff * (0x10000 - y_coeff)) >> 16;
            coeff[2] = ((0x10000 - x_coeff) * y_coeff) >> 16;
            coeff[3] = (x_coeff * y_coeff) >> 16;

            for (int shift = 0; shift < 24; shift += 8) {
                const uint32_t sum =
                    ((top[0] >> shift) & 0xff) * coeff[0] +
                    ((top[1] >> shift) & 0xff) * coeff[1] +
                    ((bottom[0] >> shift) & 0xff) * coeff[2] +
                    ((bottom[1] >> shift) & 0xff) * coeff[3];
                pixel |= (sum >> 16) << shift;
            }
            dst[x] = (y_coeff == 0 && x_coeff == 0) ? (top[0] & 0xffffff) : pixel;
        }
        return;
    }

    for (int x = 0; x < count; x += 64) {
'@
$source = Replace-Unique $source $oldOverlay $newOverlay 'bilinear overlay interpolation'

$oldScale = @'
banshee_overlay_scale_h(uint32_t *restrict dst, const uint32_t *restrict src, const int count, const uint32_t dudx)
{
    uint32_t src_x = 0;

    for (int x = 0; x < count; x++) {
'@
$newScale = @'
banshee_overlay_scale_h(uint32_t *restrict dst, const uint32_t *restrict src, const int count, const uint32_t dudx)
{
    uint32_t src_x = 0;
    const int vector_end = compaq_voodoo3_overlay_scale_h(dst, src, count, dudx);

    if (vector_end > 0) {
        src_x = (uint32_t)vector_end * dudx;
        for (int x = vector_end; x < count; x++) {
            dst[x] = src[src_x >> 20];
            src_x += dudx;
        }
        return;
    }

    for (int x = 0; x < count; x++) {
'@
$source = Replace-Unique $source $oldScale $newScale 'horizontal overlay scaler'

# --- 3D JIT state layout and iterator steps --------------------------------

$oldTmuAlign = @'
    /*Aligned for loads of pairs*/
    _Alignas(16) int64_t tmu0_s;
'@
$newTmuAlign = @'
#if defined(__amd64__) || defined(_M_X64)
    /*Two aligned YMM blocks: S/T pairs, then W pairs plus packed pixel counters.*/
    _Alignas(32) int64_t tmu0_s;
#else
    /* Keep the original ARM64 alignment and layout contract. */
    _Alignas(16) int64_t tmu0_s;
#endif
'@
$renderSource = Replace-Unique $renderSource $oldTmuAlign $newTmuAlign '32-byte TMU iterator alignment'

$oldStepFields = @'
    _Alignas(16) uint32_t pixel_step_rgba[4];
    uint64_t pixel_step_stw[7];
'@
$newStepFields = @'
    _Alignas(16) uint32_t pixel_step_rgba[4];
#if defined(__amd64__) || defined(_M_X64)
    _Alignas(32) uint64_t pixel_step_stw_avx2[8];
#endif
    uint64_t pixel_step_stw[7];
'@
$renderSource = Replace-Unique $renderSource $oldStepFields $newStepFields 'AVX2 packed TMU iterator step array'

$oldStepSignature = @'
voodoo_codegen_pixel_steps(const voodoo_params_t *params, voodoo_state_t *state)
{
    const uint64_t dir = state->xdir > 0 ? 1 : -1;
'@
$newStepSignature = @'
voodoo_codegen_pixel_steps(voodoo_t *voodoo, const voodoo_params_t *params, voodoo_state_t *state)
{
    const uint64_t dir = state->xdir > 0 ? 1 : -1;
#if defined(__amd64__) || defined(_M_X64)
    const int only_tmu0 = (params->textureMode[0] & TEXTUREMODE_LOCAL_MASK) == TEXTUREMODE_LOCAL || !voodoo->dual_tmus;
    const int only_tmu1 = !only_tmu0 && (params->textureMode[0] & TEXTUREMODE_MASK) == TEXTUREMODE_PASSTHROUGH;
    const int tmu_used[2] = { !only_tmu1, !only_tmu0 };
#else
    (void)voodoo;
#endif
'@
$renderSource = Replace-Unique $renderSource $oldStepSignature $newStepSignature 'pixel-step function signature'

$oldStepTail = @'
    state->pixel_step_stw[6]   = params->dWdX * dir;
    state->pixel_step_count[0] = 1;
    state->pixel_step_count[1] = 0; /*texel_count, which nothing reads*/
    state->pixel_step_z        = params->dZdX * (uint32_t) dir;
'@
$newStepTail = @'
    state->pixel_step_stw[6]   = params->dWdX * dir;
    state->pixel_step_count[0] = 1;
    state->pixel_step_count[1] = 0; /*texel_count, which nothing reads*/
    state->pixel_step_z        = params->dZdX * (uint32_t) dir;

#if defined(__amd64__) || defined(_M_X64)
    /* Match the SSE2 path, including unused-TMU and packed-counter behavior. */
    state->pixel_step_stw_avx2[0] = tmu_used[0] ? params->tmu[0].dSdX * dir : 0;
    state->pixel_step_stw_avx2[1] = tmu_used[0] ? params->tmu[0].dTdX * dir : 0;
    state->pixel_step_stw_avx2[2] = tmu_used[1] ? params->tmu[1].dSdX * dir : 0;
    state->pixel_step_stw_avx2[3] = tmu_used[1] ? params->tmu[1].dTdX * dir : 0;
    state->pixel_step_stw_avx2[4] = params->tmu[0].dWdX * dir;
    state->pixel_step_stw_avx2[5] = params->tmu[1].dWdX * dir;
    state->pixel_step_stw_avx2[6] = params->dWdX * dir;
    state->pixel_step_stw_avx2[7] = ((uint64_t)state->pixel_step_count[1] << 32) |
                                     state->pixel_step_count[0];
#endif
'@
$renderSource = Replace-Unique $renderSource $oldStepTail $newStepTail 'packed TMU iterator steps'

$oldStepCall = 'voodoo_codegen_pixel_steps(params, state);'
$newStepCall = 'voodoo_codegen_pixel_steps(voodoo, params, state);'
$renderSource = Replace-Unique $renderSource $oldStepCall $newStepCall 'pixel-step call site'

# --- x64 code generator: runtime AVX2 path ---------------------------------

$oldCodegenGlobal = 'static int next_block_to_write[4] = { 0, 0 };'
$newCodegenGlobal = @'
static int next_block_to_write[4] = { 0, 0 };

/* Set once at initialization; JIT blocks contain AVX2 only on capable hosts. */
static int voodoo_codegen_has_avx2 = 0;

/* Per-TMU perspective rounding additions/removals for the YMM S/T state. */
static _Alignas(32) const uint64_t voodoo_stw_round_avx2[2][4] = {
    { UINT64_C(0x2000), UINT64_C(0x2000), 0, 0 },
    { 0, 0, UINT64_C(0x2000), UINT64_C(0x2000) }
};
static _Alignas(32) const uint64_t voodoo_stw_unround_avx2[2][4] = {
    { UINT64_C(0xffffffffffffe000), UINT64_C(0xffffffffffffe000), 0, 0 },
    { 0, 0, UINT64_C(0xffffffffffffe000), UINT64_C(0xffffffffffffe000) }
};
'@
$codegenSource = Replace-Unique $codegenSource $oldCodegenGlobal $newCodegenGlobal 'AVX2 codegen runtime flag'

$oldWinSaved = 'static const int voodoo_win64_xmm_saved[] = { 6, 7, 8, 9, 10, 11, 12 };'
$newWinSaved = 'static const int voodoo_win64_xmm_saved[] = { 6, 7, 8, 9, 10, 11, 12, 13, 14 };'
$codegenSource = Replace-Unique $codegenSource $oldWinSaved $newWinSaved 'Windows JIT preserved XMM register list'

$oldXmmHelper = @'
static inline int
codegen_xmm_state(uint8_t *code_block, int block_pos, int prefix, int opcode, int xmm, int offset)
{
    addbyte(prefix);
    addbyte(0x44);
    addbyte(0x0f);
    addbyte(opcode);
    addbyte(0x87 | ((xmm & 7) << 3));
    addlong(offset);

    return block_pos;
}
'@
$newXmmHelper = @'
static inline int
codegen_xmm_state(uint8_t *code_block, int block_pos, int prefix, int opcode, int xmm, int offset)
{
    addbyte(prefix);
    addbyte(0x44);
    addbyte(0x0f);
    addbyte(opcode);
    addbyte(0x87 | ((xmm & 7) << 3));
    addlong(offset);

    return block_pos;
}

/* Emit VEX.256 memory operations using RDI = state and R10 = alookup. */
static inline int
codegen_ymm_load_state(uint8_t *code_block, int block_pos, int ymm, int offset)
{
    addbyte(0xc4); addbyte(0x61); addbyte(0x7e); addbyte(0x6f);
    addbyte(0x87 | ((ymm & 7) << 3));
    addlong(offset);
    return block_pos;
}

static inline int
codegen_ymm_store_state(uint8_t *code_block, int block_pos, int ymm, int offset)
{
    addbyte(0xc4); addbyte(0x61); addbyte(0x7e); addbyte(0x7f);
    addbyte(0x87 | ((ymm & 7) << 3));
    addlong(offset);
    return block_pos;
}

static inline int
codegen_ymm_add_state(uint8_t *code_block, int block_pos, int ymm, int offset)
{
    addbyte(0xc4); addbyte(0x61);
    addbyte(0x05 | ((~ymm & 0x0f) << 3)); /*VPADDQ ymm, ymm, [RDI+offset]*/
    addbyte(0xd4);
    addbyte(0x87 | ((ymm & 7) << 3));
    addlong(offset);
    return block_pos;
}

static inline int
codegen_ymm_add_const(uint8_t *code_block, int block_pos, int ymm, int offset)
{
    addbyte(0xc4); addbyte(0x41);
    addbyte(0x05 | ((~ymm & 0x0f) << 3)); /*VPADDQ ymm, ymm, [R10+constant]*/
    addbyte(0xd4);
    addbyte(0x82 | ((ymm & 7) << 3));
    addlong(offset);
    return block_pos;
}
'@
$codegenSource = Replace-Unique $codegenSource $oldXmmHelper $newXmmHelper 'YMM code-emission helpers'

$oldWinPrologue = @'
    /* This code uses XMM6 to XMM12, which the Windows x64 ABI makes
       the caller's: keep them for it. 0x78 bytes have room for the seven
       and keep RSP 16-byte aligned after the eight pushes. */
    addbyte(0x48); /*SUB RSP, 0x78*/
    addbyte(0x83);
    addbyte(0xec);
    addbyte(0x78);
    for (int i = 0; i < (int) (sizeof(voodoo_win64_xmm_saved) / sizeof(voodoo_win64_xmm_saved[0])); i++) {
'@
$newWinPrologue = @'
    /* Preserve XMM6-XMM12 for SSE2 plus XMM13-XMM14 for the AVX2 YMM state. */
    const int xmm_saved_count = voodoo_codegen_has_avx2 ? 9 : 7;
    const int xmm_stack_size = voodoo_codegen_has_avx2 ? 0x98 : 0x78;
    addbyte(0x48); /*SUB RSP, imm32: 0x78 or 0x98*/
    addbyte(0x81);
    addbyte(0xec);
    addlong(xmm_stack_size);
    for (int i = 0; i < xmm_saved_count; i++) {
'@
$codegenSource = Replace-Unique $codegenSource $oldWinPrologue $newWinPrologue 'Win64 JIT stack prologue'

$oldWinSaveLoop = @'
        int xmm = voodoo_win64_xmm_saved[i];

        addbyte(0xf3); /*MOVDQU [RSP+i*16], XMMn*/
        if (xmm >= 8)
            addbyte(0x44);
        addbyte(0x0f);
        addbyte(0x7f);
        addbyte(0x44 | ((xmm & 7) << 3));
        addbyte(0x24);
        addbyte(i * 16);
    }
'@
$newWinSaveLoop = @'
        int xmm = voodoo_win64_xmm_saved[i];

        addbyte(0xf3); /*MOVDQU [RSP+slot], XMMn*/
        if (xmm >= 8)
            addbyte(0x44);
        addbyte(0x0f);
        addbyte(0x7f);
        if (i < 8) {
            /* Slots 0..7 fit a signed disp8 (0..112). */
            addbyte(0x44 | ((xmm & 7) << 3));
            addbyte(0x24);
            addbyte(i * 16);
        } else {
            /* Slot 8 is +128, so it requires a disp32 encoding. */
            addbyte(0x84 | ((xmm & 7) << 3));
            addbyte(0x24);
            addlong(i * 16);
        }
    }
'@
$codegenSource = Replace-Unique $codegenSource $oldWinSaveLoop $newWinSaveLoop 'Win64 XMM save slots'

$oldWinRestoreLoop = @'
    for (int i = 0; i < (int) (sizeof(voodoo_win64_xmm_saved) / sizeof(voodoo_win64_xmm_saved[0])); i++) {
        int xmm = voodoo_win64_xmm_saved[i];

        addbyte(0xf3); /*MOVDQU XMMn, [RSP+i*16]*/
        if (xmm >= 8)
            addbyte(0x44);
        addbyte(0x0f);
        addbyte(0x6f);
        addbyte(0x44 | ((xmm & 7) << 3));
        addbyte(0x24);
        addbyte(i * 16);
    }
'@
$newWinRestoreLoop = @'
    for (int i = 0; i < xmm_saved_count; i++) {
        int xmm = voodoo_win64_xmm_saved[i];

        addbyte(0xf3); /*MOVDQU XMMn, [RSP+slot]*/
        if (xmm >= 8)
            addbyte(0x44);
        addbyte(0x0f);
        addbyte(0x6f);
        if (i < 8) {
            /* Slots 0..7 fit a signed disp8 (0..112). */
            addbyte(0x44 | ((xmm & 7) << 3));
            addbyte(0x24);
            addbyte(i * 16);
        } else {
            /* Slot 8 is +128, so it requires a disp32 encoding. */
            addbyte(0x84 | ((xmm & 7) << 3));
            addbyte(0x24);
            addlong(i * 16);
        }
    }
'@
$codegenSource = Replace-Unique $codegenSource $oldWinRestoreLoop $newWinRestoreLoop 'Win64 XMM restore slots'

$oldWinStackRelease = @'
    addbyte(0x48); /*ADD RSP, 0x78*/
    addbyte(0x83);
    addbyte(0xc4);
    addbyte(0x78);
'@
$newWinStackRelease = @'
    addbyte(0x48); /*ADD RSP, imm32: 0x78 or 0x98*/
    addbyte(0x81);
    addbyte(0xc4);
    addlong(xmm_stack_size);
'@
$codegenSource = Replace-Unique $codegenSource $oldWinStackRelease $newWinStackRelease 'Win64 JIT stack release'

$oldWinVzero = @'
#endif

    addbyte(0x41); /*POP R15*/
'@
$newWinVzero = @'
#endif
    if (voodoo_codegen_has_avx2) {
        addbyte(0xc5); /*VZEROUPPER before returning to legacy SSE code*/
        addbyte(0xf8);
        addbyte(0x77);
    }

    addbyte(0x41); /*POP R15*/
'@
$codegenSource = Replace-Unique $codegenSource $oldWinVzero $newWinVzero 'Win64 JIT epilogue VZEROUPPER'

$oldInitialLoads = @'
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 8, offsetof(voodoo_state_t, ib)); /*MOVDQU XMM8, state->ib*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 9, offsetof(voodoo_state_t, tmu0_s)); /*MOVDQU XMM9, state->tmu0_s*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 10, offsetof(voodoo_state_t, tmu1_s)); /*MOVDQU XMM10, state->tmu1_s*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 11, offsetof(voodoo_state_t, tmu0_w)); /*MOVDQU XMM11, state->tmu0_w*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 12, offsetof(voodoo_state_t, w)); /*MOVDQU XMM12, state->w*/
    /*S and T of the units with perspective correction have the rounding of their shift added while the loop runs*/
    for (int tmu = 0; tmu < 2; tmu++) {
        if (!tmu_used[tmu] || !(params->textureMode[tmu] & 1))
            continue;
        addbyte(0x66); /*PADDQ XMM9 or XMM10, xmm_stw_round*/
        addbyte(0x45);
        addbyte(0x0f);
        addbyte(0xd4);
        addbyte(0x8a + (tmu << 3));
        addlong(VOODOO_CONST(&xmm_stw_round));
        /*MOVDQU state->tmu_s, XMM9 or XMM10*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9 + tmu, tmu ? offsetof(voodoo_state_t, tmu1_s) : offsetof(voodoo_state_t, tmu0_s));
    }
'@
$newInitialLoads = @'
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 8, offsetof(voodoo_state_t, ib)); /*MOVDQU XMM8, state->ib*/
    if (voodoo_codegen_has_avx2) {
        block_pos = codegen_ymm_load_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));
        /* S/T of perspective-corrected units need the same initial rounding as the SSE2 path. */
        for (int tmu = 0; tmu < 2; tmu++) {
            if (tmu_used[tmu] && (params->textureMode[tmu] & 1))
                block_pos = codegen_ymm_add_const(code_block, block_pos, 13,
                                                   VOODOO_CONST(voodoo_stw_round_avx2[tmu]));
        }
        block_pos = codegen_ymm_store_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));
        /* Do not carry dirty YMM upper halves into the legacy SSE2 pixel body. */
        addbyte(0xc5); addbyte(0xf8); addbyte(0x77); /*VZEROUPPER*/
    } else {
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 9, offsetof(voodoo_state_t, tmu0_s)); /*MOVDQU XMM9, state->tmu0_s*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 10, offsetof(voodoo_state_t, tmu1_s)); /*MOVDQU XMM10, state->tmu1_s*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 11, offsetof(voodoo_state_t, tmu0_w)); /*MOVDQU XMM11, state->tmu0_w*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x6f, 12, offsetof(voodoo_state_t, w)); /*MOVDQU XMM12, state->w*/
        /*S and T of the units with perspective correction have the rounding of their shift added while the loop runs*/
        for (int tmu = 0; tmu < 2; tmu++) {
            if (!tmu_used[tmu] || !(params->textureMode[tmu] & 1))
                continue;
            addbyte(0x66); /*PADDQ XMM9 or XMM10, xmm_stw_round*/
            addbyte(0x45);
            addbyte(0x0f);
            addbyte(0xd4);
            addbyte(0x8a + (tmu << 3));
            addlong(VOODOO_CONST(&xmm_stw_round));
            /*MOVDQU state->tmu_s, XMM9 or XMM10*/
            block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9 + tmu, tmu ? offsetof(voodoo_state_t, tmu1_s) : offsetof(voodoo_state_t, tmu0_s));
        }
    }
'@
$codegenSource = Replace-Unique $codegenSource $oldInitialLoads $newInitialLoads 'AVX2 initial TMU state loads'

$oldJitUpdates = @'
    if (tmu_used[0]) {
        block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 9, offsetof(voodoo_state_t, pixel_step_stw[0])); /*PADDQ XMM9, state->pixel_step_stw[0]*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9, offsetof(voodoo_state_t, tmu0_s)); /*MOVDQU state->tmu0_s, XMM9*/
    }
    if (tmu_used[1]) {
        block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 10, offsetof(voodoo_state_t, pixel_step_stw[2])); /*PADDQ XMM10, state->pixel_step_stw[2]*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 10, offsetof(voodoo_state_t, tmu1_s)); /*MOVDQU state->tmu1_s, XMM10*/
    }
    block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 11, offsetof(voodoo_state_t, pixel_step_stw[4])); /*PADDQ XMM11, state->pixel_step_stw[4]*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 11, offsetof(voodoo_state_t, tmu0_w)); /*MOVDQU state->tmu0_w, XMM11*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 12, offsetof(voodoo_state_t, pixel_step_stw[6])); /*PADDQ XMM12, state->pixel_step_stw[6]*/
    block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 12, offsetof(voodoo_state_t, w)); /*MOVDQU state->w, XMM12*/
'@
$newJitUpdates = @'
    if (voodoo_codegen_has_avx2) {
        /*
         * Reload the iterators for this pixel, apply two 256-bit additions,
         * and write them back. VZEROUPPER is required before the next pixel's
         * legacy SSE2 shading instructions; this avoids repeated AVX/SSE
         * transition penalties and avoids depending on YMM upper-half state.
         */
        block_pos = codegen_ymm_load_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));
        block_pos = codegen_ymm_add_state(code_block, block_pos, 13, offsetof(voodoo_state_t, pixel_step_stw_avx2));
        block_pos = codegen_ymm_store_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));

        block_pos = codegen_ymm_load_state(code_block, block_pos, 14, offsetof(voodoo_state_t, tmu0_w));
        block_pos = codegen_ymm_add_state(code_block, block_pos, 14, offsetof(voodoo_state_t, pixel_step_stw_avx2) + 4 * sizeof(uint64_t));
        block_pos = codegen_ymm_store_state(code_block, block_pos, 14, offsetof(voodoo_state_t, tmu0_w));

        addbyte(0xc5); addbyte(0xf8); addbyte(0x77); /*VZEROUPPER*/
    } else {
        if (tmu_used[0]) {
            block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 9, offsetof(voodoo_state_t, pixel_step_stw[0])); /*PADDQ XMM9, state->pixel_step_stw[0]*/
            block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9, offsetof(voodoo_state_t, tmu0_s)); /*MOVDQU state->tmu0_s, XMM9*/
        }
        if (tmu_used[1]) {
            block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 10, offsetof(voodoo_state_t, pixel_step_stw[2])); /*PADDQ XMM10, state->pixel_step_stw[2]*/
            block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 10, offsetof(voodoo_state_t, tmu1_s)); /*MOVDQU state->tmu1_s, XMM10*/
        }
        block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 11, offsetof(voodoo_state_t, pixel_step_stw[4])); /*PADDQ XMM11, state->pixel_step_stw[4]*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 11, offsetof(voodoo_state_t, tmu0_w)); /*MOVDQU state->tmu0_w, XMM11*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0x66, 0xd4, 12, offsetof(voodoo_state_t, pixel_step_stw[6])); /*PADDQ XMM12, state->pixel_step_stw[6]*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 12, offsetof(voodoo_state_t, w)); /*MOVDQU state->w, XMM12*/
    }
'@
$codegenSource = Replace-Unique $codegenSource $oldJitUpdates $newJitUpdates 'AVX2 per-pixel TMU iterator update'

$oldJitUnround = @'
    for (int tmu = 0; tmu < 2; tmu++) {
        if (!tmu_used[tmu] || !(params->textureMode[tmu] & 1))
            continue;
        addbyte(0x66); /*PSUBQ XMM9 or XMM10, xmm_stw_round*/
        addbyte(0x45);
        addbyte(0x0f);
        addbyte(0xfb);
        addbyte(0x8a + (tmu << 3));
        addlong(VOODOO_CONST(&xmm_stw_round));
        /*MOVDQU state->tmu_s, XMM9 or XMM10*/
        block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9 + tmu, tmu ? offsetof(voodoo_state_t, tmu1_s) : offsetof(voodoo_state_t, tmu0_s));
    }
'@
$newJitUnround = @'
    if (voodoo_codegen_has_avx2) {
        block_pos = codegen_ymm_load_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));
        for (int tmu = 0; tmu < 2; tmu++) {
            if (tmu_used[tmu] && (params->textureMode[tmu] & 1))
                block_pos = codegen_ymm_add_const(code_block, block_pos, 13,
                                                   VOODOO_CONST(voodoo_stw_unround_avx2[tmu]));
        }
        block_pos = codegen_ymm_store_state(code_block, block_pos, 13, offsetof(voodoo_state_t, tmu0_s));
        addbyte(0xc5); addbyte(0xf8); addbyte(0x77); /*VZEROUPPER*/
    } else {
        for (int tmu = 0; tmu < 2; tmu++) {
            if (!tmu_used[tmu] || !(params->textureMode[tmu] & 1))
                continue;
            addbyte(0x66); /*PSUBQ XMM9 or XMM10, xmm_stw_round*/
            addbyte(0x45);
            addbyte(0x0f);
            addbyte(0xfb);
            addbyte(0x8a + (tmu << 3));
            addlong(VOODOO_CONST(&xmm_stw_round));
            /*MOVDQU state->tmu_s, XMM9 or XMM10*/
            block_pos = codegen_xmm_state(code_block, block_pos, 0xf3, 0x7f, 9 + tmu, tmu ? offsetof(voodoo_state_t, tmu1_s) : offsetof(voodoo_state_t, tmu0_s));
        }
    }
'@
$codegenSource = Replace-Unique $codegenSource $oldJitUnround $newJitUnround 'AVX2 TMU perspective rounding restoration'

$oldInit = @'
voodoo_codegen_init(voodoo_t *voodoo)
{
    voodoo->codegen_data = plat_mmap(sizeof(voodoo_x86_data_t) * BLOCK_NUM * 4, 1, NULL);
'@
$newInit = @'
voodoo_codegen_init(voodoo_t *voodoo)
{
#if defined(__GNUC__) || defined(__clang__)
    __builtin_cpu_init();
    voodoo_codegen_has_avx2 = __builtin_cpu_supports("avx2") != 0;
#else
    voodoo_codegen_has_avx2 = 0;
#endif
    voodoo->codegen_data = plat_mmap(sizeof(voodoo_x86_data_t) * BLOCK_NUM * 4, 1, NULL);
'@
$codegenSource = Replace-Unique $codegenSource $oldInit $newInit 'AVX2 runtime CPU detection'

$oldEpilogue = @'
    addbyte(0x48); /*ADD RSP, 0x78*/
    addbyte(0x83);
    addbyte(0xc4);
    addbyte(0x78);
#endif

    addbyte(0x41); /*POP R15*/
'@
$newEpilogue = @'
    addbyte(0x48); /*ADD RSP, xmm_stack_size*/
    addbyte(0x83);
    addbyte(0xc4);
    addbyte(xmm_stack_size);
#endif
    if (voodoo_codegen_has_avx2) {
        addbyte(0xc5); /*VZEROUPPER before returning to legacy SSE code*/
        addbyte(0xf8);
        addbyte(0x77);
    }

    addbyte(0x41); /*POP R15*/
'@
$codegenSource = Replace-Unique $codegenSource $oldEpilogue $newEpilogue 'Win64 JIT epilogue and AVX upper-state cleanup'

# --- Write all three patched upstream files ---------------------------------

Copy-Item -LiteralPath $headerSource -Destination $headerTarget -Force
[System.IO.File]::WriteAllText($sourcePath, $source, [System.Text.UTF8Encoding]::new($false))
[System.IO.File]::WriteAllText($renderPath, $renderSource, [System.Text.UTF8Encoding]::new($false))
[System.IO.File]::WriteAllText($codegenPath, $codegenSource, [System.Text.UTF8Encoding]::new($false))

Write-Host 'Applied Compaq Voodoo3 AVX2 scanout kernels and 3D JIT iterator updates.'
Write-Host 'The SSE2 JIT path remains the runtime fallback on CPUs without AVX2.'
