---
name: organize-map
description: Carry out an organize request — split every map-text file of a monolith map package that is over the line limit (1 500 lines) into parts by area, or one group over several files, with the edit language's move-to-file (generated files: by changing the generator), prove that nothing changed (box dump byte-identical, scene and entity dumps equal but for line fields and repeated group statements, every viewpoint 0 changed pixels) and update MAP.md / brief/. Use when a bundle's request.json has "kind": "organize", when the coordinator's organize prompt names this skill, or when the developer asks to split or organize a map into parts.
---

# Organizing a map into parts

An **organize request** is a bundle the request queue made by itself (`docs/request-queue.md` §5a). A request on the package finished, and one of the package's map-text files is over the limit: more than **1 500 lines** (or `MONOLITH_ORGANIZE_LINES`), however many `group` statements it holds. The main file's limit is higher when the developer gave it a `main-cap <number>` line (that many times the limit; the bundle names it): a main file within it is **not** over, and you don't split it for its own sake. **Never add, raise, move or remove `main-cap`** to avoid or shrink a split, unless the request asks for it. Your job is to split the map so that **every map-text file is at most at the limit** (the reason: the context an AI session needs to read and edit a map), and to **prove that the map is exactly the same**. The look, the box list, the groups and their names, ids, pivots and order all stay as they are. The same procedure serves when the developer asks for a split by hand, and a request session uses §1 for a file its own change pushed over the limit.

**Your copy.** Your prompt names a copy of the package (`docs/request-queue.md` §4b): it is `<package>` in every command below, and "the real package" there means this copy. `request.md` names the original: replace its path. An organize request runs alone on its package, so nothing lands meanwhile but the developer's hand edits. When the developer asks for a split by hand there is no copy, and `<package>` is the package itself.

Read first: `AGENTS.md`, `.claude/skills/map-editing/SKILL.md` (§2 "Splitting a map into parts", §3 verification), `docs/map-format.md` §2.10 (imports) and §2.3 (groups), `docs/code/mapedit.md` "move-to-file" (what moves, what is refused, the self-check), then the bundle's `request.md` and `request.json` (`organize.files`: each file's lines, groups and whether it is over), and the package's `MAP.md`.

**Hard limits of this job:**
- Change the map text **only with an edit script** (`select …` / `also …` lines plus `move-to-file`) run by `--apply-edits`, or, for a generated file, by running the package's own generator after changing how it writes (§5). Never hand-edit a `.map` file, and never move lines with `sed`, Python or a text editor.
- Rename nothing, change no number, and add or remove no object. If anything would need that, stop and reply `FAILED:` (or `QUESTION`).
- Don't commit. `request-queue finish` lands the whole split in the package's own repository as one commit. Never change code, skills or docs outside the package.
- `parts/` and its subfolders hold **only map text**. Scripts and their data files (`.py`, `.c`, `.txt` plans) live in `gen/` in the package (§5).

## 1. Plan the parts by area

1. **Check the package is clean:** `git -C <package> status --short`. If it shows changes, they belong to someone else (the queue committed every finished request). Write a `question.md` ("The package has uncommitted changes: <files>. Split on top of them?") and reply `QUESTION`.
2. **List the groups in text order**, per file, with their line ranges: `grep -n '^[[:space:]]*\(id [0-9]* \)\?group ' <file>` (or the group names of `--dump-scene`). Note each group's size in lines.
3. **Read `MAP.md`**: *Groups and landmarks* (which areas the map has), the generators' notes (which script prints which groups, "paste over the groups …"), and *Engine verification* (extra views to check).
4. **Make one part per area**, under `parts/`, named after the area in lowercase with hyphens (`parts/house.map`, `parts/wings.map`, `parts/roof-pavilions.map`, `parts/doors.map`, `parts/props.map`). An area is the text before `": "` in a group name (`docs/map-format.md` §2.3), or a set of groups that `MAP.md` describes together. Each file stays **at most at the limit** in lines, the file that holds the `import` lines included.
   - **A part is a contiguous run of the file's text.** The groups of one part must sit next to each other in the file, with nothing that stays behind between them. `move-to-file` puts the `import` line where the first moved line was, so a run moves as one block and the order of objects and materials in the map stays the same. When an area's groups are spread over the file, make two parts (`parts/house.map` and `parts/house-2.map`, or names by sub-area), never one part from two places.
   - **More than a few files of one area or kind go into a subfolder**, `parts/<area>/` (balconies, interiors, grass blades, details, landmarks; subfolders work and the developer asks for them). Name each file after what is inside, without repeating the folder's name (`parts/balconies/north-1.map`, not `parts/balconies/balconies-north-1.map`), one level deep as a rule. `move-to-file` makes the folder.
   - **An area file, where it helps:** `parts/<area>.map` imports the folder's files in order and the main file imports only that one. To make it, move the whole run to `parts/<area>.map` first, then move every sub-run from there into `parts/<area>/`, the last one first (`select line parts/<area>.map:<a>-<b>`); the `import` lines stay where the lines were, so the order is kept.
   - **Moving an existing part into a subfolder** is no `move-to-file` (it would leave the old file behind with an import): move the file as it is (`mkdir -p`, `mv`) and change the path in the one `import` line that names it (import paths are package-relative, so nothing inside the file changes). This is the one hand edit of a `.map` allowed here. Prove it like a split (§4), and name the new path in its generator, `MAP.md` and `brief/`.
   - **Keep in the main file** the format line, `material` lines, `env`, `fogzone`, `spawn`, `viewpoint`, `variation` and `in …` lines, `paint` lines, notes and the `import` lines. `move-to-file` never moves any of them (it moves only object lines), so they stay on their own.
   - Lines outside every group (before the first `group` line) stay in the main file.
   - **A group whose block holds `note` lines stays in the main file**, together with the groups around it that the run would have to cross. `move-to-file` moves no notes, so they would stay behind and fall into the group above them: the scene dump shows it. Say in `result.md` which groups stayed for that reason.
5. **A group over the limit** is split over several files that together stay **one group**: every file says `group "<name>"` with the same name, the id and pivot stay on the first statement, and the order of the lines stays. (`move-to-file` writes those statements.)
   - **By sub-area first:** its floors, rooms, sides or quarters, recognisable from its comment headings, `MAP.md`, `brief/` or a generator's sections. Files: `parts/<area>-<sub-area>.map`, or `parts/<area>/<sub-area>.map` when there are more than a few (item 4).
   - **Where there are none** (grass, balconies, windows of a whole district), numbered runs of lines in file order: `parts/<area>-2.map`, `-3.map`, … (more than a few: `parts/<area>/<what>-1.map`, `-2.map`, …). Leave some room below the limit (about 1 400 lines a run): the part also gets the format line and `group` / `use` lines.
   - Each part is one contiguous run of lines, selected with `select line <file>:<a>-<b>` (every object on lines a to b) and moved with `move-to-file "<part>.map" with-comments`, which takes the headings above moved lines along.
   - **The first run stays where it is**, with the `group` line, its comments, id and pivot. Move the others **from the last run to the second**, so that the line numbers of the runs still to move stay valid. A `note` line stays in the source file, in the same group.
   - Never rename or renumber a group to split it.
6. Write the plan down: file → groups (or line ranges) → expected lines. It goes into `result.md`. Many runs take time (every `move-to-file` reloads and checks the whole map: about 3.5 s each on a map of 300 000 boxes).

## 2. Baseline, before any edit

Into a scratch folder `S=~/tmp-work/organize-<package name>-<time>` (yours; `rm` is allowed there when you are done), with the binary `build/linux/monolith` and the real map `M=<package>/<name>.map`:

```sh
cp -a <package> "$S/before"                                    # untouched copy, for the shots and diffs
build/linux/monolith --dump-boxes "$S/boxes-before.txt" --map "$M"          # the argument is the OUTPUT file
build/linux/monolith --dump-scene-diff "$S/scene-before.txt" --map "$M"
build/linux/monolith --dump-entities "$S/entities-before.txt" --map "$M"
wc -l -c <every map-text file> > "$S/sizes-before.txt"
```

## 3. Split on a copy first

1. `cp -a <package> "$S/work"`, and write the edit script `$S/organize.edits`, one block per part, in text order (top of the file first):
   ```
   # parts/wings.map: wings: great hall, wings: east rooms (lines 1210-2480)
   select group "wings: great hall"
   also group "wings: east rooms"
   move-to-file "parts/wings.map"
   # parts/windows.map (one group, 4 000 lines) in runs, the last one first
   select line parts/windows.map:2801-4000
   move-to-file "parts/windows-3.map" with-comments
   select line parts/windows.map:1401-2800
   move-to-file "parts/windows-2.map" with-comments
   ```
   A line range takes the objects of the main file (`<a>-<b>`) or of one file (`<file>:<a>-<b>`); `also line …` adds to it.
2. Run `build/linux/monolith --apply-edits "$S/organize.edits" --map "$S/work/<name>.map"; echo "exit $?"`. A refusal prints why and writes nothing (see "Refused" in `docs/code/mapedit.md`). Fix the plan, not the map: start again from a fresh copy.
3. Check the copy (§4). When every check passes, run **the same script** on the real package, and check the real package once more with the dumps (§4, items 1–3). They must equal the copy's.

`move-to-file` writes the `group` / `use` lines both sides need. When a whole group moves, its comments go with it:
- the comment block directly above its `group` line (no blank line between them);
- the comments and blank lines **inside** the block, each in front of the moved line it sat above;
- the blank lines between groups that move in the same call;
- the end-of-line comment of a `group` or `use` line that goes. It rides on the line written in the part, or becomes a comment line there.

A move that would lose or double a comment is refused.

Comments above a `note` or another line that stays, and comments in a group that only partly moves, stay where they are. Say in `result.md` which comment blocks stayed in the main file and what they describe.

## 4. The checks (all must pass)

1. **Box dump byte-identical:** `--dump-boxes "$S/boxes-after.txt" --map <split map>` and `cmp "$S/boxes-before.txt" "$S/boxes-after.txt"`.
2. **Scene dump** (`--dump-scene-diff`) and **entity dump** (`--dump-entities`) identical once the `line` fields, the `map` path line and, for a group split over files, the repeated `group` statements are ignored (the scene dump lists every statement and counts them). Compare both dumps through this filter:
   ```sh
   norm() { sed -E 's/ line [^ ]+//; s/^(counts .*) groups [0-9]+/\1/' "$1" | grep -v '^map ' | awk '/^group / { if (seen[$0]++) next } { print }'; }
   diff <(norm "$S/scene-before.txt") <(norm "$S/scene-after.txt") && diff <(norm "$S/entities-before.txt") <(norm "$S/entities-after.txt") && echo same
   ```
3. **Each file's size:** `build/tools/map-lines <package>` must print `map-lines: ok, …` (`./build.sh --tools map-lines` builds it if it is missing).
4. **Shots, 0 changed pixels:** every viewpoint (`--view 1` … `--view n`; n = the number of `viewpoint` lines), the spawn view, and the extra views `MAP.md` lists under *Engine verification*. Each is shot from `$S/before` and from the split map with the same arguments, then compared pixel by pixel. Take the shot loop of `.claude/skills/migrate-map/SKILL.md`, section "The proof script" (the `views=(start v1 … y270)` loop with its PIL comparison that prints the changed-pixel count), with `build/linux/monolith` on both sides, `$S/before/<name>.map` as the before map and the split map as the after map. Add the extra views as more cases of that loop. A map with variations: views 1..n in each variation too (`--variation <v>`). A view with something animated (water, rain) can differ between two renders of the **same** map: when pixels differ, render the before map twice; only a difference beyond that counts, and `result.md` says so.
5. **No comment lost:** the comment texts (from a `#` outside double quotes to the end of the line, full-line and end-of-line) of all files after the split equal those of the file before it, as a multiset. `move-to-file` refuses a move that loses one, but check anyway: the dumps can't see comments.
6. **The map hash of each new file** (the FNV-1a command in the map-editing skill §3, step 1), written into `result.md` with its path.

A difference anywhere means the split is wrong: put the real package back (`git -C <package> checkout -- .` and `gio trash` for the new `parts/` files and subfolders you made, a moved part back at its old path; nothing else was changed), and reply `FAILED:` with the first difference.

## 5. Generated files, `gen/`, `MAP.md`

**Generated files.** A file a script writes must be split **by the script**, or its next run undoes the split. So change the generator (only how it lays out its output, never what it generates):
- it writes at most the limit per file itself: `<name>-1.map`, `<name>-2.map` …, each with the format line, its `group` and `use` lines (the same group name; id and pivot on the first only; more than a few go into `parts/<area>/`, item 4 of §1, a folder the script makes itself), and the `import` lines in the file it wrote before (or the one that imports it);
- files left over from a longer earlier run go to the trash (`gio trash`), and their `import` lines with them;
- then run it on the copy and pass every check of §4, and run it a **second time**: the files must be byte-identical (`git -C <package> diff --stat` unchanged; `cmp` against a saved copy).

A generator that can't be rerun to the same output (it reads files that changed since, or hand edits were made to its output) is not rerun: `QUESTION`, or `FAILED:` with what differs. Don't overwrite hand edits.

**`gen/`.** A script or data file (`.py`, `.c`, `.txt` plan) found in `parts/` (or elsewhere outside `gen/`, unless the package's own docs keep a tool kit in a folder of its own) moves to `gen/`, with its paths fixed so that it finds the package from its new place, and every mention in `MAP.md`, `brief/` and the generated files' header comments updated. Prove it like a generator change (rerun, same files).

**`MAP.md` and `brief/`.** `MAP.md` is read before every request: at most **400 lines or 40 KB**, holding the style, rules, coordinates and an index that says which `brief/<topic>.md` to read for which work. So:
- which file holds which groups goes into `brief/files.md` (one line per area, runs written as a range: `parts/windows.map`, `-2` … `-3`: "detail: windows"), and `MAP.md`'s index names it;
- every note that says to **paste a generator's output over the groups** names the files now;
- a `MAP.md` over the limit is split: move whole sections, word for word, into `brief/<topic>.md` and leave an index row for each.

## 6. Finish

- `git -C <package> status --short` shows only the split: the map files, `MAP.md` / `brief/`, and the generators (`gen/`).
- **`result.md`**, with line 1 `Organized <name>: <k> parts, <before lines> -> <largest file> lines max; dumps identical, <v> views 0 px`. Below it:
  - the plan (part → groups → lines);
  - `wc -l -c` before and after;
  - the check results (one line each);
  - each new file's hash;
  - the comment blocks that stayed in the main file;
  - anything you left over the limit and why (nothing, unless a generator couldn't be rerun).
- Reply as the prompt says: `DONE: <line 1 of result.md>`.
