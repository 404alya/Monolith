# sun-far

Test package for the sun's far shadow map in the compact layout (`docs/architecture.md` §7, `./build.sh test sunshadow`).

- The far map covers the pillar and the block 50 m away, and serves the last cascade. `--pose arm 180` swings the block to the other side, where that map doesn't reach: the last cascade must then get a tile of its own, or the block has no shadow. The picture must equal the one with `shadow_compact` off.
- No assets.
