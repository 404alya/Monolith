# `tests/unit/run_sh_test.c`: the test of run-sh

The test of `tools/run-sh.c` (`build/run-sh.o`; [run-sh.md](run-sh.md)). `./build.sh test run_sh` ([nob.md](nob.md), region "Unit tests") builds `run-sh.c` twice into `build/unit/run_sh/` (`run-sh.o` with the flags of `./build.sh --tools`, `run-sh-san.o` with ASan + UBSan) and calls

```
build/unit/run_sh/run_sh_test <run-sh.o> <run-sh-san.o> <out folder> <repo root>
```

## What it checks

1. **The rules table.** Every command line in `CASES` goes through `run-sh.o --check` (which never runs them), with the repo root as the working directory and with both builds; the decision (allowed / refused, and the rule's name in the refusal) must be the expected one. The table covers each rule's typical refusals and allowed cases, and the commands sessions run every day (the must-pass list). It has no rows for evasions (nested shells, interpreters, more wrappers): run-sh.o guards against ordinary mistakes and doesn't look for them ([run-sh.md](run-sh.md#what-it-doesnt-see)). The sanitizer build's runs fail on any leak, UBSan or ASan report (LeakSanitizer's exit code differs from 0 / 126), so "zero leaks" covers run-sh.o itself. `<scratch>` in a case is the test's scratch folder (see below), which is also run-sh.o's scratch folder (the test runs it with `MONOLITH_TMP` set to it) and holds a real symlink to the repo (`link-to-repo`) and one to `/` (`link-to-root`) for the ways out of the scratch folder.
2. **`-c` passes everything through:** `-c 'exit 7'` exits 7, stdin reaches the command, the arguments after the command are `$0 $1`, a refused command exits 126 with the refusal on stderr and runs nothing, and `-c 'sleep 30'` stops on SIGTERM and on SIGINT.
3. **The benchmark lock:** a `--bench` run (a fake monolith: `<scratch>/fakebin/monolith`, a link to `true`) holds the lock until its shell ends; a second one at the same time is refused, and runs once the first has ended.
4. **The log:** every decision above is in `<out>/state/log` (`RUN_SH_DIR` points run-sh.o there, so the real `build/run-sh/log` is untouched).
5. **The hook:** JSON on stdin, the exact answer on stdout (plain, already wrapped, `run_in_background` and `timeout` kept, single quotes, JSON escapes, Monitor, a WebSocket Monitor, a refused command, the permission modes that only check, `--rewrite all`, input that isn't JSON).
6. **The gio hint:** `rm src/x`, `rm $X`, `git clean -fd`, `git rm src/x` (hints that name `gio trash`) and `git reset --hard` (one that doesn't) through `--check` with `PATH` set to `<scratch>/gio-found` (a stand-in `gio`, a link to `/bin/true`) and to `<scratch>/gio-missing` (empty): each is refused with exit 126 and its rule both times, and only the gio hints end in `; gio not found in PATH: install it (…)`, only with gio missing. Then the hook's deny reason for `rm -rf src` with gio missing, exactly.

7. **The scratch setting:** with `HOME` pointing at a fresh folder inside the test's scratch folder, the same command through both builds under different `MONOLITH_TMP` values. Unset: the scratch folder is `~/tmp-work` (made with mode 0700 on first use), `rm -rf ~/tmp-work/run-sh-probe` and `~/tmp-work/a/b` and a write there are allowed, while `~/tmp-work/../x`, `~/tmp-work` itself, `~/x` and `/tmp/x` are refused (the `/tmp` refusal says it is a tmpfs) and `echo x > ~/f` is refused with a hint at `tmp-work/`. Set to `~/other`: deletion works there and no longer in `~/tmp-work`. Set to a folder that can't be made (under a plain file): every deletion is refused with "can't be made", while writes under `/tmp` and in the repo stay allowed. Set to `/`, to `$HOME` or to a folder that holds the repo: no deletion is allowed at all, and the refusal says the folder is `/` or holds `$HOME` or the repo.

Exit 0 when everything passed, 1 otherwise (each failure printed with what came back).

## The scratch folder

`<scratch folder>/run-sh-test/` (the project's scratch folder: `$MONOLITH_TMP`, else `~/tmp-work`; [run-sh.md](run-sh.md#the-scratch-folder)) is reused between runs and never deleted by the test (nothing in this repo deletes with `rm`). A `link-to-repo` left there by a run from another checkout (a worktree) is made to point at this repo again before the cases run. Run the test in the main checkout: in a worktree under the scratch folder, run-sh allows deletion in the repo and the rows that expect a refusal fail.
