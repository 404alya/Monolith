# The model library

The model library is a searchable catalog of free 3D models. When a [request](glossary.md#request) needs a tree, a lamp or a crate, Claude looks it up here instead of searching the web, and you can search it yourself. This page covers what is in it, the licences, searching, and how a model gets into a map.

## What the catalog is

The [catalog](glossary.md#catalog) is one file, `library/library.db` (a SQLite database stored with Git LFS: run `git lfs install` once per machine). It has one row per model: its links, licence, file hash, size, triangle count, and three short descriptions of its **shape**, its **style** and its **use**. The descriptions talk about geometry only, never colour or material, because a map's material overrides replace those anyway. Search for the shape you need, then restyle it.

**No model files are in the repo.** A model is downloaded only when a map uses it, and the download must match the hash in the catalog or it is refused. `library/library.dump.txt` is the same catalog as plain text, so changes can be read in a diff.

Search works by meaning, not only by keywords: your words are turned into numbers by a small language model (about 600 MB, kept outside the repo; see `library/EMBEDDING.md`), compared with every model's descriptions, and merged with a keyword search. The same search on the same catalog always gives the same results.

## Sources and licences

| Source | Licence | Note |
|---|---|---|
| Poly Haven | CC0 | scanned and realistic props, rocks, plants |
| Kenney | CC0 | low-poly kits; you download the zips yourself (below) |
| Polyfork | CC BY 4.0 | low-poly props; credit required |
| Poly Pizza | CC0, CC BY 3.0 or CC BY 4.0 per model | credit required for CC BY |

- **CC0** is public domain: no conditions.
- **CC BY** means you may use the model if you credit the author, and say if you changed it. The catalog keeps each model's credit line.
- Nothing else is ever indexed, and a model without a usable licence is refused.
- When a model is copied into a map package it gets a row in the package's `ASSETS.md` (source URL, author, licence and its URL, hash, changes) and a `<file>.asset.md` note beside the file. A CC BY model's credit line is recorded there.

Kenney asks that its zips are downloaded in a browser, so no program fetches them: put the packs you want into `~/.cache/monolith/kenney/` (or the folder `MONOLITH_KENNEY_ZIPS` names). Models from a pack you have not downloaded cannot be fetched.

## Searching it

Build the tool once:

```
./build.sh --tools library
```

Describe what you need in up to three parts and add filters:

```
build/tools/library search --shape "tall narrow conifer, conical crown" \
                           --style "faceted low poly" \
                           --use "forest edge, background tree line" \
                           --max-tris 2000 --cc0-only
```

| Flag | Means |
|---|---|
| `--shape`, `--style`, `--use` | the silhouette; how the geometry is made; where it goes in a level (each optional, at least one of these or `--words`) |
| `--words` | plain keywords |
| `--style-tag` | `lowpoly`, `stylised`, `realistic`, `photoscan`, `voxel` or `toon` |
| `--source` | `polyhaven`, `kenney`, `polyfork` or `polypizza` (repeatable) |
| `--max-tris N`, `--max-size M` | at most N triangles; largest side at most M, in the file's units |
| `--cc0-only` | skip models that need a credit |
| `--limit N` | how many results (default 10) |

Each result line gives the id, a score, `best-cos` (how close your closest text is to the model: 1 is identical), triangles, size, category and shape. A `?` means the source did not say. Then:

```
build/tools/library show kenney-nature-kit/tree_pineTallA
```

prints the whole row and, last, the exact download command with the hash it must match.

## How a model gets into a map

1. A request (or you) searches the catalog and picks a model by description and size.
2. `library show <id>` gives the download command, for example `python3 -I tools/fetch_asset.py polyhaven get <slug> --expect-md5 <hash>`. The download refuses a file whose hash differs.
3. For a Polyfork or Poly Pizza model there is no hash until the first download: afterwards record it with `build/tools/library pin <id> <sha256>`.
4. The file is inspected, normalised if needed (scale, orientation), copied into `models/` and recorded in `ASSETS.md`.
5. The map gets a `model "models/x.glb" …` line ([map format](map-format.md)); a look change is done with material overrides in the map, never by editing the file.

Downloaded files are untrusted data: nothing from them is ever run.

## What to ask in a request

Ask for the thing and where it goes, not for a source: "put a few low-poly street lamps along the east path" or "add a fallen log by the camp". Claude searches the catalog, picks a model that fits the map's style in its [brief](glossary.md#brief), and records its licence. If nothing in the catalog fits closely enough, it does not search the web: the result lists the closest ids and you decide what to add.

Full reference: [docs/model-library.md](../docs/model-library.md), [docs/code/library.md](../docs/code/library.md), [library/README.md](../library/README.md)
