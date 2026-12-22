#include "cache.h"
#include "trace.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void print_usage(const char *prog) {
    fprintf(stderr,
            "Usage: %s [options]\n"
            "  --workload <name>      sequential | matrix-row | matrix-col | conflict-storm | working-set\n"
            "  --trace <path>         Path to Valgrind-style memory trace file\n"
            "  --size <bytes>         L1 cache size in bytes (power of 2, default: 8192)\n"
            "  --block <bytes>        Block/line size in bytes (power of 2, default: 64)\n"
            "  --assoc <ways>         Associativity (power of 2, default: 4)\n"
            "  --repl <policy>        lru | fifo | plru | lfu (default: lru)\n"
            "  --write <policy>       wb | wt (default: wb)\n"
            "  --3c                   Enable Compulsory/Capacity/Conflict miss breakdown\n"
            "  --l2-size <bytes>      Optional L2 cache size (e.g. 65536)\n"
            "  --l2-assoc <ways>      Optional L2 associativity (default: 8)\n"
            "  --benchmark-csv <kind> assoc | matrix | policies | hierarchy\n",
            prog);
}

static bool parse_repl(const char *s, ReplacementPolicy *out) {
    if (strcmp(s, "lru") == 0) { *out = REPL_LRU; return true; }
    if (strcmp(s, "fifo") == 0) { *out = REPL_FIFO; return true; }
    if (strcmp(s, "plru") == 0) { *out = REPL_PLRU; return true; }
    if (strcmp(s, "lfu") == 0) { *out = REPL_LFU; return true; }
    return false;
}

static bool parse_write(const char *s, WritePolicy *out) {
    if (strcmp(s, "wb") == 0 || strcmp(s, "wb-wa") == 0) {
        *out = WRITE_BACK_ALLOCATE;
        return true;
    }
    if (strcmp(s, "wt") == 0 || strcmp(s, "wt-nwa") == 0) {
        *out = WRITE_THROUGH_NO_ALLOCATE;
        return true;
    }
    return false;
}

static void print_single_report(const char *label, const Cache *c, bool show_3c) {
    CacheStats s = cache_get_stats(c);
    printf("=== %s ===\n", label);
    printf("Geometry      : %zu sets | tag=%u bits, index=%u bits, offset=%u bits\n",
           cache_num_sets(c), cache_tag_bits(c), cache_index_bits(c), cache_offset_bits(c));
    printf("Accesses      : %llu (reads=%llu, writes=%llu)\n",
           (unsigned long long)s.accesses,
           (unsigned long long)s.reads,
           (unsigned long long)s.writes);
    printf("Hits / Misses : %llu / %llu (Hit Rate: %.2f%%, Miss Rate: %.2f%%)\n",
           (unsigned long long)s.hits,
           (unsigned long long)s.misses,
           cache_hit_rate(&s) * 100.0,
           cache_miss_rate(&s) * 100.0);
    if (show_3c) {
        printf("3C Breakdown  : compulsory=%llu, capacity=%llu, conflict=%llu\n",
               (unsigned long long)s.compulsory_misses,
               (unsigned long long)s.capacity_misses,
               (unsigned long long)s.conflict_misses);
    }
    printf("Traffic       : evictions=%llu, dirty_writebacks=%llu, read=%llu B, write=%llu B\n",
           (unsigned long long)s.evictions,
           (unsigned long long)s.dirty_writebacks,
           (unsigned long long)s.mem_read_bytes,
           (unsigned long long)s.mem_write_bytes);
    printf("AMAT          : %.2f cycles\n", cache_amat(c));
}

static int run_benchmark_csv(const char *kind) {
    if (strcmp(kind, "assoc") == 0) {
        /* Sweep cache size & associativity on conflict-storm with exact 3C breakdown */
        Trace t;
        trace_generate_workload("conflict-storm", &t);
        const size_t sizes[4] = {4096, 8192, 16384, 32768};
        const size_t assocs[5] = {1, 2, 4, 8, 16};
        printf("size_bytes,assoc,hits,misses,miss_rate,compulsory,capacity,conflict,amat\n");
        for (int si = 0; si < 4; ++si) {
            for (int ai = 0; ai < 5; ++ai) {
                CacheConfig cfg = {
                    .size_bytes = sizes[si],
                    .block_size = 64,
                    .associativity = assocs[ai],
                    .replacement = REPL_LRU,
                    .write_policy = WRITE_BACK_ALLOCATE,
                    .hit_latency_cycles = 1.0,
                    .miss_penalty_cycles = 100.0,
                    .track_3c = true
                };
                Cache *c = cache_create(&cfg);
                trace_replay_cache(&t, c, false);
                CacheStats st = cache_get_stats(c);
                printf("%zu,%zu,%llu,%llu,%.6f,%llu,%llu,%llu,%.3f\n",
                       sizes[si], assocs[ai],
                       (unsigned long long)st.hits, (unsigned long long)st.misses,
                       cache_miss_rate(&st),
                       (unsigned long long)st.compulsory_misses,
                       (unsigned long long)st.capacity_misses,
                       (unsigned long long)st.conflict_misses,
                       cache_amat(c));
                cache_destroy(c);
            }
        }
        trace_free(&t);
        return 0;
    }

    if (strcmp(kind, "matrix") == 0) {
        /* Compare row-major vs column-major across block sizes 16..256 B */
        Trace t_row, t_col;
        trace_generate_workload("matrix-row", &t_row);
        trace_generate_workload("matrix-col", &t_col);
        const size_t blocks[5] = {16, 32, 64, 128, 256};
        printf("layout,block_size,hits,misses,miss_rate,compulsory,capacity,conflict,amat\n");
        for (int b = 0; b < 5; ++b) {
            for (int m = 0; m < 2; ++m) {
                CacheConfig cfg = {
                    .size_bytes = 16384,
                    .block_size = blocks[b],
                    .associativity = 4,
                    .replacement = REPL_LRU,
                    .write_policy = WRITE_BACK_ALLOCATE,
                    .hit_latency_cycles = 1.0,
                    .miss_penalty_cycles = 100.0,
                    .track_3c = true
                };
                Cache *c = cache_create(&cfg);
                trace_replay_cache(m == 0 ? &t_row : &t_col, c, false);
                CacheStats st = cache_get_stats(c);
                printf("%s,%zu,%llu,%llu,%.6f,%llu,%llu,%llu,%.3f\n",
                       m == 0 ? "row_major" : "col_major",
                       blocks[b],
                       (unsigned long long)st.hits, (unsigned long long)st.misses,
                       cache_miss_rate(&st),
                       (unsigned long long)st.compulsory_misses,
                       (unsigned long long)st.capacity_misses,
                       (unsigned long long)st.conflict_misses,
                       cache_amat(c));
                cache_destroy(c);
            }
        }
        trace_free(&t_row);
        trace_free(&t_col);
        return 0;
    }

    if (strcmp(kind, "policies") == 0) {
        /* Compare LRU, FIFO, Tree-PLRU, LFU on working-set across cache sizes */
        Trace t;
        trace_generate_workload("working-set", &t);
        const size_t sizes[4] = {4096, 8192, 16384, 32768};
        const ReplacementPolicy repls[4] = {REPL_LRU, REPL_FIFO, REPL_PLRU, REPL_LFU};
        printf("size_bytes,policy,hits,misses,hit_rate,miss_rate,amat\n");
        for (int si = 0; si < 4; ++si) {
            for (int ri = 0; ri < 4; ++ri) {
                CacheConfig cfg = {
                    .size_bytes = sizes[si],
                    .block_size = 64,
                    .associativity = 8,
                    .replacement = repls[ri],
                    .write_policy = WRITE_BACK_ALLOCATE,
                    .hit_latency_cycles = 1.0,
                    .miss_penalty_cycles = 100.0,
                    .track_3c = false
                };
                Cache *c = cache_create(&cfg);
                trace_replay_cache(&t, c, false);
                CacheStats st = cache_get_stats(c);
                printf("%zu,%s,%llu,%llu,%.6f,%.6f,%.3f\n",
                       sizes[si], replacement_to_string(repls[ri]),
                       (unsigned long long)st.hits, (unsigned long long)st.misses,
                       cache_hit_rate(&st), cache_miss_rate(&st),
                       cache_amat(c));
                cache_destroy(c);
            }
        }
        trace_free(&t);
        return 0;
    }

    if (strcmp(kind, "hierarchy") == 0) {
        /* Compare L1-only vs L1+L2 across workloads */
        const char *wls[4] = {"sequential", "matrix-row", "matrix-col", "working-set"};
        printf("workload,config,l1_miss_rate,l2_miss_rate,mem_write_bytes,amat\n");
        for (int wi = 0; wi < 4; ++wi) {
            Trace t;
            trace_generate_workload(wls[wi], &t);

            CacheConfig l1_cfg = {
                .size_bytes = 8192, .block_size = 64, .associativity = 4,
                .replacement = REPL_LRU, .write_policy = WRITE_BACK_ALLOCATE,
                .hit_latency_cycles = 1.0, .miss_penalty_cycles = 100.0, .track_3c = false
            };
            CacheConfig l2_cfg = {
                .size_bytes = 65536, .block_size = 64, .associativity = 8,
                .replacement = REPL_LRU, .write_policy = WRITE_BACK_ALLOCATE,
                .hit_latency_cycles = 12.0, .miss_penalty_cycles = 100.0, .track_3c = false
            };

            CacheHierarchy *h1 = hierarchy_create(&l1_cfg, NULL, 100.0);
            trace_replay_hierarchy(&t, h1, false);
            CacheStats s1 = cache_get_stats(h1->l1);
            printf("%s,L1_8KB_only,%.6f,1.000000,%llu,%.3f\n",
                   wls[wi], cache_miss_rate(&s1),
                   (unsigned long long)s1.mem_write_bytes, hierarchy_amat(h1));
            hierarchy_destroy(h1);

            CacheHierarchy *h2 = hierarchy_create(&l1_cfg, &l2_cfg, 100.0);
            trace_replay_hierarchy(&t, h2, false);
            CacheStats s2_l1 = cache_get_stats(h2->l1);
            CacheStats s2_l2 = cache_get_stats(h2->l2);
            printf("%s,L1_8KB+L2_64KB,%.6f,%.6f,%llu,%.3f\n",
                   wls[wi], cache_miss_rate(&s2_l1), cache_miss_rate(&s2_l2),
                   (unsigned long long)s2_l2.mem_write_bytes, hierarchy_amat(h2));
            hierarchy_destroy(h2);

            trace_free(&t);
        }
        return 0;
    }

    fprintf(stderr, "Unknown benchmark kind: %s\n", kind);
    return 1;
}

int main(int argc, char **argv) {
    const char *workload = "working-set";
    const char *trace_path = NULL;
    const char *bench_kind = NULL;

    CacheConfig l1_cfg = {
        .size_bytes = 8192,
        .block_size = 64,
        .associativity = 4,
        .replacement = REPL_LRU,
        .write_policy = WRITE_BACK_ALLOCATE,
        .hit_latency_cycles = 1.0,
        .miss_penalty_cycles = 100.0,
        .track_3c = false
    };
    size_t l2_size = 0;
    size_t l2_assoc = 8;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--workload") == 0 && i + 1 < argc) {
            workload = argv[++i];
        } else if (strcmp(argv[i], "--trace") == 0 && i + 1 < argc) {
            trace_path = argv[++i];
        } else if (strcmp(argv[i], "--size") == 0 && i + 1 < argc) {
            l1_cfg.size_bytes = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--block") == 0 && i + 1 < argc) {
            l1_cfg.block_size = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--assoc") == 0 && i + 1 < argc) {
            l1_cfg.associativity = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--repl") == 0 && i + 1 < argc) {
            if (!parse_repl(argv[++i], &l1_cfg.replacement)) {
                fprintf(stderr, "Invalid replacement policy.\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--write") == 0 && i + 1 < argc) {
            if (!parse_write(argv[++i], &l1_cfg.write_policy)) {
                fprintf(stderr, "Invalid write policy.\n");
                return 1;
            }
        } else if (strcmp(argv[i], "--3c") == 0) {
            l1_cfg.track_3c = true;
        } else if (strcmp(argv[i], "--l2-size") == 0 && i + 1 < argc) {
            l2_size = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--l2-assoc") == 0 && i + 1 < argc) {
            l2_assoc = (size_t)strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--benchmark-csv") == 0 && i + 1 < argc) {
            bench_kind = argv[++i];
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_usage(argv[0]);
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            print_usage(argv[0]);
            return 1;
        }
    }

    if (bench_kind) {
        return run_benchmark_csv(bench_kind);
    }

    if (!cache_config_valid(&l1_cfg)) {
        fprintf(stderr, "Invalid L1 cache configuration (must use powers of 2).\n");
        return 1;
    }

    Trace trace;
    if (trace_path) {
        if (!trace_load_file(trace_path, &trace)) {
            fprintf(stderr, "Failed to load trace file: %s\n", trace_path);
            return 1;
        }
    } else {
        if (!trace_generate_workload(workload, &trace)) {
            fprintf(stderr, "Unknown workload: %s\n", workload);
            return 1;
        }
    }

    if (l2_size > 0) {
        CacheConfig l2_cfg = {
            .size_bytes = l2_size,
            .block_size = l1_cfg.block_size,
            .associativity = l2_assoc,
            .replacement = l1_cfg.replacement,
            .write_policy = WRITE_BACK_ALLOCATE,
            .hit_latency_cycles = 12.0,
            .miss_penalty_cycles = 100.0,
            .track_3c = false
        };
        CacheHierarchy *h = hierarchy_create(&l1_cfg, &l2_cfg, 100.0);
        if (!h) {
            fprintf(stderr, "Invalid L2 cache configuration.\n");
            trace_free(&trace);
            return 1;
        }
        trace_replay_hierarchy(&trace, h, false);
        print_single_report("L1 Cache", h->l1, l1_cfg.track_3c);
        printf("\n");
        print_single_report("L2 Cache", h->l2, false);
        printf("\nCombined Hierarchy AMAT: %.2f cycles\n", hierarchy_amat(h));
        hierarchy_destroy(h);
    } else {
        Cache *c = cache_create(&l1_cfg);
        trace_replay_cache(&trace, c, false);
        print_single_report("CPU Cache Simulation Report", c, l1_cfg.track_3c);
        cache_destroy(c);
    }

    trace_free(&trace);
    return 0;
}
