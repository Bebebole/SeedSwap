# The loader's install image

`../sd/kaihen/ml/install/` holds the install image. Its `runtime.bin`, `gateway.bin` and
`context.bin` are built from [SebaaMG/ns2jb-modloader](https://github.com/SebaaMG/ns2jb-modloader)
(GPL-2.0) at `40b22746`, with the changes in `ns2jb-modloader.patch`. Those changes add:
- the lazy RomFS/code views for hosted games;
- the save guard;
- host slots;
- the `lfs_host_file` report.

`../sd/kaihen/ml/tpl.lua` holds the modloader's call templates.

These tools made those files:

| Tool | What it does |
|---|---|
| `tools/build_install_image.cjs` | Builds the runtime, gateway and context from a modloader checkout with the patch applied. |
| `tools/build_host_image.py` | Builds the host-slot image around it. Run `build --guard-user ffffffffffffffffffffffffffffffff` for a release image. It also has a `guard` command and a `check` command. |
| `tools/export_templates.cjs` | Makes `tpl.lua` from the modloader's prebuilt templates. |
| `tools/fs_contract_extra.cjs` | Makes `tools/fs-contract-extra.json` (hashes only), which lets `--fs-dump` find the image's FS sites in another FS build. |

The image is for one FS build. On a console with another build, `s2_ml.lua` saves that build's FS code
to `SD:/kaihen/ml/fs-dump/` and stops before changing anything. `build_host_image.py build --fs-dump FILE`
builds an image from that file; in `SD:/kaihen/ml/builds/<any name>/` it is copied into `install/` on
that build. The dump is FS code: keep it out of the repository.

They are copies from the tree they were written in, so their default paths assume that layout.

The copies differ from the originals in two ways:
- the default guard user is "nobody";
- there are no built-in protected users. Each console gets those from `SD:/seedswap/config.ini`.

GPL-2.0, like ns2jb-modloader.
