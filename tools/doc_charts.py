#!/usr/bin/env python3
"""Charts for the documentation (docs/images/chart-*.png).

Every number below is copied from a measurement quoted in the docs or the changelog; the source is named next to
each data set. Run: python3 -I tools/doc_charts.py [OUTDIR]   (default docs/images). Needs matplotlib.
"""
import os
import sys

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt  # noqa: E402

OUT = sys.argv[1] if len(sys.argv) > 1 else os.path.join(os.path.dirname(__file__), "..", "docs", "images")

# Palette: one validated categorical set (slots 1-3), neutral greys for context and text.
S1, S2, S3 = "#257de0", "#f47230", "#00b894"
GREY = "#b8b8b8"
TEXT, TEXT2 = "#191919", "#666666"

plt.rcParams.update({
    "font.family": "DejaVu Sans",
    "font.size": 10,
    "axes.edgecolor": GREY,
    "axes.labelcolor": TEXT2,
    "axes.titlesize": 12,
    "axes.titleweight": "bold",
    "axes.titlecolor": TEXT,
    "axes.titlelocation": "left",
    "axes.spines.top": False,
    "axes.spines.right": False,
    "xtick.color": TEXT2,
    "ytick.color": TEXT2,
    "grid.color": "#e6e6e6",
    "grid.linewidth": 0.8,
    "figure.facecolor": "white",
    "axes.facecolor": "white",
    "savefig.dpi": 150,
})


def note(fig, text):
    fig.text(0.01, -0.09, text, ha="left", va="top", fontsize=7.5, color=TEXT2)


def save(fig, name):
    os.makedirs(OUT, exist_ok=True)
    path = os.path.join(OUT, name)
    fig.savefig(path, bbox_inches="tight", pad_inches=0.15)
    plt.close(fig)
    print("wrote", path)


def chart_weak_signal():
    # CHANGELOG 0.1.0-beta4, "Weak signal": make rxbench, four real wide-filter recordings with added noise,
    # luma PSNR of the weak-signal decoder against the decoder before it.
    cn = [4, 5, 6, 7, 8, 10]
    gain = [6.1, 5.1, 3.5, 1.8, 1.0, 0.4]
    fig, ax = plt.subplots(figsize=(6.4, 3.4))
    ax.plot(cn, gain, color=S1, lw=2, marker="o", ms=6, mec="white", mew=1.5)
    for x, y in zip(cn, gain):
        ax.annotate(f"+{y:.1f}", (x, y), textcoords="offset points", xytext=(0, 8), ha="center",
                    fontsize=9, color=TEXT)
    ax.set_xlabel("carrier to noise, dB (lower = weaker signal)")
    ax.set_ylabel("luma PSNR gain, dB")
    ax.set_ylim(0, 7.5)
    ax.set_xlim(3.5, 10.5)
    ax.invert_xaxis()
    ax.grid(axis="y")
    ax.set_title("Weak-signal decoder: picture gain as the signal fades")
    note(fig, "Offline benchmark (tools/rxbench): four real recordings with added noise. "
              "Above about 16 dB C/N the decoder output is unchanged.")
    save(fig, "chart-weak-signal.png")


def chart_diversity_box():
    # CHANGELOG 0.1.0-beta4: box, 2026-12-03, NTSC, a shadow moved over the antennas by hand,
    # share of fields with the picture locked.
    names = ["one antenna", "FRAME\n(switch per USB frame)", "PER LINE\n(switch in every line's pause)"]
    vals = [20.5, 73.7, 88.6]
    fig, ax = plt.subplots(figsize=(6.4, 2.7))
    colors = [GREY, GREY, S1]
    ax.barh(names, vals, color=colors, height=0.55)
    for i, v in enumerate(vals):
        ax.text(v + 1.2, i, f"{v:.1f} %", va="center", fontsize=9.5, color=TEXT)
    ax.set_xlim(0, 105)
    ax.set_xlabel("fields with the picture locked, %")
    ax.grid(axis="x")
    ax.set_axisbelow(True)
    ax.set_title("Diversity on the box: a shadow moved over the antennas")
    note(fig, "Measured on the box, 2026-12-03: standard sample path, NTSC, a shadow moved over the antennas by hand.")
    save(fig, "chart-diversity-box.png")


def chart_latency():
    # README / docs/LATENCY.md: capture -> HDMI out, measured inside the box from the receiver's time stamps.
    # Standard path; 2026-11-26 (720p59.94) and 2026-12-05 (1080p59.94, Refresh Sync on).
    rows = [
        ("TEAR-FREE, Refresh Sync off", 19.0, 36.0, "19 - 36 ms (drifts with the camera/screen phase)"),
        ("TEAR-FREE, Refresh Sync on", 21.0, 21.8, "21.0 - 21.8 ms (top - bottom row)"),
        ("LOWEST DELAY, Refresh Sync off", 10.0, 10.0, "about 10 ms mean, tear line wanders"),
        ("LOWEST DELAY, Refresh Sync on", 4.4, 4.4, "4.4 ms mean, tears in ~0.3 % of refreshes"),
    ]
    fig, ax = plt.subplots(figsize=(7.2, 3.0))
    for i, (name, lo, hi, label) in enumerate(rows):
        y = len(rows) - 1 - i
        color = S1 if "on" in name.split(",")[1] else GREY
        if hi - lo > 0.5:
            ax.plot([lo, hi], [y, y], color=color, lw=7, solid_capstyle="round")
        else:
            ax.plot([lo], [y], marker="o", ms=10, color=color, mec="white", mew=1.5)
        ax.text(hi + 1.2, y, label, va="center", fontsize=8.5, color=TEXT2)
    ax.set_yticks(range(len(rows)))
    ax.set_yticklabels([r[0] for r in reversed(rows)])
    ax.set_xlim(0, 62)
    ax.set_xticks(range(0, 41, 5))
    ax.set_xlabel("capture to HDMI output, ms")
    ax.grid(axis="x")
    ax.set_axisbelow(True)
    ax.spines["left"].set_visible(False)
    ax.tick_params(axis="y", length=0)
    ax.set_title("Receiver latency inside the box")
    note(fig, "From the receiver's own time stamps: radio sample time to the line leaving the HDMI port. "
              "Camera and screen delays come on top. Not a glass-to-glass measurement.")
    save(fig, "chart-latency.png")


def chart_outage():
    # Diversity simulation (two independent Rayleigh-fading chains, Jakes spectrum at 5.8 GHz, mean C/N 14 dB per
    # antenna; outage = share of time the used signal is under 6 dB C/N). Development notes 2026-12-06, sim5b_14db.
    speeds = [3, 10, 30]
    series = [
        ("one antenna", [14.0, 14.6, 14.3], GREY),
        ("standard path, per line (idealised level)", [2.1, 2.0, 2.7], S1),
        ("DMA path, first line-timed image", [2.6, 3.3, 6.1], S2),
        ("DMA path, decision before every line (1.5 dB)", [2.3, 2.6, 3.5], S3),
    ]
    fig, ax = plt.subplots(figsize=(7.2, 3.6))
    for name, vals, color in series:
        ax.plot(speeds, vals, color=color, lw=2, marker="o", ms=6, mec="white", mew=1.5)
        ax.text(31.5, vals[-1], name, va="center", fontsize=8.5, color=TEXT)
    ax.set_xscale("log")
    ax.set_xticks(speeds)
    ax.set_xticklabels([f"{v} m/s" for v in speeds])
    ax.minorticks_off()
    ax.set_xlim(2.6, 33)
    ax.set_ylim(0, 16)
    ax.set_ylabel("outage, % of time under 6 dB C/N")
    ax.set_xlabel("relative speed (how fast the fading changes)")
    ax.grid(axis="y")
    ax.set_title("Diversity, simulated: outage against speed")
    note(fig, "Model: two independent Rayleigh-fading antennas, mean C/N 14 dB each; the radio's measured switch timing "
              "and probe pattern. A simulation, not a field test.")
    save(fig, "chart-diversity-outage.png")


def chart_cpu():
    # Host CPU at a strong signal (~28-30 dB), box, 30 s windows; % of one core, 400 % = all four Cortex-A55 cores.
    # Development notes 2026-12-05 / 2026-12-06 (per-thread tables). Mode 59: 348-354 % over four runs.
    names = ["standard path", "DMA wide, free-running reads", "DMA wide, paced reads + diversity"]
    vals = [306, 360, 351]
    labels = ["306 %", "360 %  (~1.3 dropped frames/s)", "348 - 354 %  (0 drops)"]
    fig, ax = plt.subplots(figsize=(7.2, 2.6))
    ax.barh(names[::-1], vals[::-1], color=S1, height=0.5)
    for i, (v, lab) in enumerate(zip(vals[::-1], labels[::-1])):
        ax.text(410, i, lab, va="center", fontsize=8.5, color=TEXT)
    ax.axvline(400, color=TEXT2, lw=1, ls=(0, (4, 3)))
    ax.text(397, 2.55, "all four cores", ha="right", va="bottom", fontsize=8, color=TEXT2)
    ax.set_xlim(0, 600)
    ax.set_xticks(range(0, 401, 100))
    ax.set_xlabel("host CPU, % of one core")
    ax.grid(axis="x")
    ax.set_axisbelow(True)
    ax.set_title("Host CPU at a strong signal")
    note(fig, "Measured on the box, per-thread CPU over 30 s. The DMA path is in development; reducing its load is "
              "on the roadmap.")
    save(fig, "chart-cpu.png")


if __name__ == "__main__":
    chart_weak_signal()
    chart_diversity_box()
    chart_latency()
    chart_outage()
    chart_cpu()
