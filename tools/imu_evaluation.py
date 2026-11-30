"""Capture DK evaluation UART records or regenerate plots from a saved CSV."""
import argparse
import csv
import json
import time
from pathlib import Path

import numpy as np

AXES = [f"{group}_{axis}" for group in ("gyro", "accel", "corrected_gyro", "linear_accel")
        for axis in "xyz"]
FIELDS = ["kind", "device_ms", "sequence", "mode", "calibrated", *AXES]
MODES = {-1: "fault", 0: "off", 1: "idle", 2: "practice"}
TARGET = {"off": 0, "idle": 12.5, "practice": 416}


def decode(line):
    tag, *fields = line.strip().split(b",")
    if tag not in (b"EVM", b"EVI", b"EVS"):
        return
    values = list(map(int, fields))
    if tag == b"EVM":
        stamp, mode = values
        return ["state", stamp, "", MODES[mode], "", *([""] * 12)]
    if tag == b"EVI":
        stamp, seq = values
        return ["sample", stamp, seq, "idle", "", *([""] * 12)]
    stamp, seq, valid, *axes = values
    if len(axes) != 12 or valid not in (0, 1):
        raise ValueError("invalid axes")
    units = [10]*3 + [1]*3 + [100]*3 + [1]*3
    data = [v / scale for v, scale in zip(axes, units)]
    return ["sample", stamp, seq, "practice", valid, *data[:6],
            *(data[6:] if valid else [""]*6)]


def capture(port, seconds, path):
    import serial
    count = invalid = 0
    with serial.Serial(port, 1000000, timeout=0.2) as uart, path.open("x") as file:
        writer = csv.writer(file)
        writer.writerow(FIELDS)
        uart.reset_input_buffer()
        start = time.monotonic()
        try:
            while time.monotonic() - start < seconds:
                try:
                    row = decode(uart.readline())
                except (ValueError, KeyError):
                    invalid += 1
                    continue
                if row:
                    writer.writerow(row)
                    count += 1
        except KeyboardInterrupt:
            pass
    print(f"Saved {count} records, {invalid} malformed evaluation lines to {path}")


def add_controls(fig, traces):
    """Each plotted artist is visible when all its group checkboxes are on."""
    from matplotlib.widgets import CheckButtons
    labels = list(dict.fromkeys(label for _, groups in traces for label in groups))
    fig.subplots_adjust(right=.79)
    panel = fig.add_axes([.81, .42, .18, .48])
    panel.set_title("Show traces")
    checks = CheckButtons(panel, labels, [True] * len(labels))

    def refresh(_):
        enabled = dict(zip(labels, checks.get_status()))
        for artist, groups in traces:
            artist.set_visible(all(enabled[group] for group in groups))
        fig.canvas.draw_idle()

    checks.on_clicked(refresh)
    fig.trace_controls = checks  # Keep the widget alive throughout the GUI event loop.


PLOT_W, PLOT_H, EXPORT_SCALE = 640, 420, 4
PAGE = """<!doctype html><html><head><meta charset="utf-8"><title>@TITLE@</title>
<style>
body{font-family:Arial,Helvetica,sans-serif;margin:24px;background:#f4f4f4;color:#222}
h1{font-size:22px} h2{font-size:18px;margin:28px 0 8px} p.note{max-width:900px;color:#444}
.grid{display:flex;flex-wrap:wrap;gap:16px}
.card{background:#fff;border:1px solid #ccc;padding:8px;width:@W@px}
.plot{width:@W@px;height:@H@px}
.bar{display:flex;gap:8px;align-items:center;margin-top:4px;font-size:13px}
button{font:inherit;padding:3px 10px;cursor:pointer} .msg{color:#060}
</style><script>@PLOTLYJS@</script></head><body>
<h1>@TITLE@</h1>
<p class="note">@NOTE@ Each panel is an independent figure with a white background and no
title, ready to paste into a report. <b>Copy PNG</b> places a @PX@&times;@PY@ px image on the
clipboard (falls back to a download if the browser blocks clipboard access); <b>Save PNG</b>
downloads it. Zoom for exploration; export uses the current view.</p>
<div id="root"></div>
<script>
const W=@W@,H=@H@,S=@S@,GROUPS=@DATA@;
const font={family:"Arial, Helvetica, sans-serif",size:14,color:"black"};
const ax={showline:true,mirror:true,linecolor:"black",linewidth:1,ticks:"outside",
  showgrid:true,gridcolor:"#e3e3e3",zeroline:false,automargin:true,autorange:true};
const root=document.getElementById("root");
for(const g of GROUPS){
  const h=document.createElement("h2");h.textContent=g.title+" ("+g.unit+")";root.append(h);
  const grid=document.createElement("div");grid.className="grid";root.append(grid);
  for(const p of g.plots){
    const card=document.createElement("div");card.className="card";
    card.innerHTML='<div class="plot" id="'+p.id+'"></div><div class="bar">'+
      '<button data-act="copy">Copy PNG</button><button data-act="save">Save PNG</button>'+
      '<span class="msg"></span></div>';
    grid.append(card);
    const traces=p.traces.map(([name,y,color])=>({type:"scattergl",mode:"lines",x:g.t,y,name,
      line:{color,width:1.2}}));
    const shapes=g.spans.map(([a,b])=>({type:"rect",xref:"x",yref:"paper",x0:a,x1:b,y0:0,y1:1,
      fillcolor:"gray",opacity:.15,line:{width:0},layer:"below"}));
    Plotly.newPlot(p.id,traces,{width:W,height:H,font,paper_bgcolor:"white",plot_bgcolor:"white",
      margin:{l:70,r:20,t:20,b:60},shapes,
      xaxis:{...ax,title:{text:"Time (s)",standoff:8}},
      yaxis:{...ax,title:{text:p.ylabel,standoff:8}},
      showlegend:traces.length>1,legend:{x:.99,y:.99,xanchor:"right",yanchor:"top",bgcolor:"rgba(255,255,255,.85)",
        bordercolor:"black",borderwidth:1,font:{size:12}}},
      {scrollZoom:true,displaylogo:false,responsive:false});
    card.querySelector('[data-act="copy"]').onclick=e=>copyPlot(p.id,e.target);
    card.querySelector('[data-act="save"]').onclick=()=>savePlot(p.id);
  }
}
const png=id=>Plotly.toImage(document.getElementById(id),{format:"png",width:W,height:H,scale:S});
async function savePlot(id){const a=document.createElement("a");a.href=await png(id);
  a.download=id+".png";a.click();}
async function copyPlot(id,btn){
  const note=btn.parentNode.querySelector(".msg");
  try{const blob=await (await fetch(await png(id))).blob();
    await navigator.clipboard.write([new ClipboardItem({"image/png":blob})]);
    note.textContent="Copied";}
  catch(e){await savePlot(id);note.textContent="Clipboard unavailable; downloaded";}
  setTimeout(()=>note.textContent="",3000);}
</script></body></html>"""


def write_plot_page(path, title, note, groups, plotlyjs=None):
    """Write a standalone page of individually exportable plots, Plotly.js embedded.

    groups: [{title, unit, t, spans, plots: [{id, ylabel, traces: [[name, y, color]]}]}].
    Plotly.js comes from the plotly package unless plotlyjs (source text) is given.
    """
    if plotlyjs is None:
        from plotly.offline import get_plotlyjs
        plotlyjs = get_plotlyjs()
    page = (PAGE.replace("@PLOTLYJS@", "@@JS@@").replace("@TITLE@", title)
            .replace("@NOTE@", note).replace("@W@", str(PLOT_W))
            .replace("@H@", str(PLOT_H)).replace("@S@", str(EXPORT_SCALE))
            .replace("@PX@", str(PLOT_W * EXPORT_SCALE)).replace("@PY@", str(PLOT_H * EXPORT_SCALE))
            .replace("@DATA@", json.dumps(groups, separators=(",", ":")))
            .replace("@@JS@@", plotlyjs.replace("</script", r"<\/script")))
    Path(path).write_text(page, encoding="utf-8")


def clean(values, digits=3):
    return [None if not np.isfinite(v) else round(float(v), digits) for v in values]


def save_motion_html(path, t, data, calibrating, thresholds=(), plotlyjs=None):
    """One standalone raw-vs-corrected plot per axis and magnitude.

    Sensitivity thresholds are not drawn.
    """
    changes = np.diff(calibrating.astype(int), prepend=0, append=0)
    spans = [[float(t[a]), float(t[min(b, len(t) - 1)])]
             for a, b in zip(np.flatnonzero(changes == 1), np.flatnonzero(changes == -1))]
    groups = []
    for title, key, unit, col in (("Angular velocity", "gyro", "deg/s", 0),
                                  ("Acceleration", "accel", "mg", 3)):
        raw, corrected = data[:, col:col + 3], data[:, 6 + col:9 + col]
        series = [(f"{a}-axis", a.lower(), raw[:, i], corrected[:, i]) for i, a in enumerate("XYZ")]
        series.append(("magnitude", "magnitude", np.linalg.norm(raw, axis=1),
                       np.linalg.norm(corrected, axis=1)))
        groups.append(dict(title=title, unit=unit, t=clean(t, 4), spans=spans, plots=[
            dict(id=f"{key}-{ident}", ylabel=f"{title} {label} ({unit})",
                 traces=[["Before calibration", clean(before), "#555555"],
                         ["After calibration", clean(after), "#D55E00"]])
            for label, ident, before, after in series]))
    write_plot_page(path, "IMU motion: raw vs. calibration-corrected",
                    "Gray bands mark samples awaiting calibration, where no corrected value exists.",
                    groups, plotlyjs)


def ictus_series(t, data, active):
    """Practice-mode (416 Hz) magnitudes: uncalibrated gyro, calibrated linear acceleration.

    Samples outside practice mode are NaN, so plots leave gaps instead of joining segments.
    Linear acceleration exists only after calibration, so earlier samples are also gaps.
    """
    gyro = np.where(active, np.linalg.norm(data[:, 0:3], axis=1), np.nan)
    linear = np.where(active, np.linalg.norm(data[:, 9:12], axis=1), np.nan)
    return [("gyro-magnitude", "Uncalibrated angular speed (deg/s)", "Angular speed (deg/s)", gyro),
            ("linear-accel-magnitude", "Linear acceleration magnitude (mg)",
             "Linear acceleration magnitude (mg)", linear)]


def save_ictus(folder, t, data, active, plotlyjs=None):
    """Report plots for checking that motion peaks coincide with ictus: HTML and 300 dpi PNG."""
    from matplotlib.figure import Figure
    series = ictus_series(t, data, active)
    write_plot_page(folder / "ictus.html", "Ictus evaluation: practice-mode motion magnitude",
                    "Only practice-mode samples are shown; other intervals are gaps.",
                    [dict(title="Practice-mode motion", unit="deg/s, mg", t=clean(t, 4), spans=[],
                          plots=[dict(id=ident, ylabel=label, traces=[[label, clean(y), "#0072B2"]])
                                 for ident, _, label, y in series])], plotlyjs)
    for ident, _, label, y in series:
        fig = Figure(figsize=(6.4, 3.2), dpi=300)
        ax = fig.subplots()
        ax.plot(t, y, color="#0072B2", lw=.6)
        ax.set(xlabel="Time (s)", ylabel=label)
        ax.margins(x=0)
        ax.grid(color="#e3e3e3", lw=.5)
        fig.tight_layout()
        fig.savefig(folder / f"ictus-{ident}.png")


def analyze(path, png=False, ictus=False):
    import matplotlib
    if png:
        matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    with path.open() as file:
        rows = list(csv.DictReader(file))
    if not rows:
        raise SystemExit("No evaluation records. Check firmware, UART port and baud rate.")
    stamp = np.array([int(r["device_ms"]) for r in rows])
    if np.any(np.diff(stamp) < 0):
        raise SystemExit("Device clock restarted or wrapped. Analyze separate runs.")
    t = (stamp - stamp[0]) / 1000
    modes = np.array([r["mode"] for r in rows])
    samples = np.array([r["kind"] == "sample" for r in rows])
    seq = [int(r["sequence"]) for r in rows if r["sequence"]]
    summary = {"duration_s": float(t[-1]), "missing_uart_records":
               sum((b-a-1) % 2**32 for a,b in zip(seq, seq[1:])), "states": []}
    fig, ax = plt.subplots()
    traces = []
    for lo, hi in zip(starts := np.r_[0, np.flatnonzero(modes[1:] != modes[:-1])+1],
                      np.r_[starts[1:],len(rows)]):
        mode = modes[lo]
        end = t[hi] if hi < len(t) else t[-1]
        times = t[lo:hi][samples[lo:hi]]
        edges = np.arange(t[lo]+1, end+1e-8, .1)
        rates = np.searchsorted(times, edges, side="right") - np.searchsorted(times, edges-1, side="right")
        target = TARGET.get(mode)
        result = {"mode": str(mode), "start_s": float(t[lo]), "samples": len(times)}
        ax.axvline(t[lo], color="grey", lw=.6)
        ax.text(t[lo], .98, mode, transform=ax.get_xaxis_transform(), va="top", fontsize=8)
        if target is not None:
            target_line = ax.hlines(target,t[lo],end,linestyles="dashed",colors="orange")
            traces.append((target_line, ("Target",)))
        if len(rates):
            result.update(mean_hz=float(rates.mean()), sd_hz=float(rates.std()))
            measured, = ax.plot(edges,rates,color="navy")
            traces.append((measured, ("Measured",)))
            if target is not None:
                good = abs(rates-target) <= max(1,.05*target)
                stable = np.where(np.convolve(good.astype(int),np.ones(5),mode="valid")==5)[0] if len(good)>=5 else []
                result["settled_s"] = float(edges[stable[0]]-t[lo]) if len(stable) else None
        if mode == "practice":
            result["gaps_over_1_5_periods"] = int(sum(np.diff(times)>1.5/416))
        summary["states"].append(result)
    ax.set(xlabel="Device time since first record (s)",ylabel="Fresh samples / second",
           title="Measured sampling rate and configured targets (dashed)")
    fig.tight_layout()
    fig.savefig(path.parent/"sampling-rate.png")
    if png:
        plt.close(fig)
    elif traces:
        add_controls(fig, traces)
    practice = modes == "practice"
    active = practice & samples
    if active.any():
        data = np.array([[float(r[k]) if r[k] else np.nan for k in AXES] for r in rows])
        valid = np.isfinite(data[:,6])
        fig, axes = plt.subplots(3,2,figsize=(12,9),sharex=True)
        traces = []
        for j,(group,unit) in enumerate([("Gyroscope","deg/s"),("Acceleration","mg")]):
            for col,offset in enumerate([0,6]):
                xyz = data[:,offset+j*3:offset+j*3+3]
                ax = axes[j,col]
                source = "Raw" if col == 0 else "Corrected"
                for line, axis in zip(ax.plot(t,xyz,lw=.7), "XYZ"):
                    traces.append((line, (source, axis)))
                ax.legend("XYZ")
                ax.set_ylabel(unit)
                ax.set_title(("Raw " if col==0 else "Corrected ")+group)
                ax = axes[2,j]
                mag = np.linalg.norm(xyz,axis=1)
                magnitude, = ax.plot(t,mag,lw=.8,label=source)
                traces.append((magnitude, (source,)))
                if valid.any():
                    summary[f"{group}_{col}_paired"] = dict(axis_mean=xyz[valid].mean(axis=0).tolist(),
                        axis_sd=xyz[valid].std(axis=0).tolist(),mean_magnitude=float(mag[valid].mean()))
            axes[2,j].set(xlabel="Time (s)",ylabel=unit,title=group+" magnitude")
        thresholds = [(22,"Gentle"),(30,"Balanced"),(40,"Deliberate")]
        save_motion_html(path.parent/"motion.html", t, data, active & ~valid, thresholds)
        if ictus:
            save_ictus(path.parent, t, data, active)
        for value,label in thresholds:
            threshold = axes[2,0].axhline(value,ls=":",lw=.8,label=label)
            traces.append((threshold, (label,)))
        for ax in axes.flat:
            ax.fill_between(t,0,1,where=active & ~valid,transform=ax.get_xaxis_transform(),alpha=.13,color="grey")
        for ax in axes[2]: ax.legend()
        fig.tight_layout()
        if png:
            fig.savefig(path.parent/"motion.png")
            plt.close(fig)
        else:
            add_controls(fig, traces)
    (path.parent/"statistics.json").write_text(json.dumps(summary,indent=2)+"\n")

    if not png:
        plt.show()


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    options = parser.add_mutually_exclusive_group(required=True)
    options.add_argument("--port")
    options.add_argument("--analyze",type=Path)
    parser.add_argument("--out",type=Path)
    parser.add_argument("--seconds",type=float,default=180)
    parser.add_argument("--png", action="store_true", help="Write PNG files instead of opening interactive windows")
    parser.add_argument("--ictus", action="store_true",
                        help="Also write practice-mode (416 Hz) uncalibrated gyro magnitude and "
                             "linear acceleration magnitude plots (ictus.html, ictus-*.png)")
    args = parser.parse_args()
    if args.port:
        if not args.out or not args.seconds > 0:
            parser.error("Capture needs --out NEW_DIRECTORY and positive --seconds")
        args.out.mkdir(parents=True,exist_ok=False)
        path = args.out/"samples.csv"
        capture(args.port,args.seconds,path)
    else:
        path = args.analyze
    analyze(path, png=args.png, ictus=args.ictus)
