// CPU work on several threads: for questions asked of the scene per pixel or per camera (ray casts).
// Reference: docs/code/shotrun.md

#ifndef WORKERS_H
#define WORKERS_H

// fn(ctx, i) for every i in 0 .. count - 1, in any order and on several threads at once; back when all
// are done. fn only reads the scene and writes what belongs to its i; it can't report an error itself
// (the last error is per thread). When no thread can be made, the caller does all the work.
void WorkersRun(int count, void (*fn)(void *ctx, int i), void *ctx);

#endif
