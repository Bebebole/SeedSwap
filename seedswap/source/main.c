// SPDX-License-Identifier: GPL-2.0-only
// SeedSwap for kaiHEN: turns your own game dumps into games that kaiHEN's
// LayeredFS runs in place of a host game (Seedsow Lullaby or another installed
// game), one save per game.
//
// Saves are only ever written for the play user; the users in users.h are
// refused in users.c and again in the platform layer.
#include "compat_game.h"
#include "gfx.h"
#include "platform.h"
#include "ui.h"
#include "util.h"

int main(void) {
    if (!plat_init()) return 1;
    ss_paths_init();
    app_log("SeedSwap %s started", SEEDSWAP_VERSION);
    app_log("files in SD:%s, config.ini and log.txt in SD:%s", SS_ROOT, SS_CONFIG);
    // Nintendo's patcher: copied from the system once, so the patch features work without a PC
    char err[200];
    compat_ensure_patcher(true, err, sizeof(err));
    ui_init();
    while (plat_loop()) {
        if (!ui_input(plat_buttons_down())) break;
        Canvas *c = plat_frame_begin();
        gfx_begin(c);
        ui_draw();
        plat_frame_end();
    }
    ui_exit();
    app_log("SeedSwap closed");
    plat_exit();
    return 0;
}
