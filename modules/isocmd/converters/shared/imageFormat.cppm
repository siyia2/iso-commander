// SPDX-License-Identifier: GPL-3.0-or-later

export module isocmd.converters.shared.imageFormat;

import std;

export extern "C++" {

/// One conversion backend; aliases such as GBI and BWI share their backend.
enum class ImageFormat { Ccd, Mdf, Nrg, Daa, Uif, B5i, Cdi, Pdi };

/// Interactive format keys; the historical fallback is CCD.
inline ImageFormat imageFormatForKey(std::string_view key) {
    if (key == "mdf") return ImageFormat::Mdf;
    if (key == "nrg") return ImageFormat::Nrg;
    if (key == "daa") return ImageFormat::Daa;
    if (key == "uif") return ImageFormat::Uif;
    if (key == "b5i") return ImageFormat::B5i;
    if (key == "cdi") return ImageFormat::Cdi;
    if (key == "pdi") return ImageFormat::Pdi;
    return ImageFormat::Ccd;
}

} // extern "C++"
