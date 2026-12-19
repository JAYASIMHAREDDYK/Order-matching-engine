import csv
from pathlib import Path
import matplotlib.pyplot as plt

root = Path(__file__).parent


def read(name):
    with (root / name).open() as f:
        return {r["scenario"]: r for r in csv.DictReader(f)}


old, new = read("original.csv"), read("current.csv")
fig, axes = plt.subplots(1, 2, figsize=(11, 5), layout="constrained")
for ax, metric, title in zip(axes, ("p50_ns", "p99_ns"), ("Median", "99th percentile")):
    for offset, table, color, label in [
        (-0.18, old, "#8692a3", "Original"),
        (0.18, new, "#037b76", "Current"),
    ]:
        ax.barh(
            [i + offset for i, k in enumerate(new) if k in table],
            [float(table[k][metric]) for k in new if k in table],
            0.34,
            color=color,
            label=label,
        )
    ax.set_yticks(range(len(new)), new)
    ax.set_title(title)
    ax.set_xlabel("Batch mean (ns/order)")
    ax.legend()
fig.savefig(root / "latency.png", dpi=160)
