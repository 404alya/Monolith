# runtime-paint (test package): external assets

Every file in this package that came from elsewhere: one row each (the models are copies of ones already
recorded in `maps/monolith`, `tests/models` and `tests/variations`, with their sidecars `models/*.asset.md`).
Only CC0 / public domain, or CC-BY with the attribution recorded here.

| File | Source URL | Author | Licence (+ URL) | Downloaded | sha256 of the original | Changes |
|---|---|---|---|---|---|---|
| `models/sedan.glb` | https://kenney.nl/assets/car-kit (file: https://kenney.nl/media/pages/assets/car-kit/1a312ec241-1775131960/kenney_car-kit.zip; copied from `maps/monolith`) | Kenney (www.kenney.nl) | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-10-11 | `b532ea7d2c59f7f6b22b138cf1955218a2c1898f1cea932af4d3fd563c3959b7` | none |
| `models/Textures/colormap.png` | https://kenney.nl/assets/car-kit (same file as above; copied from `maps/monolith`) | Kenney (www.kenney.nl) | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-10-11 | `f3622a03a20c6696065cae9cbe391351be873508af190c2ebd1d420c055787a5` | none |
| `models/rock_largeA.glb` | https://kenney.nl/assets/nature-kit (file: https://kenney.nl/media/pages/assets/nature-kit/37ac38a37b-1677698939/kenney_nature-kit.zip; copied from `tests/variations`) | Kenney (www.kenney.nl) | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-10-11 | `6dd15390fd96501dcd1454765a17ba61dbbd8d47705dfe5149c8dd92b353ce25` | none |
| `models/tree_pineTallC.glb` | https://kenney.nl/assets/nature-kit (same file as above; copied from `tests/variations`) | Kenney (www.kenney.nl) | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-10-11 | `e8b97fa086e1ac9b2a2c84eeb02382df371703c23cfa414571d06e42d4dfea3d` | none |
| `models/kenney-License.txt` | https://kenney.nl/assets/nature-kit (zip entry `License.txt`; Kenney's licence text, the same for the car kit) | Kenney (www.kenney.nl) | CC0 1.0 | 2026-10-11 | | none (the licence file of the Kenney models above) |
| `models/rock_largeA.paintuv` | paint unwrap of `models/rock_largeA.glb`, generated in monolith | Kenney (www.kenney.nl) | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-12-17 | - | made from the model by monolith's draw mode (xatlas) |
| `textures/leaf.png`, `textures/paint/editor.png`, `textures/paint/gridp.png`, `stamps/heart8.png`, `stamps/smiley16.png`, `stamps/blob32.png` | none: made for this package (a one-off script with Python's standard library: an alpha leaf, the two paint atlases, three stamp images; not kept) | the monolith project | CC0 1.0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-12-17 | | generated, no source file |
| `models/paintcube.glb` | - | the monolith project | CC0, https://creativecommons.org/publicdomain/zero/1.0/ | 2026-12-17 | `-` | none |

`models/rock_largeA.paintuv` is the paint unwrap of `models/rock_largeA.glb`, generated in monolith's draw mode
(`--paint-script`, `save`), derived from the model's row above. `models/tree_pineTallC.glb` has no sidecar on
purpose: its slot needs an unwrap and a game build can't make one (`MS_PAINT_NOT_PAINTABLE`).

`shaders/samplers3.glsl` was written for this package (no external source).
