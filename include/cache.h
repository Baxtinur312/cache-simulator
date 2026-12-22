#ifndef CACHE_SIM_CACHE_H
#define CACHE_SIM_CACHE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    REPL_LRU  = 0, /* Exact Least Recently Used */
    REPL_FIFO = 1, /* First-In First-Out */
    REPL_PLRU = 2, /* Binary Tree Pseudo-LRU */
    REPL_LFU  = 3  /* Least Frequently Used (LRU tie-breaker) */
} ReplacementPolicy;

typedef enum {
    WRITE_BACK_ALLOCATE       = 0, /* WB + WA: dirty bit + writeback on eviction */
    WRITE_THROUGH_NO_ALLOCATE = 1  /* WT + NWA: write directly to memory, no alloc on write miss */
} WritePolicy;

typedef enum {
    ACCESS_READ  = 0,
    ACCESS_WRITE = 1
} AccessType;

typedef struct {
    size_t size_bytes;          /* Total cache data capacity in bytes (power of 2) */
    size_t block_size;          /* Cache line size in bytes (power of 2) */
    size_t associativity;       /* Ways per set (power of 2, 1 = direct-mapped) */
    ReplacementPolicy replacement;
    WritePolicy write_policy;
    double hit_latency_cycles;  /* e.g. 1.0 for L1, 12.0 for L2 */
    double miss_penalty_cycles; /* e.g. 100.0 for DRAM */
    bool track_3c;              /* Enable exact Compulsory/Capacity/Conflict classification */
} CacheConfig;

typedef struct {
    uint64_t accesses;
    uint64_t reads;
    uint64_t writes;
    uint64_t hits;
    uint64_t misses;
    uint64_t compulsory_misses;
    uint64_t capacity_misses;
    uint64_t conflict_misses;
    uint64_t evictions;
    uint64_t dirty_writebacks;
    uint64_t mem_read_bytes;
    uint64_t mem_write_bytes;
} CacheStats;

typedef struct {
    bool hit;
    bool evicted;
    bool wrote_back;
    uint64_t evicted_block_addr;
} AccessOutcome;

typedef struct Cache Cache;

typedef struct {
    Cache *l1;
    Cache *l2; /* Optional; NULL for single-level simulation */
    double dram_latency_cycles;
} CacheHierarchy;

/* Validate configuration parameters */
bool cache_config_valid(const CacheConfig *cfg);

/* Create and destroy a single cache level */
Cache *cache_create(const CacheConfig *cfg);
void cache_destroy(Cache *cache);
void cache_reset_stats(Cache *cache);

/* Simulate a single memory access of `size` bytes at `addr` (splits across lines if needed) */
AccessOutcome cache_access_block(Cache *cache, uint64_t addr, AccessType type);
void cache_access(Cache *cache, uint64_t addr, size_t size, AccessType type);

/* Inspect geometry & statistics */
CacheStats cache_get_stats(const Cache *cache);
size_t cache_num_sets(const Cache *cache);
unsigned int cache_offset_bits(const Cache *cache);
unsigned int cache_index_bits(const Cache *cache);
unsigned int cache_tag_bits(const Cache *cache);

double cache_hit_rate(const CacheStats *stats);
double cache_miss_rate(const CacheStats *stats);
double cache_amat(const Cache *cache);

/* Two-level L1 + L2 hierarchy helpers */
CacheHierarchy *hierarchy_create(const CacheConfig *l1_cfg,
                                 const CacheConfig *l2_cfg,
                                 double dram_latency_cycles);
void hierarchy_destroy(CacheHierarchy *h);
void hierarchy_access(CacheHierarchy *h, uint64_t addr, size_t size, AccessType type);
double hierarchy_amat(const CacheHierarchy *h);

const char *replacement_to_string(ReplacementPolicy r);
const char *write_policy_to_string(WritePolicy w);

#ifdef __cplusplus
}
#endif

#endif /* CACHE_SIM_CACHE_H */
