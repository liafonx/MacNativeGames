#!/usr/bin/env python3
"""drops_report.py: reads the TOTK fps-drop recorder's TSV (runtime/drop_recorder.c) and names the likely cause of each drop.

  drops_report.py [path] [--last-session] [--since YYYY-MM-DD[THH:MM]] [--mem]

The default path is ~/Library/Logs/MacNativeGames/totk-drops.tsv. The file starts with `# totk-drops v1`; each row is a
kind (session, mem, drop_start, drop) and tab-separated key=value cells. `-` or an empty value is missing. Unknown kinds
and keys are ignored. A last line without a newline is a row cut short and is skipped. Drop ids restart in every
session, so a drop_start and its drop row pair by (session, id); a drop_start without a drop row is a partial drop."""
import argparse
import math
import sys
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path

DEFAULT_PATH = "~/Library/Logs/MacNativeGames/totk-drops.tsv"

# Every threshold of the cause rules and the contributor notes. A rule whose input is missing does not match.
THRESHOLDS = {
    "thermal_level": 2,           # thermal >= this is the thermal cause (1 fair, 2 serious, 3 critical)
    "lowpower_core_ratio": 0.9,   # Low Power Mode counts as thermal when game_cores <= this x game_cores_b
    "comp_rise_mb": 100,          # memory pressure: the game's compressed memory grew by at least this
    "pressure_level": 2,          # memory pressure: system pressure level (2 warning, 4 critical) ...
    "sys_swap_mb": 256,           # memory pressure on the Mac: at that pressure level, swap grew by this much ...
    "sys_comp_mb_s": 50,          # ... or the Mac compressed this many MB/s
    "pagein_ratio": 3,            # ... or page-ins/s >= this x max(baseline, 1) ...
    "gdecomp_ratio": 3,           # ... or decompression MB/s >= this x max(baseline, 1)
    "bg_cores_min": 2.0,          # background load: other processes use at least this many cores ...
    "bg_cores_ratio": 2,          # ... and at least this x max(baseline, bg_cores_floor)
    "bg_cores_floor": 0.25,
    "bg_drop_ratio": 0.9,         # ... and game_cores or thr_pct fell to this x its baseline
    "shader_frac": 0.2,           # shader compile: make_ms is at least this share of the drop's time, with pso_n > 0
    "texture_frac": 0.2,          # texture streaming: up_ms is at least this share of the drop's time, with up_mb > 0
    "gpu_ratio": 0.9,             # GPU-bound: gpu_ms >= this x ft_p50 ...
    "gpu_n_frac": 0.8,            # ... and GPU times known for this share of the frames (the CPU-bound rule needs it too)
    "lowest_step_width": 0.81,    # "at the lowest step": scene_min width <= this x the session's largest scene width
    "cpu_thr_pct": 85,            # CPU-bound: busiest thread at least this busy ...
    "cpu_gpu_ratio": 0.8,         # ... and gpu_ms < this x ft_p50
    "stall_s": 1,                 # stall: at least this many seconds without a frame ...
    "hitch_n": 2,                 # ... or at least this many hitches ...
    "hitch_ft_p50": 20,           # ... with a median frame time below this (ms)
    "iv2_frac": 0.25,             # contributor: game frame controller at interval >= 2 for this share of frames
    "swap_rise_mb": 200,          # contributor: swap grew by this much
    "pagein_min": 5,              # contributor: page-ins/s at least this, and the ratio below
    "pagein_note_ratio": 2,
    "gdecomp_note_mbs": 5,        # contributor: decompression MB/s
    "comp_note_mb": 50,           # contributor: compressed memory grew by this much
    "thr_sys_pct": 25,            # contributor: busiest thread spends this much in the kernel
    "footprint_frac": 0.9,        # contributor: footprint peak >= this x the session's RAM
    "other_cores_note": 1.5,      # contributor: other processes use this many cores
    "up_mb_note": 100,            # contributor: texture upload MB
    "pso_note": 10,               # contributor: shaders compiled
    "hitch_note": 1,              # contributor: hitches
    "active_frac_min": 0.95,      # contributor: window active less than this share of the drop
}
T = THRESHOLDS

STR_KEYS = {"wall", "thr", "top", "power", "scene", "scene_min", "build", "model", "os", "fixed_res", "drs_ms", "render_res"}
THERMAL_NAMES = {1: "fair", 2: "serious", 3: "critical"}
PRESSURE_NAMES = {2: "warning", 4: "critical"}
MEM_COLS = [("wall", "wall"), ("t", "t"), ("fp_mb", "fp"), ("gfx_mb", "gfx"), ("comp_mb", "comp"), ("mtl_mb", "mtl"), ("malloc_mb", "malloc"),
            ("copies_mb", "copies"), ("idle_copies_mb", "idle copies"), ("pressure", "pressure"), ("swap_mb", "swap"), ("fps", "fps"), ("scene", "scene")]
CAUSES = ["thermal", "memory pressure", "background load", "shader compile", "texture streaming", "GPU-bound", "game-thread CPU-bound", "stall"]
PARTIAL_TEXT = "partial: no end row (game closed or killed)"


@dataclass
class Drop:
    id: int
    start: dict | None = None
    end: dict | None = None

    @property
    def row(self):
        return self.end if self.end is not None else self.start

    @property
    def partial(self):
        return self.end is None


@dataclass
class Session:
    row: dict = field(default_factory=dict)
    drops: list = field(default_factory=list)
    mems: list = field(default_factory=list)


@dataclass
class Log:
    sessions: list = field(default_factory=list)
    truncated: int = 0


def parse_value(key, text):
    if text in ("", "-"):
        return None
    if key in STR_KEYS:
        return text
    try:
        v = float(text)
    except ValueError:
        return None   # a value of the wrong type is missing
    return v if math.isfinite(v) else None


def parse(text):
    """Rows grouped by session. A last line without a newline is skipped and counted in Log.truncated; a row that the
    recorder marked torn=1 (cut short by a kill, marked at the next start) is skipped."""
    lines = text.split("\n")
    log = Log()
    if lines and lines[-1] != "":
        log.truncated = 1
    lines.pop()
    by_id = {}
    rows = []
    for line in lines:
        if not line or line.startswith("#"):
            continue
        cells = line.split("\t")
        if cells[0] not in ("session", "mem", "drop_start", "drop"):
            continue
        row = {}
        for cell in cells[1:]:
            key, sep, value = cell.partition("=")
            if sep:
                row[key] = parse_value(key, value)
        if "torn" not in row:
            rows.append((cells[0], row))
    for kind, row in rows:
        if kind == "session" or not log.sessions:
            log.sessions.append(Session(row if kind == "session" else {}))
            by_id = {}
            if kind == "session":
                continue
        session = log.sessions[-1]
        if kind == "mem":
            session.mems.append(row)
            continue
        did = row.get("id")
        if did is None:
            continue
        drop = by_id.get(did)
        if drop is None:
            drop = by_id[did] = Drop(int(did))
            session.drops.append(drop)
        if kind == "drop_start":
            drop.start = row
        else:
            drop.end = row
    return log


def local_time(wall):
    """A row's wall text (ISO with %z) as a naive local datetime, or None."""
    try:
        return datetime.strptime(wall, "%Y-%m-%dT%H:%M:%S%z").astimezone().replace(tzinfo=None)
    except (TypeError, ValueError):
        return None


def parse_since(text):
    for fmt in ("%Y-%m-%dT%H:%M", "%Y-%m-%d"):
        try:
            return datetime.strptime(text, fmt)
        except ValueError:
            pass
    raise argparse.ArgumentTypeError(f"{text!r}: use YYYY-MM-DD or YYYY-MM-DDTHH:MM")


# ---- the cause rules ----
def ge(a, b):
    return a is not None and b is not None and a >= b


def le(a, b):
    return a is not None and b is not None and a <= b


def diff(row, a, b):
    return row[a] - row[b] if row.get(a) is not None and row.get(b) is not None else None


def scale(k, v):
    return None if v is None else k * v


def width(scene):
    try:
        return int(str(scene).split("x")[0])
    except ValueError:
        return None


def max_scene_width(session):
    scenes = [m.get("scene") for m in session.mems]
    for d in session.drops:
        scenes += [d.row.get("scene"), d.row.get("scene_min")]
    widths = [w for w in map(width, scenes) if w]
    return max(widths) if widths else None


def top_text(d):
    return d.get("top") or "unnamed"


def rule_thermal(d, s):
    th = d.get("thermal")
    if ge(th, T["thermal_level"]):
        return f"thermal {th:g} ({THERMAL_NAMES.get(int(th), 'hot')})"
    if d.get("lowpower") == 1 and le(d.get("game_cores"), scale(T["lowpower_core_ratio"], d.get("game_cores_b"))):
        return f"Low Power Mode, game cores {d['game_cores']:g} of {d['game_cores_b']:g} before"


def rule_memory(d, s):
    rise = diff(d, "comp1_mb", "comp0_mb")
    if ge(rise, T["comp_rise_mb"]):
        pi, gd = d.get("pageins_s"), d.get("gdecomp_s")
        pib, gdb = d.get("pageins_s_b"), d.get("gdecomp_s_b")
        if (ge(d.get("pressure_max"), T["pressure_level"]) or ge(pi, scale(T["pagein_ratio"], None if pib is None else max(pib, 1)))
                or ge(gd, scale(T["gdecomp_ratio"], None if gdb is None else max(gdb, 1)))):
            return f"memory pressure on the game (compressed +{rise:.0f} MB)"
    # The kernel's compressor and swap work has no readable process CPU: it shows as unnamed other load.
    swap, comp = diff(d, "swap1_mb", "swap0_mb"), d.get("sys_comp_s")
    if ge(d.get("pressure_max"), T["pressure_level"]) and (ge(swap, T["sys_swap_mb"]) or ge(comp, T["sys_comp_mb_s"])):
        parts = [f"swap +{swap:.0f} MB" if swap is not None else "", f"compression {comp:.0f} MB/s" if comp is not None else ""]
        return "memory pressure on the Mac (" + ", ".join(p for p in parts if p) + ")"


def rule_background(d, s):
    oc, ob = d.get("other_cores"), d.get("other_cores_b")
    if not (ge(oc, T["bg_cores_min"]) and ob is not None and oc >= T["bg_cores_ratio"] * max(ob, T["bg_cores_floor"])):
        return None
    k = T["bg_drop_ratio"]
    if le(d.get("game_cores"), scale(k, d.get("game_cores_b"))) or le(d.get("thr_pct"), scale(k, d.get("thr_pct_b"))):
        named = sum(float(c) for _, _, c in (x.rpartition(":") for x in (d.get("top") or "").split(",")) if c.replace(".", "", 1).isdigit())
        unnamed = f", {oc - named:.1f} unnamed" if oc - named >= 0.5 else ""
        return f"background load: {top_text(d)} ({oc:g} cores{unnamed}, {ob:g} before)"


def rule_shader(d, s):
    if ge(d.get("make_ms"), scale(T["shader_frac"] * 1000, d.get("dur"))) and (d.get("pso_n") or 0) > 0:
        return f"shader compile ({d['make_ms']:.0f} ms, {d['pso_n']:.0f} shaders)"


def rule_texture(d, s):
    if ge(d.get("up_ms"), scale(T["texture_frac"] * 1000, d.get("dur"))) and (d.get("up_mb") or 0) > 0:
        return f"texture streaming ({d['up_ms']:.0f} ms, {d['up_mb']:.0f} MB)"


def rule_gpu(d, s):
    if not (ge(d.get("gpu_ms"), scale(T["gpu_ratio"], d.get("ft_p50"))) and ge(d.get("gpu_n"), scale(T["gpu_n_frac"], d.get("frames")))):
        return None
    text = "GPU-bound"
    wmin, wmax = width(d.get("scene_min")), max_scene_width(s)
    if wmin and wmax and wmin <= T["lowest_step_width"] * wmax:
        text += f" at the lowest step ({d['scene_min']})"
    return text


def rule_cpu(d, s):
    gpu, p50 = d.get("gpu_ms"), d.get("ft_p50")
    covered = ge(d.get("gpu_n"), scale(T["gpu_n_frac"], d.get("frames")))
    if covered and ge(d.get("thr_pct"), T["cpu_thr_pct"]) and gpu is not None and p50 is not None and gpu < T["cpu_gpu_ratio"] * p50:
        work = f", game frame work {d['work_ms']:g} ms" if d.get("work_ms") is not None else ""
        return f"game-thread CPU-bound ({d.get('thr') or 'unnamed thread'} {d['thr_pct']:g}%{work})"


def rule_stall(d, s):
    if ge(d.get("stall_s"), T["stall_s"]) or (ge(d.get("hitches"), T["hitch_n"]) and d.get("ft_p50") is not None and d["ft_p50"] < T["hitch_ft_p50"]):
        return "stall"


RULES = list(zip(CAUSES, [rule_thermal, rule_memory, rule_background, rule_shader, rule_texture, rule_gpu, rule_cpu, rule_stall]))
# contributors that restate the primary cause's own evidence
SKIP = {"memory pressure": {"comp", "pressure"}, "background load": {"other"}, "shader compile": {"pso"}, "texture streaming": {"up"}}


def contributors(d, s):
    """(id, text) pairs, in the spec's order."""
    out = []
    iv2 = d.get("iv2_frac")
    if ge(iv2, T["iv2_frac"]):
        tk = f", ticks max {d['ticks_max']:g}" if d.get("ticks_max") is not None else ""
        out.append(("iv2", f"game frame controller at interval >= 2 for {iv2 * 100:.0f}% of frames{tk}"))
    swap = diff(d, "swap1_mb", "swap0_mb")
    if ge(swap, T["swap_rise_mb"]):
        out.append(("swap", f"swap +{swap:.0f} MB"))
    pi, pib = d.get("pageins_s"), d.get("pageins_s_b")
    if pi is not None and pib is not None and pi >= T["pagein_note_ratio"] * max(pib, 1) and pi >= T["pagein_min"]:
        out.append(("pagein", f"page-ins {pi:.1f}/s ({pib:.1f}/s before)"))
    if ge(d.get("gdecomp_s"), T["gdecomp_note_mbs"]):
        out.append(("gdecomp", f"decompression {d['gdecomp_s']:.1f} MB/s"))
    comp = diff(d, "comp1_mb", "comp0_mb")
    if ge(comp, T["comp_note_mb"]):
        out.append(("comp", f"compressed memory +{comp:.0f} MB"))
    if ge(d.get("thr_sys"), T["thr_sys_pct"]):
        out.append(("thr_sys", f"busiest thread {d['thr_sys']:.0f}% in kernel"))
    pm = d.get("pressure_max")
    if ge(pm, T["pressure_level"]):
        out.append(("pressure", f"memory pressure level {pm:g} ({PRESSURE_NAMES.get(int(pm), 'high')})"))
    ram = s.row.get("ram_mb")
    if ge(d.get("fp_max_mb"), scale(T["footprint_frac"], ram)):
        out.append(("fp", f"footprint peak {d['fp_max_mb']:.0f} MB of {ram:.0f} MB RAM"))
    oc = d.get("other_cores")
    if ge(oc, T["other_cores_note"]):
        out.append(("other", f"other load {oc:g} cores ({top_text(d)})"))
    if ge(d.get("up_mb"), T["up_mb_note"]):
        out.append(("up", f"texture upload {d['up_mb']:.0f} MB"))
    if ge(d.get("pso_n"), T["pso_note"]):
        out.append(("pso", f"{d['pso_n']:.0f} shaders compiled"))
    if d.get("power") == "battery":
        out.append(("battery", "on battery"))
    if d.get("lowpower") == 1:
        out.append(("lowpower", "Low Power Mode"))
    if ge(d.get("hitches"), T["hitch_note"]):
        out.append(("hitch", f"{d['hitches']:.0f} hitches"))
    af = d.get("active_frac")
    if af is not None and af < T["active_frac_min"]:
        out.append(("active", f"window inactive {(1 - af) * 100:.0f}%"))
    if d.get("thermal") == 1:
        out.append(("thermal1", "thermal fair"))
    return out


def classify(drop, session):
    """(cause, label, contributor texts) of a complete drop. cause is a CAUSES entry or 'unknown'."""
    d = drop.row if isinstance(drop, Drop) else drop
    hits = [(name, text) for name, rule in RULES if (text := rule(d, session))]
    cause, label = hits[0] if hits else ("unknown", "unknown")
    notes = [f"also: {name}" for name, _ in hits[1:]]
    skip = SKIP.get(cause, set())
    notes += [text for key, text in contributors(d, session) if key not in skip]
    shown = {name for name, _ in hits}
    gpu, p50, tp = d.get("gpu_ms"), d.get("ft_p50"), d.get("thr_pct")
    if "GPU-bound" not in shown and ge(gpu, scale(T["gpu_ratio"], p50)):
        notes.append(f"GPU time {gpu:g} ms of {p50:g} ms frames")
    if "game-thread CPU-bound" not in shown and ge(tp, T["cpu_thr_pct"]):
        notes.append(f"busiest thread {tp:g}% busy")
    return cause, label, notes


# ---- output ----
def num(v, nd=0):
    if v is None:
        return "-"
    return f"{v:.{nd}f}".removesuffix(".0") if nd else f"{v:.0f}"


def wall_text(row):
    w = row.get("wall")
    return w[:19].replace("T", " ") if w else "-"


def drop_line(drop, session):
    r = drop.row
    head = f"{wall_text(r)}  t={num(r.get('t'))} s"
    if drop.partial:
        return f"{head}  {PARTIAL_TEXT}  fps {num(r.get('fps_base'), 1)} -> {num(r.get('fps'), 1)} at start", None
    cause, label, notes = classify(drop, session)
    line = (f"{head}  {num(r.get('dur'))} s  fps {num(r.get('fps_base'), 1)} -> {num(r.get('fps_mean'), 1)} (min {num(r.get('fps_min'))})  {label}")
    return (line + "  | " + "; ".join(notes) if notes else line), cause


def select(log, last_session=False, since=None):
    sessions = log.sessions[-1:] if last_session else log.sessions
    drops = []
    for s in sessions:
        for d in s.drops:
            if since is not None:
                t = local_time(d.row.get("wall"))
                if t is None or t < since:
                    continue
            drops.append((d, s))
    return sessions, drops


def mem_table(sessions):
    rows = [[h for _, h in MEM_COLS]]
    for s in sessions:
        for m in s.mems:
            rows.append([wall_text(m) if k == "wall" else m.get(k) if k == "scene" else num(m.get(k), 1 if k == "fps" else 0) for k, _ in MEM_COLS])
    rows = [[c if c is not None else "-" for c in r] for r in rows]
    widths = [max(len(r[i]) for r in rows) for i in range(len(MEM_COLS))]
    return "\n".join("  ".join(c.ljust(w) for c, w in zip(r, widths)).rstrip() for r in rows)


def report(log, last_session=False, since=None, mem=False):
    sessions, drops = select(log, last_session, since)
    lines, counts, partial = [], {}, 0
    for drop, session in drops:
        line, cause = drop_line(drop, session)
        lines.append(line)
        if cause is None:
            partial += 1
        else:
            counts[cause] = counts.get(cause, 0) + 1
    causes = ", ".join(f"{c} {counts.get(c, 0)}" for c in CAUSES + ["unknown"] if counts.get(c) or c == "unknown")
    summary = f"{len(drops)} drops, {partial} partial; {causes}"
    if log.truncated:
        summary += f"; {log.truncated} truncated last line skipped"
    lines.append(summary)
    if mem:
        lines += ["", mem_table(sessions)]
    return "\n".join(lines)


def main(argv=None):
    ap = argparse.ArgumentParser(description="Report the TOTK fps-drop recorder's drops and their likely causes.")
    ap.add_argument("path", nargs="?", default=DEFAULT_PATH)
    ap.add_argument("--last-session", action="store_true", help="only rows after the last session row")
    ap.add_argument("--since", type=parse_since, metavar="YYYY-MM-DD[THH:MM]", help="drops at or after this local time")
    ap.add_argument("--mem", action="store_true", help="also print the memory rows")
    args = ap.parse_args(argv)
    path = Path(args.path).expanduser()
    if not path.is_file():
        print(f"drops_report: no file at {path}", file=sys.stderr)
        return 1
    log = parse(path.read_bytes().decode("utf-8", "replace"))
    print(report(log, args.last_session, args.since, args.mem))
    return 0


if __name__ == "__main__":
    sys.exit(main())
