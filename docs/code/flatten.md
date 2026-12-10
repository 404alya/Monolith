# `src/flatten.c`

`--flatten-variation <n|name> --map <package or .map> --out <file.map>`: the map's text with one variation written into it ([variations.md](../variations.md) §6.2). A plain load of the result is the map loaded with `--variation`: the proof every variations phase runs (dumps, `--dump-collision`, `--tri-report` and shots of both must be equal).

**Independent of the runtime's resolve step.** The writer reads the variation lines itself (pass 1 over the map-text files in parse order, an import's file read where its line stands; pass 2 per file with its own scope: no group, the `default` material at its start), so the proof compares two readings of the rules, not one code with itself. From the runtime it takes only the map's texts (`MS_MapText`), its file list and its variations' names and parents (a `noGpu` load in variation 0).

## Line for line

Every output file has exactly its source's lines (a BOM kept), so every `line N` of a dump stays the same. A line the variation doesn't touch is copied byte for byte, so its implicit entity key stays; a rewritten line is written as tokens with one blank between them (strings in double quotes, comments dropped), the numbers copied as written (the same floats).

| Line | Written as |
|---|---|
| `variation …` | `# ` + the line |
| `in "<v>" env <key> …` | a comment; except the one that gives the key's value in the target (the deepest variation of the chain that sets it) when the map has no `env` line of the key: it becomes `env <key> <value>` |
| `env <key> …` | the map's last `env` line of a key the chain sets: `env <key> <the chain's value>` |
| `in "<v>" material|swap|group …` | `# ` + the line |
| `material "<m>" …` | the chain's `in … material` keys for *m* (parents first, each in map order; the last value of a key wins) written into the material's line that sets the key last (its last occurrence there takes the value), else appended to the material's first line. A key's identity: the key, `uniform <name>`, `sampler <name>` (a sampler and a data_sampler of one name are one), `inherit <map>` |
| an object line or `fogzone` the target leaves out | `# (absent in "<v>") ` + the line |
| an object line with `only` / `except` the target keeps | without the prefix |
| an object line with variants | the variants of the chain applied in order (all the numbers replaced; a key replaced where it first stands, its other occurrences dropped, or appended; `no <key>` removes it; `model` / `shape` replace the file / kind), every `variant` removed; written as prefixes, keyword, head, numbers, keys |
| an object line a group key or swap reaches | box, block, stairs, waffle, shape: `material "<m>"` when the material it is drawn with (its own key, else the `use`) changes (the group's material key unless a variant set `material`, then the swap: the nearest variation of the chain, the group's swap before the map's, applied once); model: `material "<m>"` for its override (its key, else a `use` other than `default`), each `material.N` swapped, `shadow on|off` from the group's key unless a variant set `shadow`; light: `shadow on|off` likewise |

## Mixes (`--flatten-group "<g>" <v>`, `--flatten-entity <id>:0 <v>`)

The lines of group *g* (every statement of the name), or the line with `id <id>` (one object: a `repeat`, `stairs` or `waffle` line is refused), are written in variation *v* (their variants, presence, group keys and swaps of *v*'s chain); every other line, the environment and the fog zones in the map's variation. A material such a line draws with that differs between *v* and the map's variation (another `in … material` record of the chains) becomes a **mix material** `"<name> (<v>)"`: one `material` line with the material's own lines' keys in map order and the keys of *v*'s chain, parents first. The mix materials are written, sorted by name, on the main file's `variation` lines and the blank and comment lines among and right after them, so they are defined before every line that uses them and stand where the runtime puts them in the material list (after the materials defined above the first `variation` line); too few such lines is an error. The main file is written last, after a dry pass that finds the mix materials every file's lines name.

## Output files

The main file goes to `<file.map>`, each imported file to `<folder of file.map>/<its package path>` (folders made as needed). Put `<file.map>` in a copy of the package: its models, textures and shaders are found from that folder. Prints `monolith: wrote <map> in variation <n> "<name>" to <file.map> (<k> map-text files)`.

Exit 1 (a message on stderr) when the map doesn't load, is a compiled map, has no such variation, or a file can't be written. No window; nothing else is loaded.
