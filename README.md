# Configurable CPU Cache Simulator (`cache-simulator`)

A trace-driven **C11** CPU cache hierarchy simulator supporting arbitrary power-of-2 geometries, four hardware replacement policies (**LRU**, **FIFO**, **Binary Tree-PLRU**, **LFU**), write policies (**Write-Back + Write-Allocate** vs. **Write-Through + No-Write-Allocate**), optional **L1 + L2 two-level hierarchies**, and exact **3C miss classification** (*Compulsory*, *Capacity*, *Conflict*) via an $O(1)$ hash-backed fully-associative LRU shadow cache.

---

## Architecture & Address Bit Layout

Every 64-bit memory address is partitioned deterministically from the cache geometry:

```text
 63                              (index + offset)        offset          0
┌───────────────────────────────────────────────┬──────────────┬──────────┐
│                     Tag                       │  Set Index   │  Offset  │
└───────────────────────────────────────────────┴──────────────┴──────────┘
       64 - log2(sets) - log2(block_size)          log2(sets)    log2(B)
```

- **Unaligned / Cross-Line Accesses:** An access `(addr, size)` spanning a cache line boundary is split across all touched blocks.
- **Exact 3C Miss Classification (`--3c`):**
  - **Compulsory:** First-ever reference to a block address (tracked in a dynamically resizing open-addressing hash set).
  - **Capacity:** Non-compulsory miss that also misses in a fully-associative LRU shadow cache of identical capacity and block size ($O(1)$ hash table + doubly-linked LRU list).
  - **Conflict:** Remaining misses that hit in the fully-associative shadow cache—satisfying $\text{Compulsory} + \text{Capacity} + \text{Conflict} = \text{Total Misses}$ identically.
- **Binary Tree Pseudo-LRU (`plru`):** Maintains $A - 1$ routing bits per set for $A$-way caches, approximating LRU at a fraction of the hardware state.
- **Two-Level Hierarchy (`--l2-size`):** Routes L1 misses and dirty evictions into L2 and reports combined Average Memory Access Time:
  $$\text{AMAT} = T_{\text{L1}} + m_{\text{L1}} \cdot \bigl(T_{\text{L2}} + m_{\text{L2}} \cdot T_{\text{DRAM}}\bigr)$$

---

## Experimental Results

All measurements below are generated directly from the compiled C11 binary (`./cache-sim --benchmark-csv ...` + `benchmarks/run_benchmarks.py`) assuming $T_{\text{L1}} = 1$, $T_{\text{L2}} = 12$, and $T_{\text{DRAM}} = 100$ cycles.

### 1. Associativity & 3C Miss Breakdown (`conflict-storm`)

Six 1 KB streams separated by an 8 KB power-of-2 stride (6 KB active working set = 96 cache lines):

| Cache Size | Associativity | Miss Rate | Compulsory | Capacity | Conflict | AMAT (cycles) |
| :---: | :---: | :---: | :---: | :---: | :---: | :---: |
| 4 KB | 1-way to 16-way | 100.0% | 96 | **8,904** | 0 | 101.00 |
| 8 KB | 1-way / 2-way / 4-way | 100.0% | 96 | 0 | **8,904** | 101.00 |
| 8 KB | **8-way** | **1.07%** | 96 | 0 | **0** | **2.07** |

![Associativity and 3C Miss Breakdown](docs/figures/associativity_3c.png)

- At **4 KB**, the 6 KB working set exceeds total capacity, so misses are purely **Capacity**—raising associativity cannot help.
- At **8 KB**, the working set fits inside the cache, so 1/2/4-way thrashing is 100% **Conflict**; moving to **8-way** eliminates all 8,904 conflict misses and cuts AMAT by **48.9×** (101.0 → 2.07 cycles).

### 2. Spatial Locality: Row-Major vs. Column-Major Matrix Traversal

128 × 128 matrix of 8-byte `double`s (128 KB) on a 16 KB, 4-way LRU L1 cache:

| Block Size | Row-Major Miss Rate | Row-Major AMAT | Column-Major Miss Rate | Column-Major AMAT | Speedup |
| :---: | :---: | :---: | :---: | :---: | :---: |
| 16 B | 50.00% | 51.00 | 100.00% | 101.00 | 1.98× |
| 64 B | 12.50% | 13.50 | 100.00% | 101.00 | 7.48× |
| 256 B | **3.13%** | **4.13** | 100.00% | 101.00 | **24.48×** |

![Matrix Memory Layout vs Block Size](docs/figures/matrix_layout_amat.png)

### 3. Replacement Policies & L1+L2 Hierarchy

On the 25,000-access `working-set` workload (70% skewed hot set, 20% warm set, 10% streaming cold scans):

| Policy (8 KB, 8-way) | Hit Rate | Miss Rate | AMAT (cycles) |
| :--- | :---: | :---: | :---: |
| `lfu` | **70.06%** | 29.94% | **30.94** |
| `lru` | 59.07% | 40.93% | 41.93 |
| `plru` (Tree-PLRU) | 58.18% | 41.82% | 42.82 |
| `fifo` | 51.77% | 48.23% | 49.23 |

Adding a 64 KB 8-way L2 cache behind an 8 KB 4-way L1 cache lowers `working-set` AMAT from **42.15 → 15.79 cycles** (2.67× faster) and `sequential` AMAT from **11.00 → 4.87 cycles** (2.26× faster).

![Replacement Policies and Two-Level Hierarchy](docs/figures/policies_and_hierarchy.png)

---

## Quick Start

```bash
# Build strict C11 binary (-Wall -Wextra -Werror -pedantic)
make all

# Run all 38 unit & integration assertions
make test

# Verify zero memory leaks / UB under ASan + UBSan
make sanitize

# Simulate a built-in workload with 3C miss classification
./cache-sim --workload conflict-storm --size 8192 --block 64 --assoc 4 --3c

# Simulate a two-level L1 + L2 cache hierarchy
./cache-sim --workload working-set --size 8192 --block 64 --assoc 4 --l2-size 65536 --l2-assoc 8

# Replay a Valgrind Lackey-style memory trace
./cache-sim --trace traces/sample.trace --size 1024 --block 64 --assoc 2 --3c

# Regenerate benchmark CSVs and matplotlib figures
python3 benchmarks/run_benchmarks.py
```

---

## Project Structure

```text
cache-simulator/
├── include/
│   ├── cache.h                  # Cache config, stats, 4 replacement policies, L1+L2 hierarchy API
│   └── trace.h                  # Valgrind trace parser & synthetic architecture workload generators
├── src/
│   ├── cache.c                  # Core cache engine, Tree-PLRU, O(1) 3C shadow FA cache, L1+L2
│   ├── trace.c                  # Trace I/O + sequential/matrix/conflict-storm/working-set generators
│   └── main.c                   # CLI driver & CSV benchmark suite
├── tests/
│   └── test_cache.c             # 38 assertions (geometry, conflicts, LRU/FIFO/PLRU/LFU, WB/WT, 3C, L2)
├── traces/
│   └── sample.trace             # Sample Valgrind Lackey-compatible memory trace
├── benchmarks/
│   └── run_benchmarks.py        # Calls compiled C engine and builds figures
├── results/                     # Reproducible benchmark CSV outputs
├── docs/figures/                # Generated PNG plots
├── .github/workflows/ci.yml     # Automated GCC build, unit tests, ASan/UBSan, CLI checks
└── Makefile
```

---

## Known Limitations & Future Work

- **Functional Trace-Driven Timing:** AMAT is computed analytically from measured miss rates and fixed hit/miss penalties; out-of-order execution, MSHR (Miss Status Holding Register) memory-level parallelism, and DRAM bank/row-buffer conflicts are not modeled.
- **Single-Core Scope:** Cache coherence protocols (MESI/MOESI) and multi-core snooping/directory traffic are out of scope for v1 and planned as a future extension.
- **No Hardware Prefetcher Yet:** Adding a stride/next-line prefetcher on top of the existing `cache_access_block` pipeline is a natural next benchmark against `matrix-col` and `sequential`.
