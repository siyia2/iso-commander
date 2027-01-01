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
| Optional (privilege elevation) | `sudo` |
| Optional (Windows writer) | `dosfstools` `ntfsprogs`/`ntfs-3g` `parted` |

<br>

**Supported Operations**
> Mount · Unmount · Copy · Move · Delete · Write to USB · Convert to ISO

**Convert to ISO — Supported Formats (archival — may break emulator compatibility)**
> `.bin` · `.img`  · `.daa` · `.gbi` · `.mdf` · `.nrg` · `.uif` · `.b5i` · `.bwi` · `.cdi` · `.pdi`

### Notes
- Run `isocmd` as a regular user. The interactive menu requests root access through `sudo` for mounting, unmounting and USB writing
- Run the non-interactive `mount`, `umount` and `w2usb` commands as root. They do not request elevation automatically
- ISO files are mounted under `/mnt/ISOs/`
- Converted files are saved to the source image directory
- Config: `~/.config/isocmd/config` — Database: `~/.local/share/isocmd/database/`

> Starting the entire application as root normally uses root's configuration and database.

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
- On-demand privilege elevation for mounting, unmounting and USB writing

🖊️ **Best-in-Class USB Write Engine**
- Automatic ISO detection — custom write method for Windows vs Hybrid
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

## Development

ISO Commander is independently developed and maintained by **Siyia2**, with AI-assisted implementation, refactoring, code review, testing and documentation.
Architectural decisions, feature scope, validation and release management remain under the maintainer's direction.

ISO Commander is considered **feature-complete and production-ready**. Development is limited to practical extensions of existing functionality and bug fixes, prioritizing stability and maintainability.

See [ARCHITECTURE.md](ARCHITECTURE.md) for the source layout and execution flows, [AGENTS.md](AGENTS.md) for AI-assisted development and maintenance guidelines, and [tests/README.md](tests/README.md) for regression testing.

## 🏆 Credits

All ISO Commander converter ports and their shared modules are distributed under **GPL-3.0-or-later**, consistent with the project [LICENSE](LICENSE). Original upstream copyright and license notices are retained. The licenses listed below identify the upstream versions — special thanks to their original authors:

- **mdf2iso**, **b5i2iso**, **cdi2iso** & **pdi2iso** — Salvatore Santagati *(GPL-2.0-or-later)*
- **daa2iso** & **uif2iso** — Luigi Auriemma *(GPL-2.0-or-later)*
- **ccd2iso** — Danny Kurniawan & Kerry Harris *(GPL-2.0-or-later)*
- **nrg2iso** — Grégory Kokanosky *(GPL-3.0-or-later, as of 2021)*

DAA/GBI and UIF use a common dependency-free decompression module.
The shared decompression code incorporates the following GPL-compatible
components, distributed as part of ISO-Commander under GPL-3.0-or-later,
with their original licensing, attribution and public-domain notices preserved:

- **tinflate** — Joergen Ibsen (Jibz) *(Zlib; modified by Luigi Auriemma)*
- **LZMA decoder & x86 BCJ filter** — Igor Pavlov *(public domain)*
