# `src/mapcode.c`, `src/mapids.c`

A package's own C code in the editor. What map code is, its interface and what a user sees: [map-code.md](../map-code.md). This page is about how the editor builds, checks and swaps it.

## `mapcode.c`

| Function | When | What |
|---|---|---|
| `MapCodeSetup` | once, before the first map | `--no-map-code`, `--effect-time`, and whether a person is there who can accept |
| `MapCodeOpen` | after every `MS_Upload` | attaches the code; builds it first when needed, and waits for the compiler |
| `MapCodePoll` | every frame in a window, and in a scripted shot | looks for changed files twice a second, runs the compiler in the background, swaps the code |
| `MapCodeAccept` | F8, SHIFT+F8 | adds the hash of the files the note was about to the accepted list. Files that changed since ask again |
| `MapCodeRestart` | behaviour turned off | `shutdown`, `init` |
| `MapCodeClose` | after `MS_Unload` | closes the library |

**The states of one look at the files** (`Consider`): no `map.c`: no code; hash not accepted: the note, and the code that is loaded stays; no headers or compiler: a library built earlier from the same sources (`<ident>.built` names it and the sizes of the structs it was built for), else a note; the build key unchanged: nothing; a library with that key exists: load it; else run the compiler.

**Files,** in `map-code/` next to the program:

| File | What |
|---|---|
| `<ident>-<key>.so` | a built library; `<key>` is the first 16 digits of the build key (SHA-256 of sources, id header, headers, compiler name, flags). Never overwritten in place, so a running editor's library stays as it is |
| `<ident>.built` | the source hash, the library made from it, and the struct sizes |
| `<ident>-<key>.so.<pid>.*` | a build at work: the library, the compiler's log and its list of included files; removed at its end |

Old libraries stay there; the folder may be moved to the trash at any time.

**Invariants**

- Nothing of a package is compiled or run before its hash is in the accepted list.
- A library is closed only after the scene let go of its code (`MS_DetachMapCode` or `MS_Unload`): its functions and constants live in it.
- A failed build changes nothing but the note.
- The compiler is started with an argument list, never through a shell.

**The accepted list** (`~/.config/monolith/accepted-map-code`, or `$MONOLITH_ACCEPTED_MAP_CODE`): one line per accepted version, `<sha256> <package> <date>`. The hash runs over the files of `runtime/` in order of their names, each as name, a 0 byte, size, a 0 byte, bytes; the id header and hidden files are left out. Removing a line takes the acceptance back.

**The view-only build** has none of this: `nob.c` compiles `runtime/map.c` of every package in `maps/` into the program and writes a table from package name to entry point.

## `mapids.c`

`MapIdent` turns a package name into a C identifier, `MapIdsWrite` writes `runtime/<ident>_ids.h` when its content changed. Its callers: the editor's save (before the code is built), the export (into the exported package), `--write-ids`, and through it the request queue. Rules and error cases: [map-code.md](../map-code.md) §8; test: `./build.sh test map_ids`.
