// SPDX-License-Identifier: GPL-2.0-only
// SeedSwap's signature patch plugin (plugin/, built with plugin/build.sh), carried in the NRO so that
// plat_signature_plugin_install can put it on the SD card.
    .section .rodata.seedswap_sig_nso, "a"
    .balign 16
    .global seedswap_sig_nso
seedswap_sig_nso:
    .incbin "plugin/seedswap-sig.nso"
    .global seedswap_sig_nso_end
seedswap_sig_nso_end:
