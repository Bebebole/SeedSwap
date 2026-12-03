// SPDX-License-Identifier: GPL-2.0-only
// A .nup dump (nup.h) as a small package Add to HOME (home.h) can install: an .nsp with three NCAs stored in
// clear, as NSP Box makes them from an emulator snapshot. The Program NCA holds the newest tree's code as it is
// and a RomFS with one small file, the Control NCA a made-up control.nacp (the .nup's name) and a plain icon,
// the Meta NCA the content list. The game's files are not in it: an installed game reads them from its library
// copy, which kaiHEN's LayeredFS serves once the game is a host and that copy is switched in.
#pragma once
#include <stdbool.h>
#include <stddef.h>

#include "stage.h"
#include "util.h"

// NUPKG_DIR (util.h): SS_ROOT/home-build

// Builds SD:/seedswap/home-build/<title id>.nsp from the .nup; out_path gets that path. The caller deletes the
// file when it is done with it. False with a sentence in err (nothing is left on the card).
// name, publisher and icon (a JPEG) for the HOME entry: NULL/"" for the dump's name, publisher and SeedSwap's own
// icon.
bool nupkg_build(const char *nup_path, const char *name, const char *publisher, const uint8_t *icon, size_t icon_size,
                 char *out_path, size_t outn, ProgressFn cb, char *err, size_t errn);
// A Control NCA in clear, made as nupkg_build makes its own, holding the files f (control.nacp, the icons) in its
// RomFS root, for program id: *out (malloc'd) is the whole NCA, its header in clear. False: not enough memory.
bool nupkg_control_nca(const StagePfsFile *f, int n, uint64_t id, uint8_t **out, size_t *size);
