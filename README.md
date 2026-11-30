# iso-commander
Mount ISOs, convert images, write bootable USB drives — done right

![Demo](preview/iso-commander-preview.gif)

## Getting Started

### Installation

1. **Arch Linux (AUR)** — `yay -S iso-commander` or `yay -S iso-commander-bin`
2. **Static Binary** — Download from the [latest release](https://github.com/siyia2/iso-commander/releases)
3. **Source** — `make` (requires GCC 15+)

### Dependencies

| Platform | Packages |
|--------|----------|
| Arch | `util-linux` |
| Debian | `libmount-dev` `libblkid-dev` |
| Optional (Windows writer) |`dosfstools` `ntfsprogs`/`ntfs-3g` `parted` |

<br>

**Supported Operations**
> Mount · Unmount · Copy · Move · Delete · Write to USB · Convert to ISO

**Convert to ISO — Supported Formats (archival only — breaks emulator compatibility)**
> `.bin` · `.img` · `.ccd` · `.daa` · `.gbi` · `.mdf` · `.nrg` · `.uif` · `.b5i` · `.bwi` · `.cdi` · `.pdi`

### Notes
- Root access is required for `mount`, `umount`, and `write` operations. Run with `sudo isocmd`
- ISO files are mounted under `/mnt/ISOs/`
- Converted files are saved to the source ISO's directory
- Encryption support has been intentionally omitted from DAA/GBI and UIF conversion
- UIF conversion supports ISO data images only, with DEFLATE or LZMA (including x86 BCJ filtering); non-ISO UIF images are not supported
- B5I/BWI conversion supports legacy BlindWrite Mode 1 data-sector layouts (2352/2448 bytes)
- CDI conversion supports single-track ISO data images in the original 2048/2352/2368/2448-byte sector layouts with a 150-sector pregap; recognized CDI footers delimit the data area
- PDI conversion supports Pinnacle InstantCopy cooked 2048-byte and raw 2352-byte Mode 1 data images with a 304-byte header
- B5I/BWI, CDI and PDI conversions do not preserve audio tracks, CUE sheets or multisession layouts
- NRG conversion supports single-track cooked data images; raw and multitrack layouts are not supported
- Config: `/root/.config/isocmd/config` — Database: `/root/.local/share/isocmd/database/`

> Non-root equivalents use `~/.config/isocmd/` and `~/.local/share/isocmd/` respectively

## Features

⚡ **High-Performance Architecture**
- Single self-contained executable binary
- Native C++ — no Python runtime, no shell wrappers
- Multithreaded, lock-free processing — scales from 1 to 10,000 ISO files

💾 **Smart ISO Management**
- Persistent database with atomic writes
- Minimized disk thrashing and optimized file access
- Optional automatic imports to database

🖥️ **Terminal Interface**
- Tab completion, pagination, and command history
- Real-time progress tracking and non-interactive mode
- Built-in theme engine with full RGB color support

🖊️ **Best-in-Class USB Write Engine**
- Automatic ISO detection — custom write method for Windows, raw sector copy for hybrid ISOs
- No wimlib, no file splitting — `install.wim` routed to NTFS natively
- Dynamic NTFS driver selection — `NTFSPLUS` is preferred for best performance

## USB Boot Mode Support

| ISO Type         | Write Method      | BIOS | UEFI | CRC-64 |
|------------------|-------------------|:----:|:----:|:------:|
| Windows < 10     | Unsupported       | ✗    | ✗    | ✗      |
| Windows 10/11    | GPT + FAT32 + NTFS | ✗    | ✓    | ◇      |
| Windows 10/11 PE | GPT + FAT32       | ✗    | ✓    | ◇      |
| Hybrid           | Raw Sector Copy   | ✓ *  | ✓ *  | ◇      |

> \* Boot compatibility depends on the source ISO\
> ◇ Optional readback verification

## 🏆 Credits

The following conversion tools were ported — special thanks to their original authors:

- **mdf2iso**, **b5i2iso**, **cdi2iso** & **pdi2iso** — Salvatore Santagati *(GPL-2.0-or-later)*
- **nrg2iso** — Grégory Kokanosky *(GPL-3.0-or-later, as of 2021)*
- **ccd2iso** — Danny Kurniawan & Kerry Harris *(GPL-2.0-or-later)*
- **daa2iso** & **uif2iso** — Luigi Auriemma *(GPL-2.0-or-later)*
