# seedswap-sig

SeedSwap's signature patch plugin for kaiHEN 20261201.1 and newer. kaiHEN starts it from
`SD:/kaihen/plugins/seedswap-sig.nso`; SeedSwap puts it there when Add to HOME needs it.

It patches FS with libkaihen's `kaihen/patch.h`. That needs FS's process handle. SeedSwap gets it from HEN
(`henGetFilesystemProcess`, kaiHEN 20261201.1 and newer) and gives the plugin a copy each time it starts. The
plugin doesn't ask HEN itself: that goes through RO, and RO and HEN can end up waiting for each other, which
hangs the console. So after each kaiHEN start, open SeedSwap once before starting games from HOME.

What it changes (found by bytes, `source/sig.c`):

- FS opens NCAs whose header fails its fixed-key signature check.
- A Switch 2 program's save mounts without a signed block in its extra data.
- When SeedSwap marked a program NCA's header (`SIGCMD_CV_*` in `source/sigcmd.h`), FS gives Loader the
  signature and header hash in the mark (a host game's, or the dump's original) instead of the header's own.
  Loader always checks them against the key in `main.npdm`.
- A Switch 2 game dumped in the Switch 1 format opens as Switch 2 content.

The last two run as small programs in unused gaps of FS's code.

Files: `SD:/kaihen/config/seedswap-sig.txt` (`on`/`off`, set by SeedSwap),
`SD:/kaihen/seedswap-sig-status.txt` (what it did, and where FS's process came from).

Build: `bash plugin/build.sh` in `seedswap/`, with Docker and the ounce-devkit image (`../README.md`). It
downloads libkaihen from kaiHEN's 20261201.1 release and checks it. SeedSwap's build includes the
`seedswap-sig.nso` it makes.
