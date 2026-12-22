#!/usr/bin/env python3
import csv
import os
from pathlib import Path

import matplotlib
matplotlib.use("Agg")
import matplotlib.pyplot as plt

RESULTS = Path.home() / "24115147" / "bench" / "results"
B1B7 = RESULTS / "b1_b7"
ABL = RESULTS / "ablation"
PLOTS = Path.home() / "24115147" / "bench" / "plots"
PLOTS.mkdir(parents=True, exist_ok=True)

plt.rcParams.update({
    "font.size": 9.5,
    "axes.titlesize": 10.5,
    "axes.titleweight": "bold",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "axes.grid": True,
    "grid.alpha": 0.25,
    "grid.linestyle": "--",
    "legend.frameon": False,
})

COLORS = {
    "arenix (No-LTO)": "#4c9be8",
    "arenix (ThinLTO)": "#0b5394",
    "std::pmr (ThinLTO)": "#2ca02c",
    "jemalloc": "#ff7f0e",
    "mimalloc": "#9467bd",
    "glibc (ThinLTO)": "#7f7f7f",
}

def load_csv(path: Path) -> dict:
    rows = {}
    if not path.exists():
        return rows
    with path.open(newline="") as f:
        for r in csv.DictReader(f):
            rows[r["case"]] = r
    return rows

def fval(row: dict, key: str):
    v = (row or {}).get(key, "")
    if v in ("", None):
        return None
    try:
        return float(v)
    except ValueError:
        return None

def save_fig(fig, stem: str):
    fig.savefig(PLOTS / f"{stem}.png", dpi=200, bbox_inches="tight")
    fig.savefig(PLOTS / f"{stem}.svg", bbox_inches="tight")
    plt.close(fig)
    print(f"wrote {PLOTS / (stem + '.png')}")

def plot_fig1_throughput(nolto, lto, je, mi):
    workloads = [
        ("B1\n64B bump",   "b1_bump_ra",          "b1_bump_pmr",   "b1_bump_malloc"),
        ("B2\nmixed align","b2_mixed_ra",         "b2_mixed_pmr",  "b2_mixed_malloc"),
        ("B3\nframe rewind","b3_frame_ra",        "b3_frame_pmr",  "b3_frame_malloc"),
        ("B4\n8M prefault","b4_touch_prefault_ra", None,           "b4_touch_malloc"),
        ("B7\ngrowth 200w","b7_growth_ra",        None,            "b7_growth_malloc"),
    ]
    series_defs = [
        ("arenix (No-LTO)",    nolto, 0),
        ("arenix (ThinLTO)",   lto,   0),
        ("std::pmr (ThinLTO)", lto,   1),
        ("jemalloc",           je,    2),
        ("mimalloc",           mi,    2),
        ("glibc (ThinLTO)",    lto,   2),
    ]
    fig, ax = plt.subplots(figsize=(10.5, 4.4))
    n_s = len(series_defs)
    width = 0.80 / n_s
    xs = list(range(len(workloads)))

    for si, (label, data, idx) in enumerate(series_defs):
        vals, lo, hi, pos = [], [], [], []
        for wi, w in enumerate(workloads):
            cname = w[idx + 1]
            if not cname or cname not in data:
                continue
            med = fval(data[cname], "ns_per_op_median")
            mn = fval(data[cname], "ns_per_op_min")
            mx = fval(data[cname], "ns_per_op_max")
            if med is None:
                continue
            vals.append(med)
            lo.append(max(0.0, med - (mn if mn is not None else med)))
            hi.append(max(0.0, (mx if mx is not None else med) - med))
            pos.append(wi + (si - (n_s - 1) / 2.0) * width)
        if not vals:
            continue
        bars = ax.bar(pos, vals, width=width * 0.92, label=label, color=COLORS[label],
                      yerr=[lo, hi], error_kw={"elinewidth": 0.8, "capsize": 1.8}, zorder=3)
        for b, v in zip(bars, vals):
            txt = f"{v:.2f}" if v < 10 else f"{v:.1f}"
            ax.text(b.get_x() + b.get_width() / 2.0, v * 1.12, txt,
                    ha="center", va="bottom", fontsize=6.5, rotation=90)

    ax.set_yscale("log")
    ax.set_ylim(0.5, 280)
    ax.set_xticks(xs)
    ax.set_xticklabels([w[0] for w in workloads])
    ax.set_ylabel("Median ns / op (log scale, min-max whiskers)")
    ax.set_title("B1-B4 & B7 Throughput Comparison (CPU-pinned, 10 reps, WSL2 i7-1360P)")
    ax.legend(ncol=6, loc="upper center", bbox_to_anchor=(0.5, -0.15))
    fig.tight_layout()
    save_fig(fig, "fig1_throughput")

def plot_fig2_latency(nolto, lto, je, mi):
    entries = [
        ("arenix (No-LTO)",    nolto.get("b5_lat_ra")),
        ("arenix (ThinLTO)",   lto.get("b5_lat_ra")),
        ("std::pmr (ThinLTO)", lto.get("b5_lat_pmr")),
        ("glibc (ThinLTO)",    lto.get("b5_lat_malloc")),
        ("jemalloc",           je.get("b5_lat_malloc")),
        ("mimalloc",           mi.get("b5_lat_malloc")),
    ]
    entries = [(l, r) for l, r in entries if r]
    pcts = [("p50", "lat_p50_ns"), ("p90", "lat_p90_ns"),
            ("p99", "lat_p99_ns"), ("p99.9", "lat_p999_ns")]

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.5, 4.1),
                                   gridspec_kw={"width_ratios": [2.1, 1.0]})
    n_e = len(entries)
    w = 0.80 / n_e
    for ei, (label, row) in enumerate(entries):
        ys = [fval(row, k) or 0.0 for _, k in pcts]
        pos = [pi + (ei - (n_e - 1) / 2.0) * w for pi in range(len(pcts))]
        bars = ax1.bar(pos, ys, width=w * 0.92, label=label, color=COLORS[label], zorder=3)
        for b, v in zip(bars, ys):
            ax1.text(b.get_x() + b.get_width() / 2.0, v * 1.10, f"{v:.1f}",
                     ha="center", va="bottom", fontsize=6.0, rotation=90)
    ax1.set_yscale("log")
    ax1.set_ylim(1, 700)
    ax1.set_xticks(range(len(pcts)))
    ax1.set_xticklabels([p[0] for p in pcts])
    ax1.set_ylabel("Latency (ns, log scale)")
    ax1.set_title("B5 Per-Op Tail Latency (n=327,680)")

    max_us = [(fval(r, "lat_max_ns") or 0.0) / 1000.0 for _, r in entries]
    y_pos = list(range(len(entries)))
    bars = ax2.barh(y_pos, max_us, color=[COLORS[l] for l, _ in entries], zorder=3)
    for b, v in zip(bars, max_us):
        ax2.text(v * 1.12, b.get_y() + b.get_height() / 2.0, f"{v:.1f} us",
                 va="center", ha="left", fontsize=7.5)
    ax2.set_xscale("log")
    ax2.set_xlim(1, max(max_us) * 4.5 if max_us else 100)
    ax2.set_yticks(y_pos)
    ax2.set_yticklabels([l for l, _ in entries], fontsize=8)
    ax2.invert_yaxis()
    ax2.set_xlabel("Max latency (us, log scale)")
    ax2.set_title("Worst-Case Max (incl. OS jitter)")

    handles, labels = ax1.get_legend_handles_labels()
    fig.legend(handles, labels, ncol=6, loc="lower center", bbox_to_anchor=(0.5, -0.06))
    fig.tight_layout(rect=[0, 0.03, 1, 1])
    save_fig(fig, "fig2_latency_b5")

def plot_fig3_tlb_sweep():
    sizes = [4, 16, 64, 128]
    series = {"b6_tlb_4k_ra": [], "b6_tlb_thp_ra": [], "b6_tlb_malloc": []}
    errs = {"b6_tlb_4k_ra": [[], []], "b6_tlb_thp_ra": [[], []], "b6_tlb_malloc": [[], []]}
    valid_sizes = []
    for mb in sizes:
        d = load_csv(B1B7 / f"tlb_sweep_{mb}m.csv")
        if "b6_tlb_4k_ra" not in d or "b6_tlb_thp_ra" not in d:
            continue
        valid_sizes.append(mb)
        for k in series:
            r = d.get(k)
            med = fval(r, "ns_per_op_median") or 0.0
            mn = fval(r, "ns_per_op_min") or med
            mx = fval(r, "ns_per_op_max") or med
            series[k].append(med)
            errs[k][0].append(max(0.0, med - mn))
            errs[k][1].append(max(0.0, mx - med))
    if not valid_sizes:
        return

    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.2, 3.9),
                                   gridspec_kw={"width_ratios": [1.5, 1.0]})
    meta = [
        ("b6_tlb_4k_ra",  "arenix 4 KiB (0% THP)",   "#4c9be8", "o-"),
        ("b6_tlb_malloc", "glibc malloc (0% THP)",   "#7f7f7f", "s--"),
        ("b6_tlb_thp_ra", "arenix 2 MiB (100% THP)", "#0b5394", "^-"),
    ]
    for k, lbl, col, fmt in meta:
        ax1.errorbar(valid_sizes, series[k], yerr=errs[k], fmt=fmt, color=col,
                     capsize=3, linewidth=1.8, markersize=6, label=lbl, zorder=3)
    ax1.axvline(18, color="#d62728", linestyle=":", linewidth=1.4, label="L3 cache (18 MiB)")
    ax1.set_xscale("log", base=2)
    ax1.set_xticks(valid_sizes)
    ax1.set_xticklabels([f"{m} MiB" for m in valid_sizes])
    ax1.set_ylabel("Latency per random hop (ns)")
    ax1.set_xlabel("Working-set size (balanced L2 coloring)")
    ax1.set_title("B6 Random-Stride TLB Pointer Chase")
    ax1.legend(loc="upper left", fontsize=8)

    speedups = [a / b if b > 0 else 0.0 for a, b in zip(series["b6_tlb_4k_ra"], series["b6_tlb_thp_ra"])]
    bars = ax2.bar(range(len(valid_sizes)), speedups, color="#0b5394", width=0.58, zorder=3)
    ax2.axhline(1.0, color="#333333", linestyle="--", linewidth=1.0)
    for b, v in zip(bars, speedups):
        ax2.text(b.get_x() + b.get_width() / 2.0, v + 0.025, f"{v:.2f}x",
                 ha="center", va="bottom", fontsize=8.5, fontweight="bold")
    ax2.set_ylim(0, max(speedups) * 1.25)
    ax2.set_xticks(range(len(valid_sizes)))
    ax2.set_xticklabels([f"{m} MiB" for m in valid_sizes])
    ax2.set_ylabel("Speedup (4 KiB / 2 MiB THP)")
    ax2.set_title("THP Gain vs. 4 KiB Pages")

    fig.tight_layout()
    save_fig(fig, "fig3_tlb_sweep")

def plot_fig4_ablation():
    phases = [("phase1", "Phase 1\n(43637cc)"), ("phase2a", "Phase 2a\n(prefault)"),
              ("phase2b", "Phase 2b\n(1-CL fast)"), ("phase2c", "Phase 2c\n(hugepages)")]
    nolto = [load_csv(ABL / f"{p}_nolto.csv") for p, _ in phases]
    lto = [load_csv(ABL / f"{p}_lto.csv") for p, _ in phases]
    if not any(nolto) and not any(lto):
        print("skip fig4_ablation (no ablation CSVs yet)")
        return

    fig, axes = plt.subplots(2, 2, figsize=(10.2, 6.4))
    xs = list(range(len(phases)))
    labels = [lbl for _, lbl in phases]
    w = 0.36

    def bar_pair(ax, case, title, ylabel, log=False, show_faults=False):
        v_nl = [fval(d.get(case), "ns_per_op_median") or 0.0 for d in nolto]
        v_l = [fval(d.get(case), "ns_per_op_median") or 0.0 for d in lto]
        b1 = ax.bar([x - w / 2 for x in xs], v_nl, w, label="No-LTO", color="#4c9be8", zorder=3)
        b2 = ax.bar([x + w / 2 for x in xs], v_l, w, label="ThinLTO", color="#0b5394", zorder=3)
        if log:
            ax.set_yscale("log")
        ymax = max(v_nl + v_l) if (v_nl + v_l) else 1.0
        ax.set_ylim(0.5 if log else 0.0, ymax * (3.2 if log else 1.28))
        for b, v, d in zip(b1, v_nl, nolto):
            if v > 0:
                txt = f"{v:.2f}" if v < 10 else f"{v:.0f}"
                if show_faults:
                    flt = fval(d.get(case), "faults_per_rep")
                    if flt is not None:
                        txt += f"\n({flt:.0f}f)"
                ax.text(b.get_x() + b.get_width() / 2.0, v * (1.12 if log else 1.03),
                        txt, ha="center", va="bottom", fontsize=7)
        for b, v in zip(b2, v_l):
            if v > 0:
                txt = f"{v:.2f}" if v < 10 else f"{v:.0f}"
                ax.text(b.get_x() + b.get_width() / 2.0, v * (1.12 if log else 1.03),
                        txt, ha="center", va="bottom", fontsize=7)
        ax.set_xticks(xs)
        ax.set_xticklabels(labels, fontsize=8)
        ax.set_ylabel(ylabel)
        ax.set_title(title)

    bar_pair(axes[0, 0], "b1_bump_ra", "A. B1 Fast-Path Bump (64 B)", "ns / op")
    bar_pair(axes[0, 1], "b4_touch_prefault_ra", "B. B4 8 MiB Prefault Touch", "ns / op (log)",
             log=True, show_faults=True)

    # Panel C: B6 4 KiB vs THP (ThinLTO)
    ax = axes[1, 0]
    v4k = [fval(d.get("b6_tlb_4k_ra"), "ns_per_op_median") or 0.0 for d in lto]
    vthp = [fval(d.get("b6_tlb_thp_ra"), "ns_per_op_median") or 0.0 for d in lto]
    b1 = ax.bar([x - w / 2 for x in xs], v4k, w, label="4 KiB", color="#4c9be8", zorder=3)
    b2 = ax.bar([x + w / 2 for x in xs], vthp, w, label="THP flag", color="#0b5394", zorder=3)
    for b, v in list(zip(b1, v4k)) + list(zip(b2, vthp)):
        if v > 0:
            ax.text(b.get_x() + b.get_width() / 2.0, v + 0.5, f"{v:.1f}",
                    ha="center", va="bottom", fontsize=7.5)
    ax.set_ylim(0, max(v4k + vthp + [1.0]) * 1.25)
    ax.set_xticks(xs)
    ax.set_xticklabels(labels, fontsize=8)
    ax.set_ylabel("ns / hop (ThinLTO)")
    ax.set_title("C. B6 64 MiB TLB Chase (4 KiB vs THP)")
    ax.legend(fontsize=8)

    bar_pair(axes[1, 1], "b7_growth_ra", "D. B7 Bursty Growth (200 waves)", "ns / op")
    axes[0, 0].legend(fontsize=8)
    fig.suptitle("Phase 1 -> Phase 2c Incremental Ablation (arenix_24115147, cpu=0)",
                 fontsize=11.5, fontweight="bold")
    fig.tight_layout(rect=[0, 0, 1, 0.96])
    save_fig(fig, "fig4_ablation")

def plot_fig5_touch_and_syscalls(lto, je, mi, hooks):
    fig, (ax1, ax2) = plt.subplots(1, 2, figsize=(10.5, 4.0),
                                   gridspec_kw={"width_ratios": [1.25, 1.0]})
    b4_items = [
        ("arenix\ncold", lto.get("b4_touch_cold_ra"), "#d62728"),
        ("jemalloc", je.get("b4_touch_malloc"), "#ff7f0e"),
        ("glibc", lto.get("b4_touch_malloc"), "#7f7f7f"),
        ("mimalloc", mi.get("b4_touch_malloc"), "#9467bd"),
        ("arenix\nTHP+pf", lto.get("b4_touch_huge_ra"), "#0b5394"),
        ("arenix\nprefault", lto.get("b4_touch_prefault_ra"), "#2ca02c"),
    ]
    b4_items = [(l, r, c) for l, r, c in b4_items if r]
    vals = [fval(r, "ns_per_op_median") or 0.0 for _, r, _ in b4_items]
    bars = ax1.bar(range(len(b4_items)), vals, color=[c for _, _, c in b4_items], zorder=3)
    for b, (lbl, r, _) in zip(bars, b4_items):
        v = fval(r, "ns_per_op_median") or 0.0
        flt = fval(r, "faults_per_rep")
        note = f"{v:.1f}\n({flt:.0f}f)" if flt and flt > 0 else f"{v:.1f}"
        ax1.text(b.get_x() + b.get_width() / 2.0, v * 1.15, note,
                 ha="center", va="bottom", fontsize=7.5)
    ax1.set_yscale("log")
    ax1.set_ylim(2, 2200)
    ax1.set_xticks(range(len(b4_items)))
    ax1.set_xticklabels([l for l, _, _ in b4_items], fontsize=8)
    ax1.set_ylabel("ns / 4 KiB page touch (log scale)")
    ax1.set_title("B4 8 MiB First-Touch Cost (ThinLTO)")

    hook_order = [
        ("B1 bump", "b1_bump_ra"),
        ("B2 mixed", "b2_mixed_ra"),
        ("B3 frame", "b3_frame_ra"),
        ("B4 prefault", "b4_touch_prefault_ra"),
        ("B6 4 KiB", "b6_tlb_4k_ra"),
        ("B6 THP", "b6_tlb_thp_ra"),
        ("B7 4K (200w)", "b7_growth_ra"),
        ("B7 THP (200w)", "b7_growth_huge_ra"),
    ]
    h_labels, h_vals = [], []
    for lbl, k in hook_order:
        if k in hooks:
            sv = fval(hooks[k], "syscalls_per_rep")
            if sv is not None:
                h_labels.append(lbl)
                h_vals.append(sv)
    if h_vals:
        cols = ["#2ca02c" if v == 0 else "#0b5394" for v in h_vals]
        bars = ax2.barh(range(len(h_vals)), h_vals, color=cols, zorder=3)
        for b, v in zip(bars, h_vals):
            ax2.text(v + 0.4, b.get_y() + b.get_height() / 2.0, f"{v:.0f}",
                     va="center", ha="left", fontsize=8)
        ax2.set_xlim(0, max(max(h_vals) * 1.25, 20))
        ax2.set_yticks(range(len(h_vals)))
        ax2.set_yticklabels(h_labels, fontsize=8)
        ax2.invert_yaxis()
        ax2.set_xlabel("Memory syscalls / rep (RB_HOOKS=1)")
        ax2.set_title("Syscalls per Rep (B7 overhead = 1.003x)")

    fig.tight_layout()
    save_fig(fig, "fig5_touch_and_syscalls")

def plot_optional_pmu(lto):
    keys = ["cycles_per_op", "l1d_miss_per_op", "llc_miss_per_op", "dtlb_miss_per_op"]
    has_pmu = any(fval(r, k) is not None for r in lto.values() for k in keys)
    if not has_pmu:
        print("skip fig6_pmu_counters (hardware counters n/a on WSL2; re-run on bare-metal Linux)")
        return
    cases = ["b1_bump_ra", "b2_mixed_ra", "b3_frame_ra", "b6_tlb_4k_ra", "b6_tlb_thp_ra"]
    cases = [c for c in cases if c in lto]
    fig, axes = plt.subplots(1, 4, figsize=(12.0, 3.3))
    for ax, k in zip(axes, keys):
        vals = [fval(lto[c], k) or 0.0 for c in cases]
        ax.bar(range(len(cases)), vals, color="#0b5394", zorder=3)
        ax.set_xticks(range(len(cases)))
        ax.set_xticklabels(cases, rotation=30, ha="right", fontsize=7.5)
        ax.set_title(k)
    fig.tight_layout()
    save_fig(fig, "fig6_pmu_counters")

def main():
    nolto = load_csv(B1B7 / "nolto_glibc.csv")
    lto = load_csv(B1B7 / "lto_glibc.csv")
    je = load_csv(B1B7 / "jemalloc.csv")
    mi = load_csv(B1B7 / "mimalloc.csv")
    hooks = load_csv(B1B7 / "hooks_check.csv")

    plot_fig1_throughput(nolto, lto, je, mi)
    plot_fig2_latency(nolto, lto, je, mi)
    plot_fig3_tlb_sweep()
    plot_fig4_ablation()
    plot_fig5_touch_and_syscalls(lto, je, mi, hooks)
    plot_optional_pmu(lto)

if __name__ == "__main__":
    main()
