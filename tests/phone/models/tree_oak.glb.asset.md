# models/tree_oak.glb

Provenance of `models/tree_oak.glb` in this package (written by `tools/record_asset.py`).

| Field | Value |
|---|---|
| Name | tree_oak.glb |
| Package path | `models/tree_oak.glb` |
| Source | Kenney Nature Kit, copied unchanged from tests/models/models/tree_oak.glb |
| Asset page | https://kenney.nl/assets/nature-kit |
| Download URL(s) | https://kenney.nl/assets/nature-kit |
| Author(s) | Kenney (www.kenney.nl) |
| Licence | CC0 1.0 (https://creativecommons.org/publicdomain/zero/1.0/) |
| Attribution | not required (CC0); credit given in ASSETS.md anyway |
| Recorded | 2026-12-30 (by record_asset.py --source-note (no provenance.json)) |
| AI-generated | no |
| Original sha256 | `d7fd8773674928c50c11b66d12c636d49bdcc15a8b1c7fbb98e6f63a3439a3f3` tree_oak.glb |
| Format (this file) | glTF 2.0 binary (.glb) |
| Generator (this file) | UniGLTF-1.27 |
| ExtensionsUsed (this file) | KHR_materials_unlit |
| Triangles (this file) | 196 |
| Size (this file) | 0.6406 x 1.2262 x 0.7396 (x y z) |
| Up axis (this file) | +Y (glTF is Y-up by definition) |
| Units (this file) | metres (glTF is metres by definition; the size above is the truth) |
| Material slots | [0] "leafsGreen": 1 mesh, 64 triangles, shading pbr; [1] "woodBark": 1 mesh, 132 triangles, shading pbr |

## Changes to the file

- none: the file is byte-identical to the original

## --inspect-model warnings

- KHR_materials_unlit is listed in extensionsUsed but no material uses it: the materials are lit PBR
- material [0] "leafsGreen" is fully metallic (metallic 1, no metalness map): unless it is metal it renders as dark tinted metal (common in kits exported with the glTF default); override it with a lit map material (metalness 0)
- material [1] "woodBark" is fully metallic (metallic 1, no metalness map): unless it is metal it renders as dark tinted metal (common in kits exported with the glTF default); override it with a lit map material (metalness 0)

## Notes

- Licence file: models/kenney-License.txt. First downloaded 2026-10-11 (tests/models/ASSETS.md).
