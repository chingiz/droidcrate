#!/usr/bin/env python3
"""Draw the README benchmark charts from bench/results/*.tsv.

    python3 bench/charts.py          # writes docs/benchmark-{light,dark}.svg and docs/latency-{light,dark}.svg

Static SVGs for GitHub, which renders them as images (no scripts, so no hover). The numbers are
also in the README tables and in bench/RESULTS.md. Emphasis colouring: droidcrate's three backends
in the accent blue, the Android Emulator (the baseline) in gray. Every bar is labelled at its tip,
so there are no axis ticks. Light and dark variants are served with <picture>.
"""
import csv
import os
import re
import statistics
from collections import defaultdict

HERE = os.path.dirname(os.path.abspath(__file__))
RESULTS = os.path.join(HERE, "results")
DOCS = os.path.join(HERE, "..", "docs")

THEMES = {
    # surfaces are GitHub's page colours; the images themselves are transparent
    "light": dict(ink="#191919", ink2="#666666", axis="#c2c2c2", ours="#257de0", base="#8a8a8a",
                  ours_track="#e3eefc", base_track="#ececec"),
    "dark": dict(ink="#efefef", ink2="#9c9c9c", axis="#474747", ours="#338ced", base="#7d7d7d",
                 ours_track="#1c2c42", base_track="#262a30"),
}
FONT = "-apple-system, BlinkMacSystemFont, 'Segoe UI', Helvetica, Arial, sans-serif"
NAMES = {"sim": "droidcrate sim", "native": "droidcrate native", "box": "droidcrate box", "emu": "Android Emulator"}
ORDER = ("sim", "native", "box", "emu")


def rows(name):
    with open(os.path.join(RESULTS, name + ".tsv")) as f:
        return [r for r in csv.reader(f, delimiter="\t") if r]


def load():
    perf = defaultdict(list)
    for r in rows("perf"):
        try:
            perf[(r[0], r[1])].append(float(r[2]))
        except ValueError:
            pass
    boot = defaultdict(list)
    for r in rows("boot"):
        boot[(r[0], r[1])].append(float(r[2]))
    passed = defaultdict(int)
    for r in rows("limits"):
        passed[r[0]] += r[2] == "PASS"

    def p(b, k):
        return statistics.median(perf[(b, k)])

    def bt(b, k):
        return statistics.median(boot[(b, k)])

    return dict(p=p, bt=bt, passed=passed)


def esc(s):
    return s.replace("&", "&amp;").replace("<", "&lt;").replace(">", "&gt;")


def text(x, y, s, size=13, fill="ink", weight=400, anchor="start"):
    return (f'<text x="{x:.1f}" y="{y:.1f}" font-size="{size}" font-weight="{weight}" '
            f'fill="{{{fill}}}" text-anchor="{anchor}">{esc(s)}</text>')


def bar(x0, y, w, h, fill, r=4):
    """Horizontal bar: square at the baseline, 4px rounded data end."""
    w = max(w, 2.0)
    r = min(r, w / 2, h / 2)
    return (f'<path d="M{x0:.1f},{y:.1f} H{x0 + w - r:.1f} Q{x0 + w:.1f},{y:.1f} {x0 + w:.1f},{y + r:.1f} '
            f'V{y + h - r:.1f} Q{x0 + w:.1f},{y + h:.1f} {x0 + w - r:.1f},{y + h:.1f} H{x0:.1f} Z" '
            f'fill="{{{fill}}}"/>')


def panel(x, y, w, title, subtitle, items, fmt, vmax=None, track=False, label_w=150):
    """items: [(label, value, is_ours)]. Returns (svg parts, height)."""
    out = [text(x, y + 16, title, 15, "ink", 600), text(x, y + 35, subtitle, 12, "ink2")]
    top = y + 52
    row_h, bar_h = 30, 18
    bx = x + label_w
    bw = w - label_w - 62                         # room for the value label at the tip
    vmax = vmax or max(v for _, v, _ in items)
    for i, (label, v, ours) in enumerate(items):
        ry = top + i * row_h
        out.append(text(x, ry + bar_h / 2 + 4.5, label, 13, "ink"))
        if track:
            out.append(bar(bx, ry, bw, bar_h, "ours_track" if ours else "base_track"))
        L = bw * v / vmax
        out.append(bar(bx, ry, L, bar_h, "ours" if ours else "base"))
        out.append(text(bx + L + 6, ry + bar_h / 2 + 4.5, fmt(v), 13, "ink", 600))
    h = 52 + len(items) * row_h - (row_h - bar_h)
    out.append(f'<line x1="{bx:.1f}" y1="{top - 4:.1f}" x2="{bx:.1f}" y2="{top + h - 52 + 4:.1f}" '
               f'stroke="{{axis}}" stroke-width="1"/>')
    return out, h


def svg(width, height, parts, theme, title):
    colours = THEMES[theme]
    body = re.sub(r"\{(\w+)\}", lambda m: colours[m.group(1)], "\n  ".join(parts))  # {role} -> hex
    return (f'<svg xmlns="http://www.w3.org/2000/svg" width="{width}" height="{height}" '
            f'viewBox="0 0 {width} {height}" font-family="{FONT}" role="img">\n'
            f'  <title>{esc(title)}</title>\n  {body}\n</svg>\n')


def write(name, width, height, parts, title):
    os.makedirs(DOCS, exist_ok=True)
    for theme in THEMES:
        with open(os.path.join(DOCS, f"{name}-{theme}.svg"), "w") as f:
            f.write(svg(width, height, parts, theme, title))


def main():
    d = load()
    p, bt, passed = d["p"], d["bt"], d["passed"]
    W, gap = 920, 48
    cw = (W - gap) / 2

    a, ha = panel(0, 0, cw, "RAM used on the Mac", "idle, GB · lower is better",
                  [(NAMES[b], p(b, "idle_mem_footprint_mb") / 1000, b != "emu") for b in ORDER],
                  lambda v: f"{v:.2f}" if v < 1 else f"{v:.1f}")
    b, hb = panel(cw + gap, 0, cw, "CPU to run the 15-test suite", "core-seconds · lower is better",
                  [(NAMES[k], p(k, "test_suite_cpu_core_seconds"), k != "emu") for k in ORDER],
                  lambda v: f"{v:.0f}")
    y2 = max(ha, hb) + 40
    c, hc = panel(0, y2, cw, "Time until adb works", "seconds · lower is better",
                  [("sim", bt("sim", "adbd start (warm instance)"), True),
                   ("native", bt("native", "start, existing instance"), True),
                   ("box, VM running", bt("box", "container start, existing /data (VM up)"), True),
                   ("box, VM stopped", bt("box", "VM cold start to Android (VM + container)"), True),
                   ("emulator, snapshot", bt("emu", "quick boot (snapshot)"), False),
                   ("emulator, cold boot", bt("emu", "cold boot (-no-snapshot-load)"), False)],
                  lambda v: f"{v:.1f}")
    e, he = panel(cw + gap, y2, cw, "droidsim limits covered", "probes passed, of 15 · higher is better",
                  [(NAMES[k], passed[k], k != "emu") for k in ORDER],
                  lambda v: f"{v:.0f} / 15", vmax=15, track=True)
    write("benchmark", W, int(y2 + max(hc, he) + 4), a + b + c + e,
          "droidcrate vs the Android Emulator: RAM, CPU, start time and droidsim limits covered")

    W3, gap3 = 920, 36
    cw3 = (W3 - 2 * gap3) / 3
    parts, hmax = [], 0
    for i, (title, key) in enumerate([("adb install", "install_fresh_s"),
                                      ("Cold app start", "app_start_wall_s"),
                                      ("One-test round trip", "instrument_roundtrip_s")]):
        part, h = panel(i * (cw3 + gap3), 0, cw3, title, "seconds, median · lower is better",
                        [(k if k != "emu" else "emulator", p(k, key), k != "emu") for k in ORDER],
                        lambda v: f"{v:.2f}", label_w=78)
        parts += part
        hmax = max(hmax, h)
    write("latency", W3, int(hmax + 4), parts,
          "Day-to-day latency: adb install, cold app start, one-test instrumentation round trip")


if __name__ == "__main__":
    main()
