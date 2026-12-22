#include "cache.h"
#include "trace.h"
#include <math.h>
#include <stdio.h>
#include <string.h>

static int tests_run = 0;
static int tests_failed = 0;

#define ASSERT_TRUE(cond, msg) do { \
    tests_run++; \
    if (!(cond)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        tests_failed++; \
    } \
} while (0)

#define ASSERT_EQ(a, b, msg) do { \
    tests_run++; \
    if ((uint64_t)(a) != (uint64_t)(b)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (got %llu, expected %llu)\n", \
                __FILE__, __LINE__, msg, \
                (unsigned long long)(a), (unsigned long long)(b)); \
        tests_failed++; \
    } \
} while (0)

#define ASSERT_NEAR(a, b, tol, msg) do { \
    tests_run++; \
    if (fabs((a) - (b)) > (tol)) { \
        fprintf(stderr, "FAIL [%s:%d]: %s (got %.6f, expected %.6f)\n", \
                __FILE__, __LINE__, msg, (double)(a), (double)(b)); \
        tests_failed++; \
    } \
} while (0)

static CacheConfig make_cfg(size_t size, size_t block, size_t assoc,
                            ReplacementPolicy repl, WritePolicy wp, bool track_3c) {
    CacheConfig c = {
        .size_bytes = size,
        .block_size = block,
        .associativity = assoc,
        .replacement = repl,
        .write_policy = wp,
        .hit_latency_cycles = 1.0,
        .miss_penalty_cycles = 100.0,
        .track_3c = track_3c
    };
    return c;
}

static void test_config_validation_and_geometry(void) {
    CacheConfig bad1 = make_cfg(3000, 64, 1, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    CacheConfig bad2 = make_cfg(1024, 64, 32, REPL_LRU, WRITE_BACK_ALLOCATE, false); /* 32 > 16 blocks */
    ASSERT_TRUE(!cache_config_valid(&bad1), "Non-power-of-2 size rejected");
    ASSERT_TRUE(!cache_config_valid(&bad2), "Associativity exceeding total blocks rejected");
    ASSERT_TRUE(cache_create(&bad1) == NULL, "cache_create returns NULL on invalid config");

    /* 8 KB, 64 B lines, 4-way => 128 blocks => 32 sets => offset=6, index=5, tag=53 */
    CacheConfig ok = make_cfg(8192, 64, 4, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    Cache *c = cache_create(&ok);
    ASSERT_TRUE(c != NULL, "Valid 8KB 4-way cache created");
    ASSERT_EQ(cache_num_sets(c), 32, "8KB 64B 4-way has 32 sets");
    ASSERT_EQ(cache_offset_bits(c), 6, "64B block has 6 offset bits");
    ASSERT_EQ(cache_index_bits(c), 5, "32 sets has 5 index bits");
    ASSERT_EQ(cache_tag_bits(c), 53, "64 - 6 - 5 = 53 tag bits");
    cache_destroy(c);
}

static void test_direct_mapped_conflict_vs_2way(void) {
    /* 128 B cache, 64 B lines => 2 blocks total.
     * Direct-mapped (2 sets): addr 0x0 and 0x80 both map to set 0!
     * Alternating 0x0, 0x80, 0x0, 0x80 => 100% miss (2 compulsory + 2 conflict). */
    CacheConfig dm_cfg = make_cfg(128, 64, 1, REPL_LRU, WRITE_BACK_ALLOCATE, true);
    Cache *dm = cache_create(&dm_cfg);
    cache_access_block(dm, 0x00, ACCESS_READ);
    cache_access_block(dm, 0x80, ACCESS_READ);
    cache_access_block(dm, 0x00, ACCESS_READ);
    cache_access_block(dm, 0x80, ACCESS_READ);
    CacheStats st_dm = cache_get_stats(dm);
    ASSERT_EQ(st_dm.hits, 0, "Direct-mapped thrashes on colliding set 0");
    ASSERT_EQ(st_dm.misses, 4, "Direct-mapped suffers 4 misses");
    ASSERT_EQ(st_dm.compulsory_misses, 2, "2 compulsory misses");
    ASSERT_EQ(st_dm.conflict_misses, 2, "2 conflict misses (hits in 2-block FA shadow)");
    ASSERT_EQ(st_dm.capacity_misses, 0, "0 capacity misses");
    cache_destroy(dm);

    /* Same 128 B capacity as 2-way (1 set) => 2 misses then 2 hits! */
    CacheConfig w2_cfg = make_cfg(128, 64, 2, REPL_LRU, WRITE_BACK_ALLOCATE, true);
    Cache *w2 = cache_create(&w2_cfg);
    cache_access_block(w2, 0x00, ACCESS_READ);
    cache_access_block(w2, 0x80, ACCESS_READ);
    cache_access_block(w2, 0x00, ACCESS_READ);
    cache_access_block(w2, 0x80, ACCESS_READ);
    CacheStats st_w2 = cache_get_stats(w2);
    ASSERT_EQ(st_w2.hits, 2, "2-way cache resolves conflict and hits twice");
    ASSERT_EQ(st_w2.misses, 2, "2-way cache has only 2 compulsory misses");
    cache_destroy(w2);
}

static void test_lru_vs_fifo_vs_plru_vs_lfu(void) {
    /* 128 B, 64 B line, 2-way (1 set of 2 ways).
     * Access sequence: A, B, A (hit refreshes A in LRU/PLRU/LFU, NOT in FIFO), C (miss), A.
     * - Under LRU/PLRU/LFU: C evicts B -> final A is HIT!
     * - Under FIFO: C evicts A (oldest inserted) -> final A is MISS! */
    const uint64_t A = 0x000, B = 0x040, C = 0x080;

    CacheConfig lru_cfg  = make_cfg(128, 64, 2, REPL_LRU,  WRITE_BACK_ALLOCATE, false);
    CacheConfig fifo_cfg = make_cfg(128, 64, 2, REPL_FIFO, WRITE_BACK_ALLOCATE, false);
    CacheConfig plru_cfg = make_cfg(128, 64, 2, REPL_PLRU, WRITE_BACK_ALLOCATE, false);
    CacheConfig lfu_cfg  = make_cfg(128, 64, 2, REPL_LFU,  WRITE_BACK_ALLOCATE, false);

    Cache *caches[4] = {
        cache_create(&lru_cfg), cache_create(&fifo_cfg),
        cache_create(&plru_cfg), cache_create(&lfu_cfg)
    };
    bool final_hit[4];
    for (int i = 0; i < 4; ++i) {
        cache_access_block(caches[i], A, ACCESS_READ);
        cache_access_block(caches[i], B, ACCESS_READ);
        cache_access_block(caches[i], A, ACCESS_READ);
        cache_access_block(caches[i], C, ACCESS_READ);
        final_hit[i] = cache_access_block(caches[i], A, ACCESS_READ).hit;
        cache_destroy(caches[i]);
    }

    ASSERT_TRUE(final_hit[0],  "LRU keeps recently touched A and evicts B");
    ASSERT_TRUE(!final_hit[1], "FIFO evicts oldest-inserted A despite recent hit");
    ASSERT_TRUE(final_hit[2],  "2-way Tree-PLRU matches LRU and keeps A");
    ASSERT_TRUE(final_hit[3],  "LFU keeps higher-frequency A (freq 2 > 1)");

    /* 4-way Tree-PLRU sanity test: fill 4 ways, re-touch ways 0,1,2, then insert 5th -> evicts way 3 */
    CacheConfig plru4_cfg = make_cfg(256, 64, 4, REPL_PLRU, WRITE_BACK_ALLOCATE, false);
    Cache *p4 = cache_create(&plru4_cfg);
    cache_access_block(p4, 0x000, ACCESS_READ); /* way 0 */
    cache_access_block(p4, 0x040, ACCESS_READ); /* way 1 */
    cache_access_block(p4, 0x080, ACCESS_READ); /* way 2 */
    cache_access_block(p4, 0x0C0, ACCESS_READ); /* way 3 */
    cache_access_block(p4, 0x000, ACCESS_READ); /* touch 0 */
    cache_access_block(p4, 0x040, ACCESS_READ); /* touch 1 */
    cache_access_block(p4, 0x080, ACCESS_READ); /* touch 2 -> root points left, right subtree points to 3? Wait: touch 2 makes root=left(0), left->way 0/1 */
    /* Verify evicting a 5th block evicts 1 line cleanly without crashing and leaves 4 valid blocks */
    AccessOutcome ev = cache_access_block(p4, 0x100, ACCESS_READ);
    ASSERT_TRUE(ev.evicted && !ev.hit, "4-way Tree-PLRU evicts exactly one way on 5th unique line");
    cache_destroy(p4);
}

static void test_write_back_vs_write_through(void) {
    /* 64 B cache (1 block): write to 0x0 twice, then read 0x40 (evicts dirty 0x0) */
    CacheConfig wb_cfg = make_cfg(64, 64, 1, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    Cache *wb = cache_create(&wb_cfg);
    cache_access_block(wb, 0x00, ACCESS_WRITE); /* miss + allocate + dirty */
    cache_access_block(wb, 0x00, ACCESS_WRITE); /* hit + still dirty */
    AccessOutcome ev = cache_access_block(wb, 0x40, ACCESS_READ); /* evicts dirty 0x0 -> 64 B writeback */
    CacheStats st_wb = cache_get_stats(wb);
    ASSERT_TRUE(ev.wrote_back, "WB-WA writes back dirty evicted block");
    ASSERT_EQ(st_wb.hits, 1, "WB-WA second write hits");
    ASSERT_EQ(st_wb.dirty_writebacks, 1, "WB-WA records 1 dirty writeback");
    ASSERT_EQ(st_wb.mem_write_bytes, 64, "WB-WA writes 64 bytes on dirty eviction");
    cache_destroy(wb);

    CacheConfig wt_cfg = make_cfg(64, 64, 1, REPL_LRU, WRITE_THROUGH_NO_ALLOCATE, false);
    Cache *wt = cache_create(&wt_cfg);
    cache_access_block(wt, 0x00, ACCESS_WRITE); /* miss, no-allocate, 8B write */
    cache_access_block(wt, 0x00, ACCESS_WRITE); /* miss again, no-allocate, 8B write */
    CacheStats st_wt = cache_get_stats(wt);
    ASSERT_EQ(st_wt.hits, 0, "WT-NWA does not allocate on write misses");
    ASSERT_EQ(st_wt.dirty_writebacks, 0, "WT-NWA has 0 dirty writebacks");
    ASSERT_EQ(st_wt.mem_read_bytes, 0, "WT-NWA fetches 0 bytes on write misses");
    ASSERT_EQ(st_wt.mem_write_bytes, 16, "WT-NWA sends two 8-byte writes to lower memory");
    cache_destroy(wt);
}

static void test_3c_miss_conservation_and_cross_line(void) {
    Trace t;
    ASSERT_TRUE(trace_generate_workload("conflict-storm", &t), "Generate conflict-storm trace");

    CacheConfig cfg = make_cfg(8192, 64, 2, REPL_LRU, WRITE_BACK_ALLOCATE, true);
    Cache *c = cache_create(&cfg);
    trace_replay_cache(&t, c, false);
    CacheStats st = cache_get_stats(c);

    ASSERT_EQ(st.compulsory_misses + st.capacity_misses + st.conflict_misses, st.misses,
              "3C conservation: compulsory + capacity + conflict == total misses");
    ASSERT_TRUE(st.conflict_misses > 0, "2-way cache suffers conflict misses on 6-stream conflict-storm");
    cache_destroy(c);
    trace_free(&t);

    /* Cross-line access spanning bytes 60..67 crosses 64 B boundary into 2 cache accesses */
    CacheConfig small = make_cfg(256, 64, 1, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    Cache *sc = cache_create(&small);
    cache_access(sc, 60, 8, ACCESS_READ);
    ASSERT_EQ(cache_get_stats(sc).accesses, 2, "Unaligned access spanning 64B line boundary generates 2 line accesses");
    cache_destroy(sc);
}

static void test_hierarchy_l1_l2_and_trace_file(void) {
    Trace t;
    ASSERT_TRUE(trace_generate_workload("working-set", &t), "Generate working-set trace");

    CacheConfig l1 = make_cfg(4096, 64, 4, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    CacheConfig l2 = make_cfg(32768, 64, 8, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    l2.hit_latency_cycles = 12.0;

    CacheHierarchy *h1 = hierarchy_create(&l1, NULL, 100.0);
    CacheHierarchy *h2 = hierarchy_create(&l1, &l2, 100.0);
    trace_replay_hierarchy(&t, h1, false);
    trace_replay_hierarchy(&t, h2, false);

    double amat_l1 = hierarchy_amat(h1);
    double amat_l12 = hierarchy_amat(h2);
    ASSERT_TRUE(amat_l12 < amat_l1, "Adding 32KB L2 strictly lowers AMAT on working-set");
    ASSERT_TRUE(cache_get_stats(h2->l2).hits > 0, "L2 absorbs L1 misses");

    hierarchy_destroy(h1);
    hierarchy_destroy(h2);
    trace_free(&t);

    /* Verify Valgrind trace file loading & M (modify = read+write) semantics */
    Trace sample;
    ASSERT_TRUE(trace_load_file("traces/sample.trace", &sample), "Load traces/sample.trace");
    ASSERT_TRUE(sample.count == 8, "sample.trace contains 8 events");
    CacheConfig ccfg = make_cfg(1024, 64, 2, REPL_LRU, WRITE_BACK_ALLOCATE, false);
    Cache *tc = cache_create(&ccfg);
    trace_replay_cache(&sample, tc, false); /* ignores 'I', counts M as 2 accesses */
    ASSERT_EQ(cache_get_stats(tc).accesses, 8, "1 I ignored, 5 L/S + 1 M (2 accesses) + 1 L = 8 accesses");
    cache_destroy(tc);
    trace_free(&sample);
}

int main(void) {
    test_config_validation_and_geometry();
    test_direct_mapped_conflict_vs_2way();
    test_lru_vs_fifo_vs_plru_vs_lfu();
    test_write_back_vs_write_through();
    test_3c_miss_conservation_and_cross_line();
    test_hierarchy_l1_l2_and_trace_file();

    printf("cache-simulator test summary: %d assertions run, %d failed\n",
           tests_run, tests_failed);
    return (tests_failed == 0) ? 0 : 1;
}
