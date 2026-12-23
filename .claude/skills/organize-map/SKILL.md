---
name: organize-map
description: Carry out an organize request — split a monolith map package's large map-text files into parts by area with the edit language's move-to-file, prove that nothing changed (box dump byte-identical, scene and entity dumps equal but for line fields, every viewpoint 0 changed pixels) and update MAP.md. Use when a bundle's request.json has "kind": "organize", when the coordinator's organize prompt names this skill, or when the developer asks to split or organize a map into parts.
---

# Organizing a map into parts

An **organize request** is a bundle the request queue made by itself (`docs/request-queue.md` §5a). A request on the package finished, and one of the package's map-text files is over the limit: more than **1 500 lines** (or `MONOLITH_ORGANIZE_LINES`) and more than one `group` statement. Your job is to split the map into parts by area, so that later requests read and rewrite only the area they touch, and to **prove that the map is exactly the same**. The look, the box list, the groups and their names, ids and pivots all stay as they are. The same procedure serves when the developer asks for a split by hand.

**Your copy.** Your prompt names a copy of the package (`docs/request-queue.md` §4b): it is `<package>` in every command below, and "the real package" there means this copy. `request.md` names the original: replace its path. An organize request runs alone on its package, so nothing lands meanwhile but the developer's hand edits. When the developer asks for a split by hand there is no copy, and `<package>` is the package itself.

Read first: `AGENTS.md`, `.claude/skills/map-editing/SKILL.md` (§2 "Splitting a map into parts", §3 verification), `docs/map-format.md` §2.10 (imports) and §2.3 (groups), `docs/code/mapedit.md` "move-to-file" (what moves, what is refused, the self-check), then the bundle's `request.md` and `request.json` (`organize.files`: each file's lines, groups and whether it is over), and the package's `MAP.md`.

**Hard limits of this job:**
- Change the map text **only with an edit script** (`select …` / `also …` lines plus `move-to-file`) run by `--apply-edits`. Never hand-edit a `.map` file, and never move lines with `sed`, Python or a text editor.
- Rename nothing, change no number, and add or remove no object. If anything would need that, stop and reply `FAILED:` (or `QUESTION`).
- Don't commit. `request-queue finish` lands the whole split in the package's own repository as one commit. Never change code, skills or docs outside the package.

## 1. Plan the parts by area

1. **Check the package is clean:** `git -C <package> status --short`. If it shows changes, they belong to someone else (the queue committed every finished request). Write a `question.md` ("The package has uncommitted changes: <files>. Split on top of them?") and reply `QUESTION`.
2. **List the groups in text order**, per file, with their line ranges: `grep -n '^[[:space:]]*\(id [0-9]* \)\?group ' <file>` (or the group names of `--dump-scene`). Note each group's size in lines.
3. **Read `MAP.md`**: *Groups and landmarks* (which areas the map has), the generators' notes (which script prints which groups, "paste over the groups …"), and *Engine verification* (extra views to check).
4. **Make one part per area**, under `parts/`, named after the area in lowercase with hyphens (`parts/house.map`, `parts/wings.map`, `parts/roof-pavilions.map`, `parts/doors.map`, `parts/props.map`). An area is the text before `": "` in a group name (`docs/map-format.md` §2.3), or a set of groups that `MAP.md` describes together. Each part stays **at most at the limit** in lines.
   - **A part is a contiguous run of the file's text.** The groups of one part must sit next to each other in the file, with nothing that stays behind between them. `move-to-file` puts the `import` line where the first moved line was, so a run moves as one block and the order of objects and materials in the map stays the same. When an area's groups are spread over the file, make two parts (`parts/house.map` and `parts/house-2.map`, or names by sub-area), never one part from two places.
   - **Keep in the main file** the format line, `material` lines, `env`, `fogzone`, `spawn`, `viewpoint`, `variation` and `in …` lines, `paint` lines, notes and the `import` lines. `move-to-file` never moves any of them (it moves only object lines), so they stay on their own.
   - Lines outside every group (before the first `group` line) stay in the main file.
   - **A group whose block holds `note` lines stays in the main file**, together with the groups around it that the run would have to cross. `move-to-file` moves no notes, so they would stay behind and fall into the group above them: the scene dump shows it. Say in `result.md` which groups stayed for that reason.
5. **A group over the limit:** split it by its own sub-areas when it has them: its floors, rooms or sides, recognisable from its comment headings, `MAP.md` or a generator's sections. Each sub-area becomes a part of its own (`parts/house-ground-floor.map`, `parts/house-upper-floor.map`), as a contiguous run of the group's lines selected with `select line` / `also line`. When the group has no clear sub-areas, move it **whole** into one part of its own: a file with a single group statement never counts toward the limit. **Never cut a group at an arbitrary line**, and never rename or renumber a group to split it.
6. Write the plan down: part → groups (or line ranges) → expected lines. It goes into `result.md`.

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
   ```
   For a sub-area of a big group, use `select line <n>` and `also line <n>` for each of its lines. Generate those lines from the line numbers with a small script into the edit-script file; the map text itself is still changed only by `--apply-edits`.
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
2. **Scene dump** (`--dump-scene-diff`) and **entity dump** (`--dump-entities`) identical once the `line` fields are ignored. Entity lines carry `line <n>` / `line parts/x.map:<n>`. Diff both with that field taken out, e.g. `sed -E 's/ line [^ ]+//'` on both sides, after checking with `grep -m3 line` how the field is written in each dump. The diff must be empty, apart from a `map` path line if the dump prints one.
3. **Each file's size:** `wc -l -c` of the main file and every part. Every file is at most at the limit, or holds a single group statement. `build/tools/request-queue organize --package <package> --check` must print `organize: not needed`.
4. **Shots, 0 changed pixels:** every viewpoint (`--view 1` … `--view n`; n = the number of `viewpoint` lines), the spawn view, and the extra views `MAP.md` lists under *Engine verification*. Each is shot from `$S/before` and from the split map with the same arguments, then compared pixel by pixel. Take the shot loop of `.claude/skills/migrate-map/SKILL.md`, section "The proof script" (the `views=(start v1 … y270)` loop with its PIL comparison that prints the changed-pixel count), with `build/linux/monolith` on both sides, `$S/before/<name>.map` as the before map and the split map as the after map. Add the extra views as more cases of that loop. A map with variations: views 1..n in each variation too (`--variation <v>`).
5. **No comment lost:** the comment texts (from a `#` outside double quotes to the end of the line, full-line and end-of-line) of all files after the split equal those of the file before it, as a multiset. `move-to-file` refuses a move that loses one, but check anyway: the dumps can't see comments.
6. **The map hash of each new file** (the FNV-1a command in the map-editing skill §3, step 1), written into `result.md` with its path.

A difference anywhere means the split is wrong: put the real package back (`git -C <package> checkout -- .` and `gio trash` for the new `parts/` files you made; nothing else was changed), and reply `FAILED:` with the first difference.

## 5. `MAP.md` and the generators

- **Groups and landmarks** says which file holds which groups: one line per part, e.g. ``- `parts/wings.map`: wings: great hall, wings: east rooms``, and that the main file holds the materials, environment, spawn, viewpoints and imports.
- Every note that says to **paste a generator's output over the groups** names the part file now ("paste over the groups in `parts/house.map`"). The same goes for any other place in `MAP.md` that points into the main file by line.
- The **generator scripts' header comments** (`gen/*.py` and so on) that say where their output goes name the part file. Change comments only, never their code or output.

## 6. Finish

- `git -C <package> status --short` shows only the split: the main file, the new `parts/*.map`, `MAP.md` and the generator headers.
- **`result.md`**, with line 1 `Organized <name>: <k> parts, <before lines> -> <largest file> lines max; dumps identical, <v> views 0 px`. Below it:
  - the plan (part → groups → lines);
  - `wc -l -c` before and after;
  - the check results (one line each);
  - each new file's hash;
  - the comment blocks that stayed in the main file;
  - anything you left over the limit and why (a single-group file).
- Reply as the prompt says: `DONE: <line 1 of result.md>`.
