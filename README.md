# Compaq 3dfx Voodoo3 3500 AGP for 86Box (Windows)

This repository packages a Windows build and installation workflow for the **Compaq Voodoo3 3500 AGP** variant using the user-supplied `V3_3500_AGP_SD_2.15.05_Compaq.rom`.

## Hardware and emulator implementation

The current upstream 86Box source already contains a native device variant:

- UI device: `3dfx Voodoo3 3500 AGP`
- Variant: `Compaq Voodoo3 3500 TV`
- Internal BIOS key: `compaq_voodoo3_3500_agp`
- ROM path expected by 86Box: `roms/video/voodoo/V3_3500_AGP_SD_2.15.05_Compaq.rom`
- PCI subsystem identity programmed by the emulator: vendor `121A`, device `124F` (`SUBSYS_124F121A`)

This is not a software renderer or a generic VGA substitute. It uses 86Box's existing Voodoo3/Banshee hardware model, including its 2D/3D engine, PCI/AGP integration, framebuffer and texture memory, FIFO, and rendering worker threads.

The Compaq profile is distinct from the tuner-equipped retail 3500 variants; it represents the Compaq no-tuner board profile while retaining the Voodoo3 3500 AGP graphics engine. Upstream implementation: [86Box/86Box](https://github.com/86Box/86Box), file `src/video/vid_voodoo_banshee.c`.

## ROM handling

The ROM is intentionally **not committed** to this public repository. It is copyrighted firmware; keep and use your own lawful copy.

The supplied image was inspected as follows:

- File size: 65,536 bytes (64 KiB)
- SHA-256: `d5568e3f22c7c08ed817a46f70ee6bb255ea9d6f9948505592f06243b36e9cdb`
- First option-ROM signature: `55 AA`
- First image length from its header: 40,960 bytes
- Checksum over that first image: zero modulo 256

## Windows installation

1. Build or download the Windows x64 86Box package (the workflow in this repository builds the current upstream source).
2. Keep the ROM file at a known location on your Windows PC.
3. Run PowerShell:

   ```powershell
   Set-ExecutionPolicy -Scope Process Bypass
   .\scripts\Install-CompaqVoodoo3.ps1 -RomPath "C:\Path\V3_3500_AGP_SD_2.15.05_Compaq.rom" -RomRoot "$env:LOCALAPPDATA\86Box\roms"
   ```

   The script verifies the exact ROM hash and option-ROM header before installing it into `%LOCALAPPDATA%\86Box\roms\video\voodoo\`. You can instead pass the VM-specific `roms` directory or the `roms` directory beside `86Box.exe` if that is the search root your machine uses.

4. In 86Box, open **Settings → Video**:
   - Select **3dfx Voodoo3 3500 AGP**.
   - Open **Configure**.
   - Set **Variant** to **Compaq Voodoo3 3500 TV**.
   - Enable **Dynamic Recompiler**.
   - Set **Render threads** according to the host CPU (the recommendation is documented below).

## Performance profile

The card model is a 16 MiB SDRAM Voodoo3 3500-class device. The emulator's render-thread option divides rendering work across host threads; it does not make guest CPU execution multi-core.

Recommended starting points from the 86Box display documentation:

| Host logical cores | Voodoo render threads |
|---:|---:|
| 2 | 1 |
| 4 | 2 |
| 6–8 | 4 |
| 10+ | 4 |

Use the dynamic recompiler. Bilinear filtering and dithering are image-quality choices; disable them only if you explicitly prefer speed over the original output characteristics.

## Windows build

GitHub Actions builds the upstream 86Box source on the GitHub-hosted `windows-2022` runner using MSYS2 UCRT64, CMake, Ninja, and the Qt 6 GUI. The resulting package is uploaded as a workflow artifact. The workflow does not use a self-hosted runner.

## Validation status

- ROM identity, size, SHA-256, header-declared image length, and first-image checksum: inspected.
- Upstream Compaq variant registration and PCI subsystem ID: inspected.
- Windows build: performed by GitHub Actions; see the workflow run and its artifact.
- Guest POST, Windows driver installation, Glide/Direct3D tests, TV-out, and long-duration rendering: must be verified in a running 86Box build with the required guest OS and drivers. No successful runtime test is claimed until those tests have actually run.

## References

- [86Box source](https://github.com/86Box/86Box)
- [86Box PCI device API](https://86box.readthedocs.io/en/v5.0/dev/api/pci.html)
- [86Box display and Voodoo render-thread settings](https://86box.readthedocs.io/en/v6.0/settings/display.html)
- [Compaq Voodoo3 3500 TV-OUT hardware reference](https://hw-museum.cz/vga/52/compaq-voodoo3-3500-tv-out)
