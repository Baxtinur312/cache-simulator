#include "trace.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void trace_init(Trace *t) {
    if (!t) return;
    t->events = NULL;
    t->count = 0;
    t->capacity = 0;
}

void trace_free(Trace *t) {
    if (!t) return;
    free(t->events);
    t->events = NULL;
    t->count = 0;
    t->capacity = 0;
}

bool trace_push(Trace *t, char op, uint64_t addr, size_t size) {
    if (!t) return false;
    if (t->count == t->capacity) {
        size_t next_cap = (t->capacity == 0) ? 1024 : t->capacity * 2;
        TraceEvent *buf = (TraceEvent *)realloc(t->events, next_cap * sizeof(TraceEvent));
        if (!buf) return false;
        t->events = buf;
        t->capacity = next_cap;
    }
    t->events[t->count].op = op;
    t->events[t->count].addr = addr;
    t->events[t->count].size = size;
    t->count++;
    return true;
}

bool trace_load_file(const char *path, Trace *out_trace) {
    if (!path || !out_trace) return false;
    FILE *fp = fopen(path, "r");
    if (!fp) return false;

    trace_init(out_trace);
    char line[256];
    while (fgets(line, sizeof(line), fp)) {
        char *p = line;
        while (*p && isspace((unsigned char)*p)) p++;
        if (*p == '\0' || *p == '#' || *p == '=') continue;

        char op = (char)toupper((unsigned char)*p);
        if (op != 'I' && op != 'L' && op != 'S' && op != 'M') continue;
        p++;
        while (*p && isspace((unsigned char)*p)) p++;

        char *endptr = NULL;
        unsigned long long addr = strtoull(p, &endptr, 16);
        if (endptr == p) continue;

        size_t size = 8;
        if (*endptr == ',') {
            unsigned long parsed_size = strtoul(endptr + 1, NULL, 10);
            if (parsed_size > 0) size = (size_t)parsed_size;
        }

        if (!trace_push(out_trace, op, (uint64_t)addr, size)) {
            fclose(fp);
            trace_free(out_trace);
            return false;
        }
    }

    fclose(fp);
    return true;
}

bool trace_save_file(const char *path, const Trace *trace) {
    if (!path || !trace) return false;
    FILE *fp = fopen(path, "w");
    if (!fp) return false;
    fprintf(fp, "# Valgrind-compatible memory access trace (%zu events)\n", trace->count);
    for (size_t i = 0; i < trace->count; ++i) {
        const TraceEvent *e = &trace->events[i];
        fprintf(fp, " %c %llx,%zu\n", e->op, (unsigned long long)e->addr, e->size);
    }
    fclose(fp);
    return true;
}

static uint32_t rng_next(uint32_t *state) {
    *state = (*state) * 1664525u + 1013904223u;
    return *state;
}

bool trace_generate_workload(const char *name, Trace *out_trace) {
    if (!name || !out_trace) return false;
    trace_init(out_trace);

    const uint64_t base = 0x10000000ULL;

    if (strcmp(name, "sequential") == 0) {
        /* 2 passes over a 32 KB array of 8-byte doubles (8192 accesses) */
        for (int pass = 0; pass < 2; ++pass) {
            for (size_t i = 0; i < 4096; ++i) {
                char op = (i % 4 == 0) ? 'M' : 'L';
                if (!trace_push(out_trace, op, base + i * 8ULL, 8)) return false;
            }
        }
        return true;
    }

    if (strcmp(name, "matrix-row") == 0) {
        /* 128 x 128 double matrix (128 KB): row-major read + accumulate */
        const size_t N = 128;
        for (size_t r = 0; r < N; ++r) {
            for (size_t c = 0; c < N; ++c) {
                uint64_t addr = base + (r * N + c) * 8ULL;
                char op = ((r + c) % 5 == 0) ? 'S' : 'L';
                if (!trace_push(out_trace, op, addr, 8)) return false;
            }
        }
        return true;
    }

    if (strcmp(name, "matrix-col") == 0) {
        /* 128 x 128 double matrix (128 KB): column-major traversal (stride 1024 B) */
        const size_t N = 128;
        for (size_t c = 0; c < N; ++c) {
            for (size_t r = 0; r < N; ++r) {
                uint64_t addr = base + (r * N + c) * 8ULL;
                char op = ((r + c) % 5 == 0) ? 'S' : 'L';
                if (!trace_push(out_trace, op, addr, 8)) return false;
            }
        }
        return true;
    }

    if (strcmp(name, "conflict-storm") == 0) {
        /*
         * 6 distinct arrays spaced by 8192 bytes (power-of-2 stride) hammering
         * identical set indices in direct-mapped / 2-way caches, while fitting
         * easily into an 8-way or 16 KB+ cache!
         */
        for (int iter = 0; iter < 1500; ++iter) {
            for (size_t k = 0; k < 6; ++k) {
                uint64_t offset = (uint64_t)((iter % 16) * 64);
                uint64_t addr = base + k * 8192ULL + offset;
                char op = (k == 5) ? 'S' : 'L';
                if (!trace_push(out_trace, op, addr, 8)) return false;
            }
        }
        return true;
    }

    if (strcmp(name, "working-set") == 0) {
        /*
         * Mixed temporal-locality workload:
         * 70% hot working set (6 KB = 96 lines), 20% warm set (24 KB),
         * 10% streaming cold scans (evicts FIFO/random victims aggressively).
         */
        uint32_t rng = 0xC05E211u;
        uint64_t stream_cursor = 0;
        for (int step = 0; step < 25000; ++step) {
            uint32_t r = rng_next(&rng) % 100u;
            uint64_t addr = 0;
            char op = (rng_next(&rng) % 4u == 0u) ? 'S' : 'L';
            if (r < 70u) {
                /* Zipf-like skewed hot lines */
                uint32_t u = rng_next(&rng) % 100u;
                uint64_t line = (u < 50u) ? (rng_next(&rng) % 24u) : (rng_next(&rng) % 96u);
                addr = base + line * 64ULL;
            } else if (r < 90u) {
                uint64_t line = 96u + (rng_next(&rng) % 384u);
                addr = base + line * 64ULL;
            } else {
                addr = base + 0x400000ULL + (stream_cursor++ * 64ULL);
            }
            if (!trace_push(out_trace, op, addr, 8)) return false;
        }
        return true;
    }

    return false;
}

static void apply_event_cache(const TraceEvent *e, Cache *cache, bool include_instructions) {
    switch (e->op) {
        case 'I':
            if (include_instructions) cache_access(cache, e->addr, e->size, ACCESS_READ);
            break;
        case 'L':
            cache_access(cache, e->addr, e->size, ACCESS_READ);
            break;
        case 'S':
            cache_access(cache, e->addr, e->size, ACCESS_WRITE);
            break;
        case 'M':
            cache_access(cache, e->addr, e->size, ACCESS_READ);
            cache_access(cache, e->addr, e->size, ACCESS_WRITE);
            break;
        default:
            break;
    }
}

void trace_replay_cache(const Trace *trace, Cache *cache, bool include_instructions) {
    if (!trace || !cache) return;
    for (size_t i = 0; i < trace->count; ++i) {
        apply_event_cache(&trace->events[i], cache, include_instructions);
    }
}

void trace_replay_hierarchy(const Trace *trace, CacheHierarchy *h, bool include_instructions) {
    if (!trace || !h) return;
    for (size_t i = 0; i < trace->count; ++i) {
        const TraceEvent *e = &trace->events[i];
        switch (e->op) {
            case 'I':
                if (include_instructions) hierarchy_access(h, e->addr, e->size, ACCESS_READ);
                break;
            case 'L':
                hierarchy_access(h, e->addr, e->size, ACCESS_READ);
                break;
            case 'S':
                hierarchy_access(h, e->addr, e->size, ACCESS_WRITE);
                break;
            case 'M':
                hierarchy_access(h, e->addr, e->size, ACCESS_READ);
                hierarchy_access(h, e->addr, e->size, ACCESS_WRITE);
                break;
            default:
                break;
        }
    }
}
