// The words of a line in the small text files monolith is given (--shot-list, --ask), taken from left to
// right, and the error of a wrong one with its file and line.
// Reference: docs/code/shotlist.md

#ifndef WORDS_H
#define WORDS_H

#include "monolith_scene.h"

typedef struct {
    const char *file;           // the list, or the flag
    int line;                   // 0: a flag
    const char *form;           // how the line is written, for messages
    char *rest;
} Words;

// Sets the error of this line: "file:line: message", or "monolith: --flag: message". Returns 1
unsigned char MS_PRINTF_LIKE(2, 3) WordsBad(const Words *w, const char *fmt, ...);
// The next word, cut out of the line; NULL at its end
char *WordsNext(Words *w);
// Takes the next word if it is `word`
bool WordsTake(Words *w, const char *word);
// These read numbers named `what` in the message. 0: read; 1: wrong or missing (the error is set)
unsigned char WordsNumber(Words *w, const char *what, double *out);
unsigned char WordsFloats(Words *w, const char *const *what, int count, float *out);
// `word` (NULL: missing) as a whole number of least .. most
unsigned char WordsWhole(const Words *w, const char *what, const char *word, int least, int most, int *out);
// `word` as [<file>:]<line> of a map: *file is a heap string, or left alone without one
unsigned char WordsMapLine(const Words *w, const char *word, char **file, int *line);

#endif
