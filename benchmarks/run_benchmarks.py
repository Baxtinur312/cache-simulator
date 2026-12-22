#!/usr/bin/env python3
"""Reproducible architecture benchmark runner and plot generator for cache-simulator."""

from __future__ import annotations

import csv
import io
import subprocess
import sys
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt
import numpy as np

ROOT = Path(__file__).resolve().parent.parent
BIN = ROOT / "cache-sim"
RESULTS_DIR = ROOT / "results"
FIGURES_DIR = ROOT / "docs" / "figures"


def run_bench(kind: str) -> list[dict[str, str]]:
    if not BIN.exists():
        subprocess.run(["make", "-C", str(ROOT), "all"], check=True)
    proc = subprocess.run(
        [str(BIN), "--benchmark-csv", kind],
        check=True,
        capture_output=True,
        text=True,
    )
    (RESULTS_DIR / f"{kind}.csv").write_text(proc.stdout, encoding="utf-8")
    return list(csv.DictReader(io.StringIO(proc.stdout)))


def setup_style() -> None:
    plt.rcParams.update({
        "figure.facecolor": "#ffffff",
        "axes.facecolor": "#fafbfc",
        "axes.edgecolor": "#cbd5e1",
        "axes.grid": True,
        "grid.color": "#e2e8f0",
        "grid.linestyle": "--",
        "grid.alpha": 0.85,
        "font.size": 10.5,
        "axes.titlesize": 12.2,
        "axes.titleweight": "bold",
        "axes.labelsize": 10.8,
        "legend.frameon": True,
        "legend.facecolor": "#ffffff",
        "legend.edgecolor": "#cbd5e1",
    })


def plot_associativity_3c(rows: list[dict[str, str]]) -> None:
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.2, 4.7), dpi=160)

    sizes = [4096, 8192, 16384, 32768]
    colors = ["#dc2626", "#ea580c", "#2563eb", "#059669"]
    for sz, col in zip(sizes, colors):
        sub = [r for r in rows if int(r["size_bytes"]) == sz]
        assocs = [int(r["assoc"]) for r in sub]
        mrs = [float(r["miss_rate"]) * 100.0 for r in sub]
        ax1.plot(assocs, mrs, "-o", lw=2.2, color=col, label=f"{sz // 1024} KB")
    ax1.set_xscale("log", base=2)
    ax1.set_xticks([1, 2, 4, 8, 16])
    ax1.set_xticklabels(["1-way\n(DM)", "2-way", "4-way", "8-way", "16-way"])
    ax1.set_title("Conflict-Storm Miss Rate vs. Associativity")
    ax1.set_xlabel("Set Associativity")
    ax1.set_ylabel("Miss Rate (%)")
    ax1.set_ylim(-5, 110)
    ax1.legend(title="Cache Size", loc="lower left", fontsize=9)

    # Panel B: 3C miss breakdown for 8 KB cache across associativities
    sub8 = [r for r in rows if int(r["size_bytes"]) == 8192]
    x = np.arange(len(sub8))
    comp = np.array([int(r["compulsory"]) for r in sub8])
    cap = np.array([int(r["capacity"]) for r in sub8])
    conf = np.array([int(r["conflict"]) for r in sub8])
    ax2.bar(x, comp, 0.55, label="Compulsory", color="#3b82f6")
    ax2.bar(x, cap, 0.55, bottom=comp, label="Capacity", color="#f59e0b")
    ax2.bar(x, conf, 0.55, bottom=comp + cap, label="Conflict", color="#dc2626")
    ax2.set_xticks(x)
    ax2.set_xticklabels([f"{r['assoc']}-way" for r in sub8])
    ax2.set_title("3C Miss Breakdown (8 KB Cache, Conflict-Storm)")
    ax2.set_xlabel("Set Associativity")
    ax2.set_ylabel("Total Misses")
    ax2.legend(loc="upper right", fontsize=9.2)

    fig.tight_layout()
    fig.savefig(FIGURES_DIR / "associativity_3c.png")
    plt.close(fig)


def plot_matrix_layout(rows: list[dict[str, str]]) -> None:
    row_m = [r for r in rows if r["layout"] == "row_major"]
    col_m = [r for r in rows if r["layout"] == "col_major"]
    blocks = [int(r["block_size"]) for r in row_m]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.0, 4.6), dpi=160)

    ax1.plot(blocks, [float(r["miss_rate"]) * 100 for r in row_m], "-o", lw=2.3, color="#059669", label="Row-Major (stride 8 B)")
    ax1.plot(blocks, [float(r["miss_rate"]) * 100 for r in col_m], "-s", lw=2.3, color="#dc2626", label="Column-Major (stride 1024 B)")
    ax1.set_xscale("log", base=2)
    ax1.set_xticks(blocks)
    ax1.set_xticklabels([f"{b} B" for b in blocks])
    ax1.set_title("128×128 Matrix Miss Rate vs. Block Size (16 KB L1)")
    ax1.set_xlabel("Cache Line (Block) Size")
    ax1.set_ylabel("Miss Rate (%)")
    ax1.legend(loc="center right", fontsize=9.2)

    x = np.arange(len(blocks))
    w = 0.36
    b1 = ax2.bar(x - w / 2, [float(r["amat"]) for r in row_m], w, color="#059669", label="Row-Major AMAT")
    b2 = ax2.bar(x + w / 2, [float(r["amat"]) for r in col_m], w, color="#dc2626", label="Column-Major AMAT")
    ax2.bar_label(b1, fmt="%.1f", padding=2, fontsize=8.5)
    ax2.bar_label(b2, fmt="%.1f", padding=2, fontsize=8.5)
    ax2.set_xticks(x)
    ax2.set_xticklabels([f"{b} B" for b in blocks])
    ax2.set_ylim(0, max(float(r["amat"]) for r in col_m) + 34)
    ax2.set_title("Average Memory Access Time (AMAT, Cycles)")
    ax2.set_xlabel("Cache Line (Block) Size")
    ax2.set_ylabel("AMAT (cycles)")
    ax2.legend(loc="upper right", fontsize=9.2)

    fig.tight_layout()
    fig.savefig(FIGURES_DIR / "matrix_layout_amat.png")
    plt.close(fig)


def plot_policies_and_hierarchy(pol_rows: list[dict[str, str]], hier_rows: list[dict[str, str]]) -> None:
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(12.2, 4.7), dpi=160)

    # Panel A: Replacement policies on working-set
    policies = [("lru", "LRU", "#2563eb"), ("plru", "Tree-PLRU", "#0891b2"),
                ("lfu", "LFU", "#059669"), ("fifo", "FIFO", "#dc2626")]
    sizes = [4096, 8192, 16384, 32768]
    for key, lbl, col in policies:
        sub = [r for r in pol_rows if r["policy"] == key]
        hrs = [float(r["hit_rate"]) * 100.0 for r in sub]
        ax1.plot([s // 1024 for s in sizes], hrs, "-o", lw=2.1, color=col, label=lbl)
    ax1.set_xscale("log", base=2)
    ax1.set_xticks([4, 8, 16, 32])
    ax1.set_xticklabels(["4 KB", "8 KB", "16 KB", "32 KB"])
    ax1.set_title("Replacement Policy Comparison (Working-Set, 8-way)")
    ax1.set_xlabel("Cache Capacity")
    ax1.set_ylabel("Hit Rate (%)")
    ax1.legend(loc="lower right", fontsize=9.2)

    # Panel B: L1-only vs L1+L2 AMAT
    workloads = ["sequential", "matrix-row", "matrix-col", "working-set"]
    l1_only = [float(next(r["amat"] for r in hier_rows if r["workload"] == w and r["config"] == "L1_8KB_only")) for w in workloads]
    l1_l2 = [float(next(r["amat"] for r in hier_rows if r["workload"] == w and r["config"] == "L1_8KB+L2_64KB")) for w in workloads]
    x = np.arange(len(workloads))
    w = 0.36
    b1 = ax2.bar(x - w / 2, l1_only, w, color="#f59e0b", label="L1 Only (8 KB)")
    b2 = ax2.bar(x + w / 2, l1_l2, w, color="#2563eb", label="L1 (8 KB) + L2 (64 KB)")
    ax2.bar_label(b1, fmt="%.1f", padding=2, fontsize=8.5)
    ax2.bar_label(b2, fmt="%.1f", padding=2, fontsize=8.5)
    ax2.set_xticks(x)
    ax2.set_xticklabels(["Sequential", "Matrix\nRow", "Matrix\nCol", "Working\nSet"])
    ax2.set_ylim(0, max(l1_only) + 18)
    ax2.set_title("Two-Level Hierarchy AMAT Reduction")
    ax2.set_ylabel("AMAT (cycles)")
    ax2.legend(loc="upper left", fontsize=9.2)

    fig.tight_layout()
    fig.savefig(FIGURES_DIR / "policies_and_hierarchy.png")
    plt.close(fig)


def main() -> int:
    RESULTS_DIR.mkdir(parents=True, exist_ok=True)
    FIGURES_DIR.mkdir(parents=True, exist_ok=True)
    setup_style()

    assoc_rows = run_bench("assoc")
    matrix_rows = run_bench("matrix")
    pol_rows = run_bench("policies")
    hier_rows = run_bench("hierarchy")

    plot_associativity_3c(assoc_rows)
    plot_matrix_layout(matrix_rows)
    plot_policies_and_hierarchy(pol_rows, hier_rows)

    print(f"Generated 4 benchmark CSVs in {RESULTS_DIR} and 3 plots in {FIGURES_DIR}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
