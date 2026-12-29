# Compaq 3dfx Voodoo3 3500 AGP for 86Box (Windows)

This repository produces a Windows x64 86Box package for the **Compaq Voodoo3 3500 AGP** profile and applies a separately maintained AVX2 scanout optimization layer. The user's V3_3500_AGP_SD_2.15.05_Compaq.rom remains external and is verified by the installer.

## Hardware profile

The compatibility baseline contains the native device profile:

- UI device: 3dfx Voodoo3 3500 AGP
- Variant: Compaq Voodoo3 3500 TV
- Internal BIOS key: compaq_voodoo3_3500_agp
- ROM path: roms/video/voodoo/V3_3500_AGP_SD_2.15.05_Compaq.rom
- PCI subsystem identity: vendor 121A, device 124F (SUBSYS_124F121A)
- Framebuffer profile: 16 MiB SDRAM Voodoo3 3500-class device

The Compaq profile represents the no-tuner board variant. The package retains the established PCI/AGP, register, FIFO, VGA compatibility and 3D hardware behavior as the compatibility baseline; it does not replace those guest-visible hardware semantics with a generic VGA card.

## Package-owned improvements

This repository does not blindly follow a moving upstream branch. It pins 86Box to the immutable revision:

1489f06a74c58a7e3d15dde90370349bb117bd15

A version-checked PowerShell patch applies our own kernels to the upstream Banshee scanout source. The patch aborts if its source anchors are missing or ambiguous rather than silently patching a different implementation.

### AVX2 scanout paths

- RGB565 to 32-bit palette conversion uses eight-pixel AVX2 gathers.
- RGB565 direct channel expansion uses eight-pixel AVX2 integer operations.
- RGB565 CLUT conversion has an experimental three-gather AVX2 kernel that reconstructs the blue, green and red table components for eight pixels at a time.
- The CLUT AVX2 kernel remains opt-in behind COMPAQ_VOODOO3_ENABLE_AVX2_CLUT. The normal build keeps the existing SSSE3 implementation as the active CLUT path until Windows measurements demonstrate a repeatable advantage.
- Bilinear video-overlay interpolation processes eight output pixels at a time with AVX2 gathers and integer multiply/accumulate operations.
- Horizontal overlay scaling uses AVX2 gathers to select eight source pixels per vector batch.
- The overlay kernel preserves the original 16-bit coefficient truncation, 32-bit product wrap and exact integer-coordinate special case.
- Unaligned source/destination pointers and non-multiple-of-eight tails are supported.
- Runtime CPU detection selects AVX2 only when supported. Otherwise the existing SSSE3 path or scalar implementation handles the pixels.
- The executable is **not** globally compiled with -mavx2; AVX2 instructions are isolated in target-specific functions, preserving startup compatibility with older x64 CPUs.

The x64 3D JIT remains on the original SSE2 implementation. A separate AVX2 iterator prototype and a generated Win64 machine-code test are kept in the test suite, but they are **not inserted into the emulator's JIT**. The prototype exposed a correctness constraint: the legacy pixel shader consumes the live XMM9-XMM12 iterator registers between iterations. Updating only the backing memory with YMM13/YMM14 does not preserve those live register values. The safe next step is a batched/VEX-coded shader path that vectorizes iterator advancement and the consuming texture/depth/color operations together; until that exists, the production JIT stays SSE2. The executable is not globally compiled with -mavx2, and the existing x64 code remains compatible with AVX2-capable and older processors.

### Correctness tests and measurement

tests/voodoo_simd_test.c checks all 65,536 RGB565 values against scalar reference results, multiple alpha values, unaligned addresses and vector-tail lengths. The overlay tests compare AVX2 against the upstream scalar interpolation/scaler across multiple source steps, vertical coefficients, row widths and exact-pixel corner cases. The standalone 3D iterator helper is compared against scalar 64-bit wraparound over 100,000 deterministic randomized cases, including packed pixel-counter carry behavior. On Windows x64 AVX2 hosts, CI also emits and executes a standalone Win64 AVX2 iterator prototype block to check YMM13/14 VEX encodings, R10-relative constants, VZEROUPPER and the +128-byte XMM14 save/restore encoding; this prototype is not part of the production JIT. Its SSE2-versus-AVX2 microbenchmark models per-pixel state reloads, memory reads and VZEROUPPER. For RGB565 CLUT conversion, CI compares all 65,536 values against both scalar reference output and a copy of the upstream SSSE3 algorithm, then benchmarks scalar, SSSE3 and AVX2 triple-gather paths. The AVX2 CLUT kernel is tested but not enabled by default. Windows CI runs the AVX2-enabled test build and a second build with AVX2 forcibly disabled, verifying baseline fallback dispatch. The AVX2-enabled run prints scanout, overlay and iterator microbenchmarks. These measurements are diagnostic and do not establish whole-game speedup. The production 3D JIT remains unchanged until the complete consuming shader path can be vectorized and verified.

## ROM handling

The ROM is intentionally **not committed** to this public repository. Keep and use your own lawful copy.

The supplied image was inspected as follows:

- File size: 65,536 bytes (64 KiB)
- SHA-256: d5568e3f22c7c08ed817a46f70ee6bb255ea9d6f9948505592f06243b36e9cdb
- First option-ROM signature: 55 AA
- First image length from its header: 40,960 bytes
- Checksum over that first image: zero modulo 256

The installer verifies the complete file hash, file size, option-ROM header and first-image checksum before copying the file to the ROM search path.

## Windows installation

1. Build or download the Windows x64 package from the GitHub Actions artifact.
2. Keep your ROM file at a known location.
3. Run PowerShell from the extracted package or repository:

   ~~~powershell
   Set-ExecutionPolicy -Scope Process Bypass
   .\scripts\Install-CompaqVoodoo3.ps1 -RomPath "C:\Path\V3_3500_AGP_SD_2.15.05_Compaq.rom" -RomRoot "$env:LOCALAPPDATA\86Box\roms"
   ~~~

   The script installs the image into %LOCALAPPDATA%\86Box\roms\video\voodoo\. You can instead pass the VM-specific roms directory or the roms directory beside 86Box.exe if that is the search root used by your installation.

4. In 86Box, open **Settings → Video**:
   - Select **3dfx Voodoo3 3500 AGP**.
   - Open **Configure**.
   - Set **Variant** to **Compaq Voodoo3 3500 TV**.
   - Enable **Dynamic Recompiler**.
   - Set **Render threads** based on the host CPU.

## Performance profile

The render-thread option distributes rendering work; it does not make guest CPU execution multi-core. Start with the following values, then measure frame pacing and CPU use in the actual guest workload:

| Host logical cores | Voodoo render threads |
|---:|---:|
| 2 | 1 |
| 4 | 2 |
| 6–8 | 4 |
| 10+ | 4 |

Keep bilinear filtering and dithering enabled when image fidelity matters. Disable them only as an explicit speed-versus-image-quality choice.

## Windows build and CI

GitHub Actions uses the GitHub-hosted windows-2022 runner, MSYS2 UCRT64, GCC, CMake, Ninja and Qt 6. The workflow:

1. Checks out the package repository and the pinned 86Box revision.
2. Verifies the Compaq hardware profile exists.
3. Applies the package-owned AVX2 patch.
4. Runs AVX2 and forced-scalar parity checks, including the 3D iterator parity test, then scanout, overlay and JIT-iterator microbenchmarks.
5. Builds and uploads the Windows x64 Release package.

No self-hosted runner is configured.

## Validation status

- ROM identity, size, SHA-256, option-ROM signature, declared image length and first-image checksum: inspected.
- Compaq device registration and PCI subsystem identity: inspected in the pinned upstream source.
- AVX2 implementation and exhaustive RGB565 reference tests: added to the package branch; Windows CI result is authoritative.
- Full Windows package build, guest POST, Windows guest-driver installation, Glide/Direct3D, TV-out, compatibility and long-duration stability: still require successful CI and runtime testing. No guest runtime success is claimed before those tests have actually run.

## References

- [86Box source](https://github.com/86Box/86Box)
- [86Box PCI device API](https://86box.readthedocs.io/en/v5.0/dev/api/pci.html)
- [86Box display and Voodoo render-thread settings](https://86box.readthedocs.io/en/v6.0/settings/display.html)
- [Compaq Voodoo3 3500 TV-OUT hardware reference](https://hw-museum.cz/vga/52/compaq-voodoo3-3500-tv-out)
