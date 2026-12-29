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
        -not $source.Contains('compaq_voodoo3_rgb565_lookup(p, vram_p, 64, video_16to32)')) {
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

Copy-Item -LiteralPath $headerSource -Destination $headerTarget -Force
[System.IO.File]::WriteAllText($sourcePath, $source, [System.Text.UTF8Encoding]::new($false))
Write-Host 'Applied Compaq Voodoo3 AVX2 scanout kernels.'
Write-Host '3D JIT and guest-visible hardware semantics were not modified.'
