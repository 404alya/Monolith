// The words of a line in the small text files monolith is given (--shot-list, --ask), and their errors.
// Reference: docs/code/shotlist.md

#include "words.h"
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

#define COORD_LIMIT 1e6         // as the numbers of --eye and --look
#define BLANKS      " \t\r\v\f"

// The error of this line: "file:line: message", or "monolith: --flag: message". Returns 1
unsigned char WordsBad(const Words *w, const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    va_list again;
    va_copy(again, args);
    int n = vsnprintf(NULL, 0, fmt, args);
    va_end(args);
    char *text = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (text) vsnprintf(text, (size_t)n + 1, fmt, again);
    va_end(again);
    const char *says = text ? text : "out of memory";
    if (w->line > 0) MS_SetError("%s:%d: %s", w->file, w->line, says);
    else MS_SetError("monolith: %s: %s", w->file, says);
    free(text);
    return 1;
}

// The next word, cut out of the line; NULL at its end
char *WordsNext(Words *w)
{
    char *word = w->rest + strspn(w->rest, BLANKS);
    if (!*word) return NULL;
    char *end = word + strcspn(word, BLANKS);
    w->rest = *end ? end + 1 : end;
    *end = '\0';
    return word;
}

// Takes the next word if it is `word`
bool WordsTake(Words *w, const char *word)
{
    const char *at = w->rest + strspn(w->rest, BLANKS);
    size_t n = strcspn(at, BLANKS);
    if (n != strlen(word) || strncmp(at, word, n) != 0) return false;
    WordsNext(w);
    return true;
}

// Reads the next word as a number named `what` in the message. 0: read; 1: not one
unsigned char WordsNumber(Words *w, const char *what, double *out)
{
    const char *word = WordsNext(w);
    if (!word) return WordsBad(w, "%s is missing: %s", what, w->form);
    char *end;
    *out = strtod(word, &end);
    if (end == word || *end || !isfinite(*out)) return WordsBad(w, "%s: '%s' is not a number", what, word);
    if (fabs(*out) > COORD_LIMIT) return WordsBad(w, "%s: %s is out of range (%g .. %g)", what, word, -COORD_LIMIT, COORD_LIMIT);
    return 0;
}

unsigned char WordsFloats(Words *w, const char *const *what, int count, float *out)
{
    for (int k = 0; k < count; k++) {
        double v;
        if (WordsNumber(w, what[k], &v) != 0) return 1;
        out[k] = (float)v;
    }
    return 0;
}

// `word` as a whole number of least .. most. 0: read; 1: not one
unsigned char WordsWhole(const Words *w, const char *what, const char *word, int least, int most, int *out)
{
    if (!word) return WordsBad(w, "%s is missing: %s", what, w->form);
    char *end;
    errno = 0;
    long v = strtol(word, &end, 10);
    if (end == word || *end || errno == ERANGE) return WordsBad(w, "%s: '%s' is not a whole number", what, word);
    if (v < least || v > most) return WordsBad(w, "%s: %s is out of range (%d .. %d)", what, word, least, most);
    *out = (int)v;
    return 0;
}

unsigned char WordsMapLine(const Words *w, const char *word, char **file, int *line)
{
    const char *colon = strrchr(word, ':');
    if (WordsWhole(w, "map line", colon ? colon + 1 : word, 1, INT_MAX, line) != 0) return 1;
    if (!colon) return 0;
    while (word[0] == '.' && word[1] == '/') word += 2;
    *file = MS_StrNDup(word, (size_t)(colon > word ? colon - word : 0));
    return *file ? 0 : WordsBad(w, "out of memory");
}
