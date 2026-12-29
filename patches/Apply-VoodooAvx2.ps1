[CmdletBinding()]
param(
    [Parameter(Mandatory = $true)]
    [string]$UpstreamRoot
)

Set-StrictMode -Version Latest
$ErrorActionPreference = 'Stop'

function Convert-ToLf([string]$Value) {
    return $Value.Replace("`r`n", "`n")
}

$sourcePath = Join-Path $UpstreamRoot 'src/video/vid_voodoo_banshee.c'
$headerSource = Join-Path $PSScriptRoot 'voodoo_simd_avx2.h'
$headerTarget = Join-Path $UpstreamRoot 'src/video/voodoo_simd_avx2.h'

if (-not (Test-Path -LiteralPath $sourcePath -PathType Leaf)) {
    throw "Upstream Voodoo source not found: $sourcePath"
}
if (-not (Test-Path -LiteralPath $headerSource -PathType Leaf)) {
    throw "AVX2 kernel header not found: $headerSource"
}

$source = Convert-ToLf ([System.IO.File]::ReadAllText($sourcePath))
$includeLine = '#include "voodoo_simd_avx2.h"'
if ($source.Contains($includeLine)) {
    if (-not $source.Contains('compaq_voodoo3_rgb565_expand(dst, src, count, alpha)') -or
        -not $source.Contains('compaq_voodoo3_rgb565_lookup(p, vram_p, 64, video_16to32)') -or
        -not $source.Contains('compaq_voodoo3_overlay_bilinear(dst, line0, line1, count, dudx, y_coeff)') -or
        -not $source.Contains('compaq_voodoo3_overlay_scale_h(dst, src, count, dudx)')) {
        throw 'A partial AVX2 patch was detected; refusing to accept the source as already patched.'
    }
    Write-Host 'Compaq AVX2 scanout patch is already applied and both call sites are present.'
    Copy-Item -LiteralPath $headerSource -Destination $headerTarget -Force
    exit 0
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

$includeAnchor = '#include <86box/vid_msp3405d.h>'
if (([regex]::Matches($source, [regex]::Escape($includeAnchor))).Count -ne 1) {
    throw 'Could not uniquely locate the Voodoo include block.'
}
$source = $source.Replace($includeAnchor, "$includeAnchor`n$includeLine")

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

Copy-Item -LiteralPath $headerSource -Destination $headerTarget -Force
[System.IO.File]::WriteAllText($sourcePath, $source, [System.Text.UTF8Encoding]::new($false))
Write-Host 'Applied Compaq Voodoo3 AVX2 scanout kernels.'
Write-Host '3D JIT and guest-visible hardware semantics were not modified.'
