# `tools/stub-model.c`: a stand-in for an AI model

`build/tools/stub-model` is a small server on 127.0.0.1 that speaks the OpenAI-compatible protocol (chat completions and responses) and answers from a script. With it an AI program such as OpenCode or Codex can be tested without a real model: no cost, no network, the same answers every time. It records every request and never runs anything itself. Built by `./build.sh --tools stub-model`. Overview of all the tools: [architecture.md §8](../architecture.md#8-tools).

## Usage

```
stub-model --script <file> --log <folder> [--port <n>] [--port-file <file>]
```

| Flag | Meaning |
|---|---|
| `--script <file>` | What to answer (below) |
| `--log <folder>` | Every request's body goes to `<folder>/0001.json`, `0002.json`, ... |
| `--port <n>` | The port; 0 (the default) takes any free one |
| `--port-file <file>` | Gets the port's number once the server listens |

It runs until it is killed and prints a line per request. Point the AI program's settings at `http://127.0.0.1:<port>/v1`. Exit codes: 1 when it can't start, 2 for a usage error or a mistake in the script.

## The script

One step per line. `#` starts a comment line.

```
when CHILD-TASK
shell echo from the subagent
text child done

when *
plain A title
shell xdotool version
tool read {"path":"pic.png"}
text DONE: line 1\nline 2
```

`when <text>` starts a section. A request is answered by the first section whose text is anywhere in it; `*` matches every request. Which step it gets depends on how many answers the conversation already holds, so a resumed session goes on where it was. After the last step the answer is `stub-model: the script has no more steps`.

| Step | Answer |
|---|---|
| `text <reply>` | A text. `\n` is a line break. |
| `shell <command>` | A call of the program's shell tool, whatever it is called (`bash`, `exec_command`, `shell_command`, `shell`; in Codex's "code mode" a script that calls it) |
| `tool <name> <JSON>` | A call of this tool. `<space>.<name>` names a tool in a group (`collaboration.spawn_agent`). `{session}` in the JSON becomes the number after the last `session ID ` in the conversation. |
| `custom <name> <text>` | A call of a tool that takes free text (`functions.exec`) |
| `error <status> <message>` | An HTTP error, such as `error 429 too many requests` |
| `hang <seconds>` | No answer; the connection closes after this time |
| `drop` | The connection closes at once |
| `plain <text>` | Not a step: what the section answers to a request that offers no tools, such as OpenCode's request for a title (default: `stand-in`) |
