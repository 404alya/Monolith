# `tools/run-sh.c`: the guarded shell

`tools/run-sh.c` builds `build/run-sh.o`, the shell that every AI session's commands run through, whichever AI program it is ([ai-programs.md](../ai-programs.md)). It behaves like `bash -c` (same stdin, stdout, stderr, exit status, signals and background jobs), but first looks at the command line and refuses the ordinary mistakes that break the guard rails in `AGENTS.md`, with a message that says why and what to use instead.

It is a guard against mistakes, not a sandbox: the checks are simple on purpose (the developer's call; see [What it doesn't see](#what-it-doesnt-see)). It is written on `nob.h` with `tools/tool.h` ([tool.md](tool.md)). Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## Modes

| Command | What it does |
|---|---|
| `run-sh.o -c '<command line>' [arg0 [args...]]` | Checks the line. When it passes, `exec`s `bash -c '<command line>' [arg0 [args...]]` (always bash; a `cd` in it doesn't carry over to the next command). A benchmark takes the benchmark lock first. |
| `run-sh.o --check '<command line>'` | Prints the decision (`run-sh: allowed` or the refusal line) and exits 0 or 126. Runs nothing and takes no lock. |
| `run-sh.o --hook [--rewrite unprompted\|all]` | The `PreToolUse` hook: the tool call's JSON on stdin, the answer on stdout (see [The hook](#the-hook)). |
| `run-sh.o --hook codex` | The same for Codex, whose hook wants an explicit "allow" next to a rewritten command. |
| `run-sh.o --help` | The usage text. |

A refused line prints, on stderr,

```
run-sh: refused: <rule>: <the word that broke it>; <what to do instead>
```

and `-c` exits 126 without running anything.

## The log

The decisions are appended to a log, one line each, tab-separated:

```
<local time> TAB <mode> TAB <decision> TAB <working directory> TAB <command>
```

- **One file per day:** `<RUN_SH_DIR>/logs/<YYYY-MM-DD>.log`, by default in `build/run-sh/logs/`, by the local date of the line. The day's first line makes the file (and the folder), with mode 0600. Nothing is renamed or deleted, so the folder grows without limit.
- **One line per command:** `--hook` and `--check` log every decision, `-c` only what it refuses (a command the hook passed on is logged already). An allowed `run-sh.o -c '…'` that no hook saw leaves no line.
- **Escapes**, in the last three fields: `\`, tab, newline and carriage return are written `\\`, `\t`, `\n`, `\r`, every other control character `\xNN`. Every line of the file is one decision.
- **The old log:** until 2026-12-25 everything went into the one file `<RUN_SH_DIR>/log` (the same five fields; only `\`, tab and newline of the command escaped; a `-c` line next to nearly every `--hook` line). It stays where it is and nothing is added to it; the first line of a day sets its mode to 0600.

## Environment

| Variable | Use |
|---|---|
| `RUN_SH_DIR` | The folder of the logs and the benchmark lock (`<dir>/logs/`, `<dir>/bench.lock`). Default `<repo>/build/run-sh`; the unit test points it at its own folder. |
| `HOME` | For `~` and a bare `cd`; the default scratch folder is `$HOME/tmp-work`. |
| `MONOLITH_TMP` | The scratch folder, when set (see [The scratch folder](#the-scratch-folder)). |
| `MONOLITH_GUARD_PROOF` | `--hook` only: a file that gets a line for every command it decides (see [The proof file](#the-proof-file)). Unset or empty: none is written. |
| `__GL_SYNC_TO_VBLANK` / `vblank_mode` | A benchmark needs one of them set to 0: in front of the command (also after `env`), exported earlier in the line, or in `run-sh.o`'s own environment. |

## The scratch folder

Every tool, test and session of monolith puts its temporary files (scratch worktrees, baseline shots, profile data, leak-check runs, test folders, the AI classifier's files, task-prompt drafts) into **one scratch folder**, not `/tmp`: on the developer's machine `/tmp` is a tmpfs, so files there use RAM (next to the GPU, the build and the editor) and are lost on reboot (2026-12-16, the `project-history` skill).

**Where it is.** One function decides it, `MonoScratchDir()` in `src/scratch.h` (header-only; `tools/tool.h` includes it, so every program in `tools/` has it, and `src/launcher.c`), with its Python twin `ScratchDir()` in `tools/fetch_asset.py`:

1. `$MONOLITH_TMP` when it is set and not empty (a leading `~/` means `$HOME`);
2. else `$HOME/tmp-work`;
3. created when missing, with its missing parents, mode `0700`;
4. made absolute with `realpath` (links resolved);
5. when it can't be made (a part is a file, no permission, neither variable set) the answer is an **error**: the tool says so and stops. It never falls back to `/tmp`.

`MonoScratchDir()` returns a heap string the caller frees (NULL with `errno` set on failure). `TMPDIR` is not used: it is often `/tmp`.

**A tool's scratch** is a subfolder `<scratch>/<tool>-XXXXXX` made with `mkdtemp` (`MonoScratchTemp("<tool>")` in `src/scratch.h`), removed by the tool when it is done unless it is meant to be kept (then the tool prints its path). Paths are heap strings built from the scratch folder: no fixed `"/tmp/…XXXXXX"` templates. The one exception is `test-guards`: its folder stays `/tmp/test-guards-XXXXXX`, because the AI programs it runs read instructions and skills from every folder above the session's, and under `$HOME` that includes the developer's own `~/.claude/` ([test-guards.md](test-guards.md)).

**What run-sh allows there** (the rules below):
- `rm`, `rmdir`, `unlink`, `shred`, `find -delete` / `-exec rm` and `git worktree remove` with paths that resolve strictly under the scratch folder (never the folder itself), written out or through [a variable whose value is certain](#variables-whose-value-is-certain); for `rm`, `rmdir` and `unlink` also [a wildcard in the last part](#wildcards);
- `git checkout -- <path>` and `git reset --hard` in [a repository of its own there](#work-in-a-scratch-repository);
- writes (`>`, `cp` / `mv` targets, `tee`, `mkdir`, `touch`) into the scratch folder, the repo, and `/tmp`.

A scratch folder that is `/`, `$HOME`, or contains `$HOME` or the repo is not used for deletion: run-sh then allows no deletion at all and says why. When the folder can't be made, run-sh likewise allows no deletion and its refusal names the error.

**`/tmp` after the change** (the developer, 2026-12-16): writes under `/tmp` stay allowed (the Claude Code harness keeps its own scratchpad under `/tmp/claude-<uid>/`, and programs outside our control use `TMPDIR`), but **deletion under `/tmp` is refused**. `gio trash` can't trash on `/tmp` (a "system internal mount"); `/tmp` is emptied on reboot, so leftovers there are left alone, and new scratch goes to the scratch folder.

**Worktrees under the scratch folder:** the run-sh test (`./build.sh test run_sh`) uses a scratch folder of its own, so it passes in a worktree there too. Run it in the main checkout as well after a merge: that is the checkout every session's `run-sh.o` is built from.

**Cleanup.** Nothing empties the scratch folder by itself (it is on disk). The `finish-task` command lists its folders older than 7 days and offers `rm -rf` for the session's own.

**Optional, per machine:** setting `"TMPDIR": "<home>/tmp-work"` in your own `.claude/settings.local.json` (`"env": {…}`) moves the harness and other programs off the tmpfs too. It is not set in a tracked file.

## Exit codes

| Mode | Exit codes |
|---|---|
| `-c` | the command's own status; 126 refused; 127 bash can't start |
| `--check` | 0 allowed; 126 refused |
| `--hook` | 0 with the answer; 2 when its input isn't the expected JSON, or the proof file can't be written (the call is then blocked) |
| any | 2 for a usage error |

## Callers and building

- The `PreToolUse` hook in `.claude/settings.json` (Claude Code) runs `run-sh.o --hook` for every `Bash` and `Monitor` call.
- The `PreToolUse` hook in `.codex/hooks.json` (Codex) runs `run-sh.o --hook codex` for every shell command. Codex names its shell tool `Bash` there, also in its "code mode".
- The plugin `.opencode/plugins/guard.js` (OpenCode) runs `run-sh.o --hook` before every call of the shell tool: a refusal becomes the tool's error, an allowed command is replaced by the rewritten one.
- All three use the main checkout's `run-sh.o`, also in a worktree, and block the command when it is missing or fails.
- Built by `./build.sh --tools run-sh`; after that it rebuilds itself when `tools/run-sh.c`, `tools/tool.h`, `src/scratch.h` or `nob.h` is newer (`ToolInit`).
- `tests/unit/run_sh_test.c` (`./build.sh test run_sh`) checks every rule; [`test-guards`](test-guards.md) checks the adapters of Codex and OpenCode with the real programs.

## How it reads a command

The code is in the regions "Splitting", "Checking a segment" and "Certain variables and the state of the line".

1. **Segments and words.** The line is cut into segments at `;` `&` `|` `&&` `||`, newlines, `(` `)` `$(` and backticks, but not inside `'…'` or `"…"`. Each segment's words are split at blanks, with the quotes removed; a backslash keeps the next character; `# …` comments are dropped. `>` and `>>` (also `>file`, `2>`, `&>`) take the next word as a file the segment writes; `<`, `<<<` and `2>&1` are dropped; a here-document's body is skipped unread. In arithmetic (`$(( … ))`, `(( … ))`) `<<`, `<` and `>` are operators, not here-documents or files; a `$( … )` in there is still checked. The same holds in a subscript (`a[1<<2]=1`, `$[1<<2]`) and in `${…}`, which belongs to its word with the quotes and blanks in it. In `$'…'` a backslash escapes (`$'\''`); a `#` right after a substitution (`$(true)#b`) or in `[[ … =~ (#|x) ]]` starts no comment; a line that ends in `\` in an unquoted here-document takes the next one with it, so that one isn't the delimiter; `${ command; }` is read like `$( )`. Next to each word run-sh keeps how its characters were quoted, for the variables below.
2. **The command word** is the first word after:
   - keywords in front (`if` `then` `do` `else` `elif` `while` `until` `!` `{` `time` `coproc`, `function f {`),
   - any `NAME=value`, `NAME+=value` or `NAME[…]=value` words,
   - and any number of wrappers in a row, each with its options: `sudo` and `env` (and their `NAME=value` words), `doas`, `nice`, `nohup`, `timeout` (and its duration), `time`, `command`, `builtin`, `exec`, `xargs`, `ionice`, `setsid`, `stdbuf`, `taskset` (and its mask or list), `chrt` (and its priority), `strace`, `ltrace`, `valgrind`, `busybox`, `toybox`, `flock` (and its lock file), `unshare`, `systemd-run`, `prlimit`, `watch`, `chronic`, `parallel`; `perf stat`, `perf record` and its other subcommands that run a program; `gdb --args`.

   Names are compared by their basename. `perf` has many options, some with values: run-sh knows the common ones. At one it doesn't know, the program is the word after `--`, else the first later word named `monolith` or like a deletion command.
3. **`cd <dir>`** sets the working directory of the segments after it (`cd` alone: `$HOME`; `cd -` or a directory with `$` etc.: unknown). The end of a `( … )` or `$( … )` restores the directory it started in. A variable whose value is certain counts as a literal directory.

### Variables whose value is certain

`S=~/tmp-work/x; rm -rf $S/pkg` is what sessions write all the time, so a deletion path and a `cd` may name a variable, when its value is certain. Then the value is filled in, and the path goes through the same check as a literal one. Everything else stays uncheckable (refused in a deletion). All of this must hold:

- **Set once, before its use, as a statement of its own** (`S=x`, also `S=x T=y`; not `S=x cmd $S`), and not in a loop, a condition, a function, a `{ }`, a subshell, a pipeline, in the background or after `||`. After `&&` it holds only up to the end of that list: in `mkdir a && S=x; rm $S/y` the `S` may never have been set. After a `case` no variable of the line is certain.
- **A literal path:** letters, digits and `/ . _ - + , @ % = :`, no blanks, wildcards or quotes in the value, no `-` in front. `~`, `$HOME` or an earlier certain variable may stand in front of it.
- **Nothing else could set it.** The name may stand nowhere else in the line except as `$S` / `${S…}` (that covers `read S`, `for S in`, `unset S`, `export S=`, `((S=1))`, `printf -v S`; quoted text and unquoted here-documents count too, so a line that only talks about `S` is refused as well). With `eval`, `source`, `.`, a name that comes from an expansion (`declare "$n=x"`, `export $(cat f)`), or a change of `HOME` or `IFS`, no variable of the line is certain. Variables bash sets itself (`PWD`, `REPLY`, `RANDOM`, …) never are.
- **Used as `$S` or `${S}`**, not in single quotes and not in another form (`${S%x}`).
- **No text that run-sh may cut differently than bash:** a `$( )` or backtick inside `${…}`, `${ command; }`, a here-document without its delimiter. Then no variable of the line is certain, and no relative deletion passes.

### A relative path after a `cd`

A deletion with a relative path (`cd ~/tmp-work/x; rm -f y`, `cd $S; rm -f shots/*.png`, `find . -delete`) needs a `cd` that has surely run and still holds, else the `rm` could run in the repo. Refused:

- after a `cd` in a condition, a loop, a function, a pipeline or the background, after `||`, or after `&&` once that list has ended (`make && cd ~/tmp-work/x; rm -r build`: write `cd ~/tmp-work/x && rm -r build`, or the whole path);
- after the `||` of the `cd`'s own list (`cd ~/tmp-work/x && make || rm -r build`);
- in a line with `pushd`, `popd`, `trap`, `CDPATH`, a `cd` with two operands, with a quoted `~`, to `~-`, or under another name (`C=cd`, `cd() {`);
- in a loop or a function with a `cd` later in the line (a loop's own `(cd y && make)` is fine), and behind `env -C` or `sudo -D`.

What is left is a `cd` that fails as a statement of its own: write `cd … && rm …`. In a line that names `HOME` bare (it may set it) `~/…` isn't certain. An absolute path needs none of this.

### A substitution among the operands

`rm`, `rmdir`, `unlink`, `shred` and `git worktree remove` with an unquoted `$( )`, `$(( ))`, `<( )` or backtick are refused: what it gives can't be seen, nor the words after it. So is `find … $( ) …` with a deletion before or after it.

### `find`, `rmdir -p` and `shred`

`find` with a deletion takes no `-L`, `-follow` or `-files0-from`, and its `-exec rm` (also behind a wrapper) only `{}`, something under it (`{}/sub`), or a path that may be deleted by itself. `rmdir -p` is refused: it removes the folders above too. `shred` writes through a link, so it is checked where the link points. `fd -x rm` is refused.

### Wildcards

`rm`, `rmdir` and `unlink` take `*`, `?` and `[ ]` in the **last part** of a path whose folder is literal (or a certain variable) and resolves strictly under the scratch folder: `rm -f ~/tmp-work/x/*.png`. Refused as before: `~/tmp-work/*` (other sessions' folders), a wildcard in a folder part, a path ending in `/` (it follows links), braces, a pattern that can match `..` (`.*`), a pattern with no folder in front (`cd ~/tmp-work/x && rm *.png`: write `./*.png` or the whole path), and any wildcard for `shred` and `find`, which follow links.

## The rules

Each rule enforces a line of `AGENTS.md`, and the refusal names the rule.

| Rule (as the refusal prints it) | `AGENTS.md` line it enforces | What it refuses |
|---|---|---|
| `no deletion outside the scratch folder` | "Never delete with rm ... gio trash"; "temporary files you created under `~/tmp-work`" | `rm` / `rmdir` / `unlink` / `shred` with an operand that doesn't resolve strictly under [the scratch folder](#the-scratch-folder) (never the folder itself) or can't be checked (another word with `$` `` ` `` `*` `?` `[` `{`, or a relative path in an unknown directory); `xargs` feeding one of them; `find -delete` / `-exec rm…` with a root not strictly under it; `git clean` without `-n` / `--dry-run`; `git rm` without `--cached`; `git worktree remove` outside it; `rsync --delete` (also `--del`, `--delete-…`) with a literal target in the repo, unless with `--dry-run`. [Certain variables](#variables-whose-value-is-certain) and [wildcards](#wildcards) are checked, not refused. Under `/tmp` every deletion is refused, with its own hint (`/tmp` can't be trashed and empties on reboot: leave it). With no usable scratch folder every deletion is refused and the hint says why. `gio trash` is always allowed. |
| `no lost work` | "Never delete"; the work in the tree is the developer's | `git reset --hard`; `git checkout` with `--`, `.`, `-f` or `--force`, or [of a path](#git-checkout-a-path-or-a-branch); `git switch` with `--discard-changes`, `-f` or `--force`; `git restore` without `--staged`, or with `--worktree` / `-W`; `git stash drop` or `clear`. The first two (without `-f`) are allowed in [a scratch repository](#work-in-a-scratch-repository). |
| `no visible window` | "Never open a visible window" | monolith (`monolith`, `monolith.exe`, also as wine's program; `build.sh [--win] run`; `nob run`) without `--shot`, `--dump-boxes`, `--dump-scene`, `--dump-scene-diff`, `--dump-entities`, `--tri-report`, `--apply-edits`, `--inspect-model`, `--new-map`, `--export`, `--compile`, `--classify`, `--bake-surface`, `--flatten-variation`, `--dump-collision`, `--walk-to`, `--ask`, `--write-ids`, `--accept-map-code` (monolith itself refuses that one in an AI agent's shell) or `--bench --headless` (old-monolith builds lack monolith's own guard; for `--help`, which monolith doesn't have, the hint names `docs/command-line.md`, and for `--dump-$k` it says to write the flag out); the plain examples (`examples/build/linux/`, `win/`; their test builds `linux-test/` and `linux-lsan/` are fine); a word starting `MONOLITH_ALLOW_WINDOW=`, or `export` / `declare` / `typeset` / `readonly` / `local MONOLITH_ALLOW_WINDOW…`; a browser (`firefox`, `chromium`, `google-chrome…`, `brave`, … the list `BROWSERS`) or a launcher that opens one (`xdg-open`, `emrun`), also headless, except `--version` / `--help`: only [`web-shot`](web-shot.md) starts a browser. |
| `never touch the screen` | "Never switch the developer's workspace, desktop or window focus" | `i3-msg` / `swaymsg` other than `-t get_*` without a payload; `xdotool`; `wmctrl`. |
| `benchmarks` | "only --bench --headless, one at a time ... __GL_SYNC_TO_VBLANK=0 and --note" | monolith's `--bench` without `--headless`, without vsync off (see [Environment](#environment)) or without `--note "<text>"`; an example test build's `--bench` without vsync off; a second benchmark while one runs (see below). |
| `stay in the repo` | "Work only inside the repo, plus your own scratch folders under `~/tmp-work`" (a download folder is written only by `tools/fetch_asset.py`, which run-sh doesn't see) | a path outside the repo, the scratch folder and `/tmp` as a `>` / `>>` target, as the last operand (or `-t` folder) of `cp` / `mv` / `ln` / `install` / `rsync`, as an operand of `tee` / `mkdir` / `touch` / `install -d`, or as a file of `sed -i`. Absolute, with `~` or `$HOME` in front, or relative when the working directory is known (`../f`, `cd ~ && … > f`); `host:path` of `rsync` is another machine. `/dev/null`, `/dev/std*`, `/dev/tty` and `/dev/fd/N` are fine. |
| `leave .slop alone` | "`.slop/` is not project content" | any word or `>` / `>>` target naming a path with a `.slop` component (`.slop`, `.slop/x`, `<root>/.slop/x`). Fine are `git add .slop`, `git check-ignore .slop`, and the words that leave it out: `--exclude-dir=.slop`, `rg -g '!.slop'`, the pattern of a `grep -v` (`grep -v '^./.slop'`), `find`'s `-not -path './.slop/*'` and `-path ./.slop -prune` (also in a `\( … \)`), and `--exclude=./.slop` of `rsync` and `tar`. A recursive search of the repo that doesn't exclude it isn't seen. |
| `the guard's source` | reading the guard's source needs the developer's approval (`.claude/settings.json` asks for the Read tool) | any word or `>` / `>>` target whose last component is `run-sh.c`. Building (`./build.sh --tools run-sh`), the test and `git add` are fine. |

### `git checkout`: a path or a branch

`git checkout src/main.c` overwrites the file, `git checkout main` only switches. run-sh tells them apart without running git:

- with two operands the second is a path (`git checkout HEAD~2 src`): refused;
- a single one is a path when it exists as a file or folder from the working directory (or `-C`) and isn't a branch, a tag or `<remote>/<branch>` (looked up in the repository's `refs/` and `packed-refs`), or when no branch can have that name (`'src/*.c'`, `:/`): refused;
- with `-b`, `-B` or `--orphan` it makes a branch: allowed.

What that misses: a file that isn't there any more (nothing is lost then), a word with `$`, an unknown working directory, and a branch in a `reftable` repository that has the name of a file (refused though harmless).

### Work in a scratch repository

`git reset --hard` and `git checkout -- <path>` / `.` / `<path>` are allowed in a repository of the session's own under the scratch folder. The working directory (or `-C`) must be written literally, not through a variable; it must exist when the line is checked (a `cd` into a folder that isn't there leaves git in the repo); its `cd` must surely have run (not after `||`, in a pipeline or a loop, …); and a `.git` must be found in it or above it, below the scratch folder itself. That `.git` must belong there: a folder, or a linked worktree's file. A copied submodule's `.git` file still points into the repo and is refused, and so are `--git-dir`, `--work-tree` and `GIT_DIR=`. `git checkout -f`, `git switch -f`, `git restore`, `git stash drop` and `git clean` stay refused there too.

**When `gio` is missing.** Every deletion refusal says to use `gio trash` (the `rm` and unseen-path hints, `git clean`, `git rm`). When `gio` is not in `PATH`, that advice is a dead end, so the refusal gets `; gio not found in PATH: install it (Arch: glib2, Debian / Ubuntu: libglib2.0-bin)` at its end, and the session stops and tells the developer instead of looking for another way to delete. The refusal itself is the same (exit 126, same rule); `PATH` is searched only when a refusal's hint names `gio trash` (`Refuse` in the code), never for an allowed command. For example, with `gio` missing:

```
run-sh: refused: no deletion outside the scratch folder: rm src/x; move it to the trash with `gio trash <path>` (rm and the other deletion commands only take literal paths under the scratch folder /home/<you>/tmp-work/ ($MONOLITH_TMP, else ~/tmp-work)); gio not found in PATH: install it (Arch: glib2, Debian / Ubuntu: libglib2.0-bin)
```

**The benchmark lock.** `-c` takes an exclusive `flock` on `<RUN_SH_DIR>/bench.lock` through a file descriptor without `O_CLOEXEC` before it `exec`s bash, so bash and every child hold the lock until the run ends (this also covers `bench-export-ab`). A second benchmark started meanwhile is refused. `--check` doesn't look at the lock.

## How "under the scratch folder" is decided

This is `Resolve` in the code. The path is made absolute against the working directory, then walked: each existing component is replaced by its realpath (links followed, `..` taken physically), and the rest is handled lexically. The last component isn't followed (`rm` removes a link, not its target) unless the path ends in `/`, or for `find` roots and `git worktree remove`. The result must lie strictly under the scratch folder (`MonoScratchDir`, resolved the same way): `~/tmp-work/../x` and a link from the scratch folder to elsewhere (`rm -r ~/tmp-work/link/`) are refused; `rm ~/tmp-work/link` removes only the link and is allowed. The scratch folder is looked up once per command line (`Scratch` in the code), and only when a check needs it.

The refusals, for example (the scratch folder at its default):

```
run-sh: refused: no deletion outside the scratch folder: rm ~/x; move it to the trash with `gio trash <path>` (rm and the other deletion commands only take literal paths under the scratch folder /home/<you>/tmp-work/ ($MONOLITH_TMP, else ~/tmp-work))
run-sh: refused: no deletion outside the scratch folder: rm /tmp/x; /tmp is a tmpfs that empties on reboot and gio can't trash there: leave it; put scratch files under the scratch folder /home/<you>/tmp-work/ ($MONOLITH_TMP, else ~/tmp-work), where rm is allowed
run-sh: refused: stay in the repo: > ~/f; write only inside the repo, under the scratch folder /home/<you>/tmp-work/ ($MONOLITH_TMP, else ~/tmp-work) or under /tmp/
```

## What it doesn't see

These pass unchecked:

- a file named through a wildcard: `cat tools/run-s?.c` or `ls .slo*` isn't recognised as the guard's source or `.slop/`;
- commands inside nested `bash -c '…'` / `eval` strings, interpreters (`python3 -c`, `awk`), scripts and compiled programs; a command word that only exists after expansion (`$X`, `$(…)`);
- wrappers other than the listed ones;
- commands disguised by quoting (`$'rm' x`, `{rm,x}`) or options from an expansion (`find x ${o}`);
- what follows an unbalanced quote inside backticks or inside a `$( )` in double quotes (``echo `echo '`; rm x``, a here-document with one `"` in it in `"$(cat <<E …)"`), and a here-document that ends in an unusual way (its delimiter written with escapes or put together from joined lines, or `)` right after it);
- a `$( )` in the body of an unquoted here-document;
- a `cd` in a function or an alias that the line doesn't define, or in a file it sources;
- a write through a variable other than `$HOME` in front (`echo x > $D/f`), `rsync --delete $D/`, `ln -s x` with one operand, and the target of a command that goes on after a `$( )`;
- here-documents and here-strings (`bash <<EOF`: the body is skipped), and text inside quotes (`"$(rm x)"`);
- destroying the content of a file in the repo: `> file`, `truncate`, `cp /dev/null file`, `sed -i`;
- two-step deletions: `mv <repo file> ~/tmp-work/x` then `rm ~/tmp-work/x`, or a link made and deleted through;
- a `cd` that fails; for the write targets also one that may not have run (in a pipeline, after `||`, in the background: it still counts);
- windows of other programs (image viewers), a browser started by a script or program, or monolith copied and run under another name.

## The hook

`--hook` reads the tool call's JSON: `{"tool_name", "tool_input", "cwd", "permission_mode", ...}`. A `Bash` or `Monitor` call with a `"command"` is checked against the JSON's `"cwd"`; the answer depends on the result:

| Input | Answer |
|---|---|
| `Bash` or `Monitor` with a `"command"`, refused | In every permission mode: `{"hookSpecificOutput": {"hookEventName":"PreToolUse","permissionDecision":"deny","permissionDecisionReason":"run-sh: refused: ..."}}` |
| `Bash` or `Monitor` with a `"command"`, allowed | In the modes that never ask, `"updatedInput"` (see below). In the modes that ask, an empty answer: the command passes unchanged. |
| `Monitor` with `"ws"` and no command, and every other tool | Passed (empty answer). |
| Input that isn't the expected JSON | Exit 2 with the reason on stderr (this blocks the call). |

**The rewrite.** For an allowed command, `"updatedInput"` is `tool_input` with `"command"` replaced by `<repo>/build/run-sh.o -c '<command>'` (each `'` written as `'\''`), every other field copied as written. There is no `permissionDecision`, so the normal permission flow continues on the rewritten command. Claude Code 2.1.323 applies a bare `updatedInput` in every mode, also for `Monitor`, and matches allow rules against the rewritten command.

**When it rewrites.** Only in the modes that never ask: `bypassPermissions`, `dontAsk`, `auto`, or no or an unknown mode. In `default`, `acceptEdits` and `plan` an allowed command passes unchanged (an empty answer), because a rewritten one would miss the allow rules and every command would ask; `--rewrite all` rewrites in those modes too. A command that already is exactly `<this run-sh.o> -c '…'` passes unchanged.

**For Codex** (`--hook codex`) the input and the decisions are the same. The answer for a rewritten command has `"permissionDecision": "allow"` next to `"updatedInput"`, because Codex ignores a rewrite without it.

**Which `run-sh.o`.** `<repo>` is this program's own repo: the hook runs `$CLAUDE_PROJECT_DIR/build/run-sh.o`, the main checkout's, even in a worktree agent.

## The proof file

An AI program can skip its hook without a word (Codex does that with a hook the developer hasn't trusted). So whoever starts a session can name a file in `MONOLITH_GUARD_PROOF`, and compare it with the commands the program says it ran: a command without its line didn't pass the guard.

`--hook` appends one line per command it decides, also for a command it passes unchanged:

```
allowed TAB <command>
refused TAB <command>
```

The command is the one the model wrote, before the rewrite, with `\`, tab and newline escaped (`\\`, `\t`, `\n`; other control characters stay as they are, unlike in the log). Calls without a command get no line. When the line can't be written, the call is blocked: exit 2, with the reason on stderr. `-c` and `--check` never write to it.

## Other limits

- In the modes that only check, allowed commands run in the session's own shell: no benchmark lock, a `cd` carries over, and the command is logged once, as `--hook`.
- When `tools/run-sh.c` changed but doesn't compile, every call tries again (a second or two) and then runs the old build with a warning.
- The logs grow without limit.
