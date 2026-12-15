// The AI programs monolith can start (MONOLITH_AI=claude|opencode|codex): one table with everything that
// differs between them, used by the editor (launcher.c, classifier.c) and the tools (request-runner,
// ai-prompt). Plain C on libc: no raylib, no nob.h. A tool includes aiprogram.c itself.
// Reference: docs/ai-programs.md (design, setup), docs/code/aiprogram.md
#ifndef MONOLITH_AIPROGRAM_H
#define MONOLITH_AIPROGRAM_H

#include <stdbool.h>
#include <stddef.h>

// One program. The order of the table is the order MONOLITH_AI's error message lists them in.
typedef struct {
    const char *name;           // the value of MONOLITH_AI, and the folder prompts/<name>/
    const char *title;          // in texts for people: "Claude Code"
    const char *command;        // the program looked for in PATH
    const char *alt;            // a second name looked for in PATH when `command` isn't there or doesn't run (NULL: none)
    const char *home;           // and, when PATH has none, under $HOME (NULL: nowhere else)
    const char *pathEnv;        // the variable that names another program file (tests: a stub)
    const char *tierModels[3];  // fast, default, heavy without MONOLITH_MODEL_*; NULL: no model is passed
                                // and the program uses the one its own configuration sets
    bool startsReported;        // its output says when a shell command starts (false: only that one has ended)
    bool runner;                // its requests go through build/tools/request-runner (false: the coordinator)
    const char *sessionEnv;     // set in the shells of its sessions, to the session's id (NULL: agent-run doesn't
                                // serve it: Claude Code has subagents of its own)
} AiProgram;

extern const AiProgram AI_PROGRAMS[];
extern const int AI_PROGRAM_COUNT;

// The program MONOLITH_AI names (unset or empty: claude). NULL: no such program (AI_PROGRAMS has the names).
const AiProgram *AiCurrent(void);
const AiProgram *AiByName(const char *name);

// Is the program installed? Its absolute path as a heap string, or NULL. Looks at pathEnv, PATH, then home.
char *AiFind(const AiProgram *p);
// The sentence for people when AiFind found nothing: the file pathEnv names, or every name and folder tried.
char *AiNotFound(const AiProgram *p);

// --- Argument lists ---------------------------------------------------------------------------------

// A command line as an argument list, argv[0] first, always NULL-terminated; every string is its own copy.
typedef struct {
    char **items;
    size_t count, capacity;
    bool failed;                // out of memory somewhere on the way: don't run it
} AiArgs;

void AiArg(AiArgs *a, const char *text);
void AiArgsFree(AiArgs *a);

// One request, without a person at the terminal: the prompt goes to stdin, the events come out on stdout,
// one JSON object per line (AiReadLine). model NULL or "": none is passed. session: the id to go on with, or
// NULL for a new one. Run it in the repo root. Not for claude (its requests run under the coordinator).
void AiRequestArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *session);

// The same for a helper that may only read (agent-run --read-only): OpenCode's agent `readonly` (read, glob,
// grep, skill; no shell, no edit), Codex's own sandbox `-s read-only`. a->failed for a program that can't
// enforce it.
void AiReadOnlyArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *session);

// Turns off every MCP server in Codex's own configuration for this command line (from any function above or
// below): they come from the developer's settings, and an unattended session calls them without asking. Runs
// `<path> mcp list` for their names (under a second, at most 10). Does nothing for another program.
void AiServersOff(const AiProgram *p, AiArgs *a, const char *path);

// The same program opened for a person in a terminal, with a first prompt (fixed text, never a request's).
// Not for claude (launcher.c's Launch has its flags, accounts and hooks).
void AiInteractiveArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model, const char *prompt);

// One answer without tools, for the classifier: the question on stdin, the events on stdout as above.
// instructions: the absolute path of the classifier's prompt; schema: the absolute path of a file with the
// answer's JSON schema (used where the program takes one). Not for claude (classifier.c has its flags).
void AiClassifyArgs(const AiProgram *p, AiArgs *a, const char *path, const char *model,
                    const char *instructions, const char *schema);

// --- Reading a run's output -------------------------------------------------------------------------

typedef enum {
    AI_ERROR_NONE,
    AI_ERROR_LOGIN,
    AI_ERROR_LIMIT,
    AI_ERROR_CONNECTION,        // the model's server can't be reached
    AI_ERROR_MODEL,             // no model is chosen, or there is none of that name
    AI_ERROR_OTHER
} AiErrorKind;

// A file the program's own file tools changed, outside a shell command
typedef struct {
    char *path;
    bool deleted;
    bool done;                  // the change has been made (false: it is about to be)
} AiChange;

// What the lines read so far say. Zero-initialised before the first line; AiReportFree at the end.
typedef struct {
    char *session;              // the session id, to resume it
    char *reply;                // the last text the model wrote: after the run, its final reply
    char *error;                // the message of the error that ended the run (NULL: none)
    AiErrorKind errorKind;
    // what this line reported (reset by every AiReadLine)
    char *command;              // a shell command that runs or ran, as the model wrote it
    char *commandWhole;         // the same with the guard still around it, when the program shows it so: what
                                // the model wrote if it had put the guard there itself (NULL: not shown)
    bool commandEnded;          // a shell command has ended
    char *commandFailed;        // one that was refused, or broken off while it ran
    char *server;               // a tool of an MCP server that was called: "<server>/<tool>"
    char *notice;               // a passing problem ("Reconnecting..."): the program tries again
    AiErrorKind noticeKind;
    AiChange *changes;          // every file it changed (one line can hold several)
    size_t changeCount;
} AiReport;

// One line of stdout (NUL-terminated, without its newline). A line that isn't a JSON object is ignored.
void AiReadLine(const AiProgram *p, AiReport *r, const char *line);
void AiReportFree(AiReport *r);

// --- Prompts ----------------------------------------------------------------------------------------

// The file with what only this program's sessions need to know, and the one for a model family on top of it
// (prompts/<program>/<start of the model name>.md, the longest match on the name after the last '/'), as
// heap strings with their paths under root; NULL when there is none.
char *AiPromptFile(const AiProgram *p, const char *root);
char *AiFamilyFile(const AiProgram *p, const char *root, const char *model);

// The classifier's prompt: prompts/<program>/classifier.md, else tools/classifier-prompt.md. Heap string.
char *AiClassifierFile(const AiProgram *p, const char *root);

// --- A small JSON reader (for the events above and for small JSON files) -------------------------------

// The value of `key` in the object at `object` (NULL: not there, or not an object). Points into the text.
const char *AiJsonMember(const char *object, const char *key);
// The elements of an array: *cursor is the array at first; NULL when there are no more.
const char *AiJsonElement(const char **cursor);
// The string at `value`, unescaped, as a heap string (NULL: not a string).
char *AiJsonString(const char *value);
// The string at `value` is exactly `text`.
bool AiJsonIs(const char *value, const char *text);

#endif // MONOLITH_AIPROGRAM_H
