#ifndef CACHE_SIM_TRACE_H
#define CACHE_SIM_TRACE_H

#include "cache.h"
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char op;          /* 'I', 'L', 'S', 'M' */
    uint64_t addr;
    size_t size;
} TraceEvent;

typedef struct {
    TraceEvent *events;
    size_t count;
    size_t capacity;
} Trace;

void trace_init(Trace *t);
void trace_free(Trace *t);
bool trace_push(Trace *t, char op, uint64_t addr, size_t size);

/* Parse Valgrind Lackey / Dinero-style trace file: e.g. " L 0x7ff00010,8" */
bool trace_load_file(const char *path, Trace *out_trace);

/* Save a trace to disk in standard Valgrind-compatible format */
bool trace_save_file(const char *path, const Trace *trace);

/* Built-in deterministic synthetic architecture workloads:
 *   "sequential", "matrix-row", "matrix-col", "conflict-storm", "working-set"
 */
bool trace_generate_workload(const char *name, Trace *out_trace);

/* Replay all events in a trace against a single cache or L1+L2 hierarchy */
void trace_replay_cache(const Trace *trace, Cache *cache, bool include_instructions);
void trace_replay_hierarchy(const Trace *trace, CacheHierarchy *h, bool include_instructions);

#ifdef __cplusplus
}
#endif

#endif /* CACHE_SIM_TRACE_H */
