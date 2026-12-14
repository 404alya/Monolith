// tools/ai-prompt.c -> build/tools/ai-prompt: prints what only one AI program's sessions need to know:
// prompts/<program>/MODEL.md and the file of its model's family, if there is one. The programs' own start
// hooks call it, so a session started by hand gets the same text as a request's.
// Reference: docs/code/ai-prompt.md

#define TOOL_SHARED "src/aiprogram.c", "src/aiprogram.h",
#include "tool.h"
#include "../src/aiprogram.c"

// Prints the file at path (a heap string, freed; NULL: nothing)
static void Print(char *path)
{
    Nob_String_Builder sb = {0};
    if (path && nob_read_entire_file(path, &sb)) fwrite(sb.items, 1, sb.count, stdout);
    nob_sb_free(sb);
    free(path);
}

int main(int argc, char **argv)
{
    ToolInit(argv, "ai-prompt", "ai-prompt");
    const AiProgram *program = argc >= 2 ? AiByName(argv[1]) : NULL;
    char *model = NULL;
    bool familyOnly = false, usage = !program;
    for (int i = 2; i < argc && !usage; i++) {
        if (strcmp(argv[i], "--family") == 0) familyOnly = true;
        else if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) model = strdup(argv[++i]);
        else if (strcmp(argv[i], "--hook") == 0) {
            // a start hook's JSON on stdin: {"model": "...", ...}
            Nob_String_Builder in = {0};
            char buf[4096];
            for (ssize_t n; (n = read(STDIN_FILENO, buf, sizeof buf)) > 0; ) nob_sb_append_buf(&in, buf, (size_t)n);
            nob_sb_append_null(&in);
            model = AiJsonString(AiJsonMember(in.items, "model"));
            nob_sb_free(in);
        } else usage = true;
    }
    if (usage) {
        fprintf(stderr, "usage: ai-prompt <program> [--family] [--model <name> | --hook]\n"
                        "Prints prompts/<program>/MODEL.md (not with --family) and the file of the model's family.\n");
        return 2;
    }
    if (!familyOnly) Print(AiPromptFile(program, gToolRoot));
    Print(AiFamilyFile(program, gToolRoot, model));
    free(model);
    return 0;
}
