# VitaRSX

Clean-room **MIT-licensed** PlayStation 3 **RSX (NV47)** graphics runtime, DMA push-buffer (FIFO) processor, texture transcoder, NV47 VP/FP shader decompiler, and **VitaGXM** backend for PlayStation Vita.

Zero SCE headers, zero proprietary binaries, and zero extra PS Vita plugins required at runtime.

## Features

- **NV47/RSX FIFO Command Processor (`vitarsx_fifo.h`)**: Parses big-endian DMA packets (incrementing, non-incrementing, `JUMP`, `CALL`/`RETURN`, `NOP`), maintains a 1 MiB-granularity EA↔IO memory page table (`vrsx_map_io_memory`), and dispatches clear/draw/semaphore/reference hooks.
- **Zero-Waste RSX Texture Pipeline (`vitarsx_tex.h`)**:
  - Native **DXT1 / DXT3 / DXT5** block pass-through directly to SGX543MP4+ (`4×–8×` CDRAM savings, zero CPU decompression).
  - NV47 2D Morton Z-curve unswizzler (`vrsx_tex_unswizzle_2d`).
  - NEON-accelerated big-endian `A8R8G8B8` → `RGBA8`, plus `R5G6B5`, `A1R5G5B5`, `A4R4G4B4`, `R5G5B5A1`, `B8`, `G8B8`, and `FP16` (`W16Z16Y16X16F`) decoding.
  - Automatic `2×2` box-filter downscaler (`max_tex_dim = 512` default) so PS3 256 MiB GDDR3 texture budgets fit inside PS Vita's 128 MiB CDRAM.
- **NV47 VP/FP Microcode Analyzer & Vita Cg Decompiler (`vitarsx_shader.h`)**:
  - Decodes 128-bit NV47 Vertex Program VLIW instructions and halfword-swapped Fragment Program instructions.
  - Generates canonical 64-bit FNV-1a program hashes and portable Vita Cg source (`vrsx_vp_decompile_cg`, `vrsx_fp_decompile_cg`) with lookup/miss callbacks for offline `VitaBakeRT` `.vgxb` banks and `VitaLens` miss dumps.
- **Offline Host CLI (`tools/vrsx_decompile.py`)**: Inspects raw RSX VP/FP binary dumps on PC.

## Build & Test

```bash
# Host unit tests (Linux/WSL)
cmake -S . -B build-host -DVITARSX_HOST_ONLY=ON -DCMAKE_BUILD_TYPE=Release
cmake --build build-host -j
ctest --test-dir build-host --output-on-failure

# PS Vita cross-build & install (requires VitaGXM in $VITASDK/arm-vita-eabi)
cmake -S . -B build-vita \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_INSTALL_PREFIX="$VITASDK/arm-vita-eabi"
cmake --build build-vita -j
cmake --install build-vita
```

## License

MIT — Copyright (c) 2026 Sophie (`hypnomalice`).
