/*
 * Compiler reordering example (with compiler barrier)
 */

#include <assert.h>
#include <stdbool.h>

/* Same definition as PostgreSQL uses for GCC (src/include/port/atomics/generic-gcc.h) */
#define pg_compiler_barrier() __asm__ __volatile__("" ::: "memory")

/* Stand-in for PostgreSQL's Assert() macro */
#define Assert(condition) assert(condition)

typedef struct SharedState
{
    int  tuples;
    bool done;
} SharedState;

/* Executed by CPU 1, 'shared' points to shared memory */
void writer(SharedState *shared, int pages, int tuples_per_page)
{
    shared->tuples = pages * tuples_per_page;
    pg_compiler_barrier();
    shared->done = true;
}

/* Executed by CPU 2, 'shared' points to shared memory */
void reader(SharedState *shared)
{
    while (!shared->done)
        pg_compiler_barrier();

    Assert(shared->tuples != 0);
}
