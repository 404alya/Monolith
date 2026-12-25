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

Every decision, in all three modes, is appended to a log, one line each, tab-separated:

```
<local time> TAB <mode> TAB <decision> TAB <working directory> TAB <command>
```

In the command, `\`, tab and newline are escaped (`\\`, `\t`, `\n`). The log is `<RUN_SH_DIR>/log`, by default `build/run-sh/log`. It grows without limit.

## Environment

| Variable | Use |
|---|---|
| `RUN_SH_DIR` | The folder of the log and the benchmark lock (`<dir>/log`, `<dir>/bench.lock`). Default `<repo>/build/run-sh`; the unit test points it at its own folder. |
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
- `rm`, `rmdir`, `unlink`, `shred`, `find -delete` / `-exec rm` and `git worktree remove` with paths that resolve strictly under the scratch folder (never the folder itself);
- writes (`>`, `cp` / `mv` targets, `tee`, `mkdir`, `touch`) into the scratch folder, the repo, and `/tmp`.

A scratch folder that is `/`, `$HOME`, or contains `$HOME` or the repo is not used for deletion: run-sh then allows no deletion at all and says why. When the folder can't be made, run-sh likewise allows no deletion and its refusal names the error.

**`/tmp` after the change** (the developer, 2026-12-16): writes under `/tmp` stay allowed (the Claude Code harness keeps its own scratchpad under `/tmp/claude-<uid>/`, and programs outside our control use `TMPDIR`), but **deletion under `/tmp` is refused**. `gio trash` can't trash on `/tmp` (a "system internal mount"); `/tmp` is emptied on reboot, so leftovers there are left alone, and new scratch goes to the scratch folder.

**Worktrees under the scratch folder** can't pass the run-sh test (`./build.sh test run_sh`, and the leak check's run of it): run-sh allows deletion there, so the test's cases that expect a refusal inside the repo fail. Run that test in the main checkout after a merge. (The same held for `/tmp` before.)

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

The code is in the regions "Splitting" and "Checking a segment".

1. **Segments and words.** The line is cut into segments at `;` `&` `|` `&&` `||`, newlines, `(` `)` `$(` and backticks, but not inside `'…'` or `"…"`. Each segment's words are split at blanks, with the quotes removed; a backslash keeps the next character; `# …` comments are dropped. `>` and `>>` (also `>file`, `2>`, `&>`) take the next word as a file the segment writes; `<`, `<<<` and `2>&1` are dropped; a here-document's body is skipped unread.
2. **The command word** is the first word after:
   - a keyword in front (`if` `then` `do` `else` `elif` `while` `until` `!` `{`),
   - any `NAME=value` words,
   - and one wrapper with its options: `sudo`, `env` (and its `NAME=value` words), `nice`, `nohup`, `timeout` (and its duration), `time`, `command`, `exec`, `xargs`.

   Names are compared by their basename.
3. **`cd <dir>`** sets the working directory of the segments after it (`cd` alone: `$HOME`; `cd -` or a directory with `$` etc.: unknown). The end of a `( … )` or `$( … )` restores the directory it started in.

## The rules

Each rule enforces a line of `AGENTS.md`, and the refusal names the rule.

| Rule (as the refusal prints it) | `AGENTS.md` line it enforces | What it refuses |
|---|---|---|
| `no deletion outside the scratch folder` | "Never delete with rm ... gio trash"; "temporary files you created under `~/tmp-work`" | `rm` / `rmdir` / `unlink` / `shred` with an operand that doesn't resolve strictly under [the scratch folder](#the-scratch-folder) (never the folder itself) or can't be checked (a word with `$` `` ` `` `*` `?` `[` `{`, or a relative path in an unknown directory); `xargs` feeding one of them; `find -delete` / `-exec rm…` with a root not strictly under it; `git clean` without `-n` / `--dry-run`; `git rm` without `--cached`; `git worktree remove` outside it. Under `/tmp` every deletion is refused, with its own hint (`/tmp` can't be trashed and empties on reboot: leave it). With no usable scratch folder every deletion is refused and the hint says why. `gio trash` is always allowed. |
| `no lost work` | "Never delete"; the work in the tree is the developer's | `git reset --hard`; `git checkout` with `--`, `.`, `-f` or `--force`; `git restore` without `--staged`; `git stash drop` or `clear`. |
| `no visible window` | "Never open a visible window" | monolith (`monolith`, `monolith.exe`, also as wine's program; `build.sh [--win] run`; `nob run`) without `--shot`, `--dump-boxes`, `--dump-scene`, `--dump-scene-diff`, `--dump-entities`, `--tri-report`, `--apply-edits`, `--inspect-model`, `--new-map`, `--export`, `--compile`, `--classify`, `--bake-surface`, `--flatten-variation`, `--dump-collision`, `--walk-to` or `--bench --headless` (old-monolith builds lack monolith's own guard); the plain examples (`examples/build/linux/`, `win/`; their test builds `linux-test/` and `linux-lsan/` are fine); a word starting `MONOLITH_ALLOW_WINDOW=`, or `export` / `declare` / `typeset` / `readonly` / `local MONOLITH_ALLOW_WINDOW…`; a browser (`firefox`, `chromium`, `google-chrome…`, `brave`, … the list `BROWSERS`) or a launcher that opens one (`xdg-open`, `emrun`), also headless, except `--version` / `--help`: only [`web-shot`](web-shot.md) starts a browser. |
| `never touch the screen` | "Never switch the developer's workspace, desktop or window focus" | `i3-msg` / `swaymsg` other than `-t get_*` without a payload; `xdotool`; `wmctrl`. |
| `benchmarks` | "only --bench --headless, one at a time ... __GL_SYNC_TO_VBLANK=0 and --note" | monolith's `--bench` without `--headless`, without vsync off (see [Environment](#environment)) or without `--note "<text>"`; an example test build's `--bench` without vsync off; a second benchmark while one runs (see below). |
| `stay in the repo` | "Work only inside the repo, plus your own scratch folders under `~/tmp-work`" (a download folder is written only by `tools/fetch_asset.py`, which run-sh doesn't see) | an absolute path (or `~`) outside the repo, the scratch folder and `/tmp` as a `>` / `>>` target, as the last operand of `cp` / `mv`, or as an operand of `tee` / `mkdir` / `touch`. `/dev/null`, `/dev/std*`, `/dev/tty` and `/dev/fd/N` are fine. |
| `leave .slop alone` | "`.slop/` is not project content" | any word or `>` / `>>` target naming a path with a `.slop` component (`.slop`, `.slop/x`, `<root>/.slop/x`). `git add .slop`, `--exclude-dir=.slop` and `rg -g '!.slop'` are fine; a recursive search of the repo that doesn't exclude it isn't seen. |
| `the guard's source` | reading the guard's source needs the developer's approval (`.claude/settings.json` asks for the Read tool) | any word or `>` / `>>` target whose last component is `run-sh.c`. Building (`./build.sh --tools run-sh`), the test and `git add` are fine. |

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
- wrappers other than the listed ones, or a second wrapper (`sudo env rm`);
- here-documents and here-strings (`bash <<EOF`: the body is skipped), and text inside quotes (`"$(rm x)"`);
- destroying a file's content: `> file`, `truncate`, `cp /dev/null file`, `sed -i`;
- two-step deletions: `mv <repo file> ~/tmp-work/x` then `rm ~/tmp-work/x`, or a link made and deleted through;
- a `cd` that fails, or runs in a pipeline, after `||` or in the background (it still counts);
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

The command is the one the model wrote, before the rewrite, with `\`, tab and newline escaped as in the log (`\\`, `\t`, `\n`). Calls without a command get no line. When the line can't be written, the call is blocked: exit 2, with the reason on stderr. `-c` and `--check` never write to it.

## Other limits

- In the modes that only check, allowed commands run in the session's own shell: no benchmark lock, a `cd` carries over, and the command is logged once, as `--hook`.
- When `tools/run-sh.c` changed but doesn't compile, every call tries again (a second or two) and then runs the old build with a warning.
- The log grows without limit.
