#include "cache.h"
#include <stdlib.h>
#include <string.h>

static bool is_power_of_two(size_t x) {
    return x != 0 && (x & (x - 1)) == 0;
}

static unsigned int log2_size(size_t x) {
    unsigned int bits = 0;
    while (x > 1) {
        x >>= 1;
        bits++;
    }
    return bits;
}

static uint64_t mix64(uint64_t k) {
    k ^= k >> 33;
    k *= 0xff51afd7ed558ccdULL;
    k ^= k >> 33;
    k *= 0xc4ceb9fe1a85ec53ULL;
    k ^= k >> 33;
    return k;
}

/* ---------- Open-addressing hash set for Compulsory Miss tracking ---------- */

typedef struct {
    uint64_t *keys;
    uint8_t *used;
    size_t cap;
    size_t count;
} BlockSet;

static bool blockset_init(BlockSet *bs, size_t initial_cap) {
    size_t cap = 64;
    while (cap < initial_cap) cap <<= 1;
    bs->keys = (uint64_t *)calloc(cap, sizeof(uint64_t));
    bs->used = (uint8_t *)calloc(cap, sizeof(uint8_t));
    if (!bs->keys || !bs->used) {
        free(bs->keys);
        free(bs->used);
        memset(bs, 0, sizeof(*bs));
        return false;
    }
    bs->cap = cap;
    bs->count = 0;
    return true;
}

static void blockset_free(BlockSet *bs) {
    free(bs->keys);
    free(bs->used);
    memset(bs, 0, sizeof(*bs));
}

static bool blockset_grow(BlockSet *bs) {
    BlockSet next;
    if (!blockset_init(&next, bs->cap * 2)) return false;
    size_t mask = next.cap - 1;
    for (size_t i = 0; i < bs->cap; ++i) {
        if (bs->used[i]) {
            size_t idx = (size_t)(mix64(bs->keys[i]) & mask);
            while (next.used[idx]) idx = (idx + 1) & mask;
            next.used[idx] = 1;
            next.keys[idx] = bs->keys[i];
            next.count++;
        }
    }
    blockset_free(bs);
    *bs = next;
    return true;
}

/* Returns true if key was newly inserted (i.e., first time ever seen) */
static bool blockset_insert(BlockSet *bs, uint64_t key) {
    if ((bs->count + 1) * 10 >= bs->cap * 6) {
        if (!blockset_grow(bs)) return false;
    }
    size_t mask = bs->cap - 1;
    size_t idx = (size_t)(mix64(key) & mask);
    while (bs->used[idx]) {
        if (bs->keys[idx] == key) return false;
        idx = (idx + 1) & mask;
    }
    bs->used[idx] = 1;
    bs->keys[idx] = key;
    bs->count++;
    return true;
}

/* ---------- O(1) Fully-Associative LRU Shadow Cache for 3C Analysis ---------- */

typedef struct ShadowNode {
    uint64_t block_addr;
    struct ShadowNode *prev;
    struct ShadowNode *next;
    struct ShadowNode *hash_next;
} ShadowNode;

typedef struct {
    ShadowNode *pool;
    ShadowNode **buckets;
    size_t bucket_count;
    size_t max_blocks;
    size_t count;
    ShadowNode *head; /* Most recently used */
    ShadowNode *tail; /* Least recently used */
} ShadowFA;

static bool shadow_init(ShadowFA *sf, size_t max_blocks) {
    size_t buckets = 64;
    while (buckets < max_blocks * 2) buckets <<= 1;
    sf->pool = (ShadowNode *)calloc(max_blocks, sizeof(ShadowNode));
    sf->buckets = (ShadowNode **)calloc(buckets, sizeof(ShadowNode *));
    if (!sf->pool || !sf->buckets) {
        free(sf->pool);
        free(sf->buckets);
        memset(sf, 0, sizeof(*sf));
        return false;
    }
    sf->bucket_count = buckets;
    sf->max_blocks = max_blocks;
    sf->count = 0;
    sf->head = NULL;
    sf->tail = NULL;
    return true;
}

static void shadow_free(ShadowFA *sf) {
    free(sf->pool);
    free(sf->buckets);
    memset(sf, 0, sizeof(*sf));
}

static void shadow_move_front(ShadowFA *sf, ShadowNode *n) {
    if (sf->head == n) return;
    if (n->prev) n->prev->next = n->next;
    if (n->next) n->next->prev = n->prev;
    if (sf->tail == n) sf->tail = n->prev;
    n->prev = NULL;
    n->next = sf->head;
    if (sf->head) sf->head->prev = n;
    sf->head = n;
    if (!sf->tail) sf->tail = n;
}

static void shadow_hash_remove(ShadowFA *sf, ShadowNode *n) {
    size_t b = (size_t)(mix64(n->block_addr) & (sf->bucket_count - 1));
    ShadowNode **cur = &sf->buckets[b];
    while (*cur) {
        if (*cur == n) {
            *cur = n->hash_next;
            n->hash_next = NULL;
            return;
        }
        cur = &(*cur)->hash_next;
    }
}

static void shadow_hash_insert(ShadowFA *sf, ShadowNode *n) {
    size_t b = (size_t)(mix64(n->block_addr) & (sf->bucket_count - 1));
    n->hash_next = sf->buckets[b];
    sf->buckets[b] = n;
}

/* Returns true if block_addr hit in the fully-associative LRU shadow cache */
static bool shadow_access(ShadowFA *sf, uint64_t block_addr, bool allocate_on_miss) {
    size_t b = (size_t)(mix64(block_addr) & (sf->bucket_count - 1));
    for (ShadowNode *n = sf->buckets[b]; n != NULL; n = n->hash_next) {
        if (n->block_addr == block_addr) {
            shadow_move_front(sf, n);
            return true;
        }
    }

    if (!allocate_on_miss) {
        return false;
    }

    ShadowNode *node = NULL;
    if (sf->count < sf->max_blocks) {
        node = &sf->pool[sf->count++];
        node->prev = NULL;
        node->next = NULL;
        node->hash_next = NULL;
    } else {
        /* Evict LRU tail */
        node = sf->tail;
        shadow_hash_remove(sf, node);
    }

    node->block_addr = block_addr;
    shadow_hash_insert(sf, node);
    shadow_move_front(sf, node);
    return false;
}

/* ---------- Main Set-Associative Cache Implementation ---------- */

typedef struct {
    bool valid;
    bool dirty;
    uint64_t tag;
    uint64_t last_used;
    uint64_t inserted_at;
    uint64_t freq;
} CacheLine;

typedef struct {
    CacheLine *lines;
    uint8_t *plru_bits; /* Length = associativity - 1 (for associativity > 1) */
} CacheSet;

struct Cache {
    CacheConfig cfg;
    size_t num_sets;
    size_t num_blocks;
    unsigned int offset_bits;
    unsigned int index_bits;
    unsigned int tag_bits;
    uint64_t tick;
    CacheSet *sets;
    CacheStats stats;
    bool has_3c;
    BlockSet seen_blocks;
    ShadowFA shadow_fa;
};

bool cache_config_valid(const CacheConfig *cfg) {
    if (!cfg) return false;
    if (!is_power_of_two(cfg->size_bytes) || !is_power_of_two(cfg->block_size) ||
        !is_power_of_two(cfg->associativity)) {
        return false;
    }
    if (cfg->block_size > cfg->size_bytes) return false;
    size_t total_blocks = cfg->size_bytes / cfg->block_size;
    if (cfg->associativity > total_blocks) return false;
    return true;
}

Cache *cache_create(const CacheConfig *cfg) {
    if (!cache_config_valid(cfg)) return NULL;

    Cache *c = (Cache *)calloc(1, sizeof(Cache));
    if (!c) return NULL;

    c->cfg = *cfg;
    c->num_blocks = cfg->size_bytes / cfg->block_size;
    c->num_sets = c->num_blocks / cfg->associativity;
    c->offset_bits = log2_size(cfg->block_size);
    c->index_bits = log2_size(c->num_sets);
    c->tag_bits = 64u - c->offset_bits - c->index_bits;
    c->tick = 0;

    c->sets = (CacheSet *)calloc(c->num_sets, sizeof(CacheSet));
    if (!c->sets) {
        free(c);
        return NULL;
    }

    for (size_t s = 0; s < c->num_sets; ++s) {
        c->sets[s].lines = (CacheLine *)calloc(cfg->associativity, sizeof(CacheLine));
        if (!c->sets[s].lines) {
            cache_destroy(c);
            return NULL;
        }
        if (cfg->associativity > 1) {
            c->sets[s].plru_bits = (uint8_t *)calloc(cfg->associativity - 1, sizeof(uint8_t));
            if (!c->sets[s].plru_bits) {
                cache_destroy(c);
                return NULL;
            }
        }
    }

    if (cfg->track_3c) {
        if (!blockset_init(&c->seen_blocks, c->num_blocks * 2) ||
            !shadow_init(&c->shadow_fa, c->num_blocks)) {
            cache_destroy(c);
            return NULL;
        }
        c->has_3c = true;
    }

    return c;
}

void cache_destroy(Cache *cache) {
    if (!cache) return;
    if (cache->sets) {
        for (size_t s = 0; s < cache->num_sets; ++s) {
            free(cache->sets[s].lines);
            free(cache->sets[s].plru_bits);
        }
        free(cache->sets);
    }
    if (cache->has_3c) {
        blockset_free(&cache->seen_blocks);
        shadow_free(&cache->shadow_fa);
    }
    free(cache);
}

void cache_reset_stats(Cache *cache) {
    if (!cache) return;
    memset(&cache->stats, 0, sizeof(cache->stats));
}

static void plru_update(CacheSet *set, size_t assoc, size_t way) {
    if (assoc <= 1 || !set->plru_bits) return;
    size_t node = way + (assoc - 1);
    while (node > 0) {
        size_t parent = (node - 1) / 2;
        bool came_from_left = (node == 2 * parent + 1);
        /* Point bit AWAY from the recently accessed child */
        set->plru_bits[parent] = came_from_left ? 1 : 0;
        node = parent;
    }
}

static size_t plru_victim(const CacheSet *set, size_t assoc) {
    if (assoc <= 1 || !set->plru_bits) return 0;
    size_t node = 0;
    while (node < assoc - 1) {
        node = (set->plru_bits[node] == 0) ? (2 * node + 1) : (2 * node + 2);
    }
    return node - (assoc - 1);
}

static size_t select_victim(const Cache *cache, const CacheSet *set) {
    size_t assoc = cache->cfg.associativity;
    for (size_t w = 0; w < assoc; ++w) {
        if (!set->lines[w].valid) return w;
    }

    switch (cache->cfg.replacement) {
        case REPL_LRU: {
            size_t victim = 0;
            for (size_t w = 1; w < assoc; ++w) {
                if (set->lines[w].last_used < set->lines[victim].last_used) {
                    victim = w;
                }
            }
            return victim;
        }
        case REPL_FIFO: {
            size_t victim = 0;
            for (size_t w = 1; w < assoc; ++w) {
                if (set->lines[w].inserted_at < set->lines[victim].inserted_at) {
                    victim = w;
                }
            }
            return victim;
        }
        case REPL_PLRU:
            return plru_victim(set, assoc);
        case REPL_LFU: {
            size_t victim = 0;
            for (size_t w = 1; w < assoc; ++w) {
                if (set->lines[w].freq < set->lines[victim].freq ||
                    (set->lines[w].freq == set->lines[victim].freq &&
                     set->lines[w].last_used < set->lines[victim].last_used)) {
                    victim = w;
                }
            }
            return victim;
        }
    }
    return 0;
}

AccessOutcome cache_access_block(Cache *cache, uint64_t addr, AccessType type) {
    AccessOutcome out;
    memset(&out, 0, sizeof(out));
    if (!cache) return out;

    cache->tick++;
    cache->stats.accesses++;
    if (type == ACCESS_READ) cache->stats.reads++;
    else cache->stats.writes++;

    uint64_t block_addr = addr >> cache->offset_bits;
    uint64_t set_mask = (uint64_t)(cache->num_sets - 1);
    size_t set_idx = (size_t)(block_addr & set_mask);
    uint64_t tag = block_addr >> cache->index_bits;

    bool alloc_on_miss = !(type == ACCESS_WRITE &&
                           cache->cfg.write_policy == WRITE_THROUGH_NO_ALLOCATE);

    bool first_seen = false;
    bool shadow_hit = false;
    if (cache->has_3c) {
        first_seen = blockset_insert(&cache->seen_blocks, block_addr);
        shadow_hit = shadow_access(&cache->shadow_fa, block_addr, alloc_on_miss);
    }

    CacheSet *set = &cache->sets[set_idx];
    size_t assoc = cache->cfg.associativity;

    /* Search set for matching tag */
    for (size_t w = 0; w < assoc; ++w) {
        if (set->lines[w].valid && set->lines[w].tag == tag) {
            cache->stats.hits++;
            set->lines[w].last_used = cache->tick;
            set->lines[w].freq++;
            plru_update(set, assoc, w);
            if (type == ACCESS_WRITE) {
                if (cache->cfg.write_policy == WRITE_BACK_ALLOCATE) {
                    set->lines[w].dirty = true;
                } else {
                    cache->stats.mem_write_bytes += 8; /* Write-through word */
                }
            }
            out.hit = true;
            return out;
        }
    }

    /* Cache miss */
    cache->stats.misses++;
    if (cache->has_3c) {
        if (first_seen) {
            cache->stats.compulsory_misses++;
        } else if (!shadow_hit) {
            cache->stats.capacity_misses++;
        } else {
            cache->stats.conflict_misses++;
        }
    }

    if (!alloc_on_miss) {
        /* Write-Through + No-Write-Allocate: bypass cache directly to memory */
        cache->stats.mem_write_bytes += 8;
        return out;
    }

    /* Fetch missing cache line from lower level */
    cache->stats.mem_read_bytes += cache->cfg.block_size;

    size_t victim = select_victim(cache, set);
    if (set->lines[victim].valid) {
        cache->stats.evictions++;
        out.evicted = true;
        out.evicted_block_addr = (set->lines[victim].tag << cache->index_bits) | (uint64_t)set_idx;
        if (set->lines[victim].dirty) {
            cache->stats.dirty_writebacks++;
            cache->stats.mem_write_bytes += cache->cfg.block_size;
            out.wrote_back = true;
        }
    }

    set->lines[victim].valid = true;
    set->lines[victim].dirty = (type == ACCESS_WRITE &&
                                cache->cfg.write_policy == WRITE_BACK_ALLOCATE);
    set->lines[victim].tag = tag;
    set->lines[victim].last_used = cache->tick;
    set->lines[victim].inserted_at = cache->tick;
    set->lines[victim].freq = 1;
    plru_update(set, assoc, victim);

    if (type == ACCESS_WRITE && cache->cfg.write_policy == WRITE_THROUGH_NO_ALLOCATE) {
        cache->stats.mem_write_bytes += 8;
    }

    return out;
}

void cache_access(Cache *cache, uint64_t addr, size_t size, AccessType type) {
    if (!cache || size == 0) return;
    uint64_t start_block = addr >> cache->offset_bits;
    uint64_t end_block = (addr + size - 1) >> cache->offset_bits;
    for (uint64_t blk = start_block; blk <= end_block; ++blk) {
        cache_access_block(cache, blk << cache->offset_bits, type);
    }
}

CacheStats cache_get_stats(const Cache *cache) {
    CacheStats empty;
    memset(&empty, 0, sizeof(empty));
    return cache ? cache->stats : empty;
}

size_t cache_num_sets(const Cache *cache) { return cache ? cache->num_sets : 0; }
unsigned int cache_offset_bits(const Cache *cache) { return cache ? cache->offset_bits : 0; }
unsigned int cache_index_bits(const Cache *cache) { return cache ? cache->index_bits : 0; }
unsigned int cache_tag_bits(const Cache *cache) { return cache ? cache->tag_bits : 0; }

double cache_hit_rate(const CacheStats *stats) {
    if (!stats || stats->accesses == 0) return 0.0;
    return (double)stats->hits / (double)stats->accesses;
}

double cache_miss_rate(const CacheStats *stats) {
    if (!stats || stats->accesses == 0) return 0.0;
    return (double)stats->misses / (double)stats->accesses;
}

double cache_amat(const Cache *cache) {
    if (!cache) return 0.0;
    return cache->cfg.hit_latency_cycles +
           cache_miss_rate(&cache->stats) * cache->cfg.miss_penalty_cycles;
}

/* ---------- Two-Level L1 + L2 Hierarchy ---------- */

CacheHierarchy *hierarchy_create(const CacheConfig *l1_cfg,
                                 const CacheConfig *l2_cfg,
                                 double dram_latency_cycles) {
    if (!l1_cfg) return NULL;
    CacheHierarchy *h = (CacheHierarchy *)calloc(1, sizeof(CacheHierarchy));
    if (!h) return NULL;
    h->l1 = cache_create(l1_cfg);
    if (!h->l1) {
        free(h);
        return NULL;
    }
    if (l2_cfg) {
        h->l2 = cache_create(l2_cfg);
        if (!h->l2) {
            cache_destroy(h->l1);
            free(h);
            return NULL;
        }
    }
    h->dram_latency_cycles = dram_latency_cycles;
    return h;
}

void hierarchy_destroy(CacheHierarchy *h) {
    if (!h) return;
    cache_destroy(h->l1);
    cache_destroy(h->l2);
    free(h);
}

void hierarchy_access(CacheHierarchy *h, uint64_t addr, size_t size, AccessType type) {
    if (!h || !h->l1 || size == 0) return;
    uint64_t start_block = addr >> h->l1->offset_bits;
    uint64_t end_block = (addr + size - 1) >> h->l1->offset_bits;

    for (uint64_t blk = start_block; blk <= end_block; ++blk) {
        uint64_t line_addr = blk << h->l1->offset_bits;
        AccessOutcome out = cache_access_block(h->l1, line_addr, type);
        if (h->l2) {
            if (!out.hit) {
                /* On L1 miss, fetch line from L2 (or pass write through) */
                AccessType l2_op = (type == ACCESS_WRITE &&
                                    h->l1->cfg.write_policy == WRITE_THROUGH_NO_ALLOCATE)
                                       ? ACCESS_WRITE
                                       : ACCESS_READ;
                cache_access_block(h->l2, line_addr, l2_op);
            } else if (type == ACCESS_WRITE &&
                       h->l1->cfg.write_policy == WRITE_THROUGH_NO_ALLOCATE) {
                cache_access_block(h->l2, line_addr, ACCESS_WRITE);
            }
            if (out.wrote_back) {
                uint64_t wb_addr = out.evicted_block_addr << h->l1->offset_bits;
                cache_access_block(h->l2, wb_addr, ACCESS_WRITE);
            }
        }
    }
}

double hierarchy_amat(const CacheHierarchy *h) {
    if (!h || !h->l1) return 0.0;
    double l1_mr = cache_miss_rate(&h->l1->stats);
    if (!h->l2) {
        return h->l1->cfg.hit_latency_cycles + l1_mr * h->dram_latency_cycles;
    }
    double l2_mr = cache_miss_rate(&h->l2->stats);
    return h->l1->cfg.hit_latency_cycles +
           l1_mr * (h->l2->cfg.hit_latency_cycles + l2_mr * h->dram_latency_cycles);
}

const char *replacement_to_string(ReplacementPolicy r) {
    switch (r) {
        case REPL_LRU:  return "lru";
        case REPL_FIFO: return "fifo";
        case REPL_PLRU: return "plru";
        case REPL_LFU:  return "lfu";
        default:        return "unknown";
    }
}

const char *write_policy_to_string(WritePolicy w) {
    switch (w) {
        case WRITE_BACK_ALLOCATE:       return "wb-wa";
        case WRITE_THROUGH_NO_ALLOCATE: return "wt-nwa";
        default:                        return "unknown";
    }
}
