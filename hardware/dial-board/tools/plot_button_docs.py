#!/usr/bin/env python3
"""Phone-readable pictures of one dial-board button, drawn from the real board.

Reads dial-board.kicad_pcb (no geometry is re-typed) and writes:

  docs/annotated-button.png   button 1 and socket J1, both copper layers
  docs/button-circuit.png     the same button as a plain schematic

KiCad coordinates are Y-down. These figures use Y-up, front view, so
12 o'clock is at the top of the page.
"""

from __future__ import annotations

import shutil
from pathlib import Path

import matplotlib

matplotlib.use("Agg")
import matplotlib.pyplot as plt
from matplotlib.patches import Circle, FancyBboxPatch, PathPatch, Polygon as MplPolygon, Rectangle, FancyArrowPatch
from matplotlib.path import Path as MplPath
import pcbnew
from shapely.geometry import GeometryCollection, MultiPolygon, Polygon, box
from shapely.validation import make_valid

ROOT = Path(__file__).resolve().parents[1]
DOCS = ROOT / "docs"
ART = Path("/opt/cursor/artifacts")
BOARD = ROOT / "dial-board.kicad_pcb"

# Y-up millimetres. Button 1 is the 12-o'clock pocket.
XLIM = (-18.4, 19.4)
YLIM = (9.0, 43.8)

INK = "#1c1917"
PAPER = "#f7f4ee"
BOARD_FILL = "#e7f2e4"
FRONT = "#d01212"       # F.Cu signals
BACK = "#1d4ed8"        # B.Cu signals
GND = "#157a3a"
POUR_F = "#f0a3a3"
POUR_B = "#9ec0f5"
HOLE = "#fffdf8"
NEIGHBOR = "#c4bfb6"
HALO = "#fffdf8"

DPI = 140


def mm(v) -> float:
    return v / 1e6


def xy(pt) -> tuple[float, float]:
    return (mm(pt.x), -mm(pt.y))


def chain_pts(chain) -> list[tuple[float, float]]:
    return [(chain.CPoint(i).x / 1e6, -chain.CPoint(i).y / 1e6) for i in range(chain.PointCount())]


def as_polygons(geom):
    if geom.is_empty:
        return []
    if isinstance(geom, Polygon):
        return [geom]
    if isinstance(geom, MultiPolygon):
        return list(geom.geoms)
    if isinstance(geom, GeometryCollection):
        out = []
        for g in geom.geoms:
            out.extend(as_polygons(g))
        return out
    return []


def path_from_poly(poly: Polygon) -> MplPath:
    verts = []
    codes = []

    def add(coords):
        pts = list(coords)
        if not pts:
            return
        if pts[0] != pts[-1]:
            pts.append(pts[0])
        for i, p in enumerate(pts):
            verts.append(p)
            codes.append(MplPath.MOVETO if i == 0 else MplPath.LINETO)

    add(poly.exterior.coords)
    for hole in poly.interiors:
        add(hole.coords)
    return MplPath(verts, codes)


def zone_polys(zone, window: Polygon) -> list[Polygon]:
    filled = zone.GetFilledPolysList(zone.GetLayer())
    out = []
    for i in range(filled.OutlineCount()):
        shell = chain_pts(filled.Outline(i))
        if len(shell) < 3:
            continue
        holes = [chain_pts(filled.Hole(i, h)) for h in range(filled.HoleCount(i))]
        holes = [h for h in holes if len(h) >= 3]
        geom = make_valid(Polygon(shell, holes)).intersection(window)
        out.extend(as_polygons(geom))
    return out


def load():
    board = pcbnew.LoadBoard(str(BOARD))
    window = box(XLIM[0] - 4, YLIM[0] - 4, XLIM[1] + 4, YLIM[1] + 6)

    outline = None
    pours = {"F.Cu": [], "B.Cu": []}
    for zone in board.Zones():
        if zone.GetIsRuleArea():
            continue
        if zone.GetNetname() != "GND" or not zone.IsFilled():
            continue
        name = board.GetLayerName(zone.GetLayer())
        if outline is None:
            shell = chain_pts(zone.Outline().Outline(0))
            holes = [
                chain_pts(zone.Outline().Hole(0, h))
                for h in range(zone.Outline().HoleCount(0))
            ]
            outline = make_valid(Polygon(shell, holes))
        pours[name] = zone_polys(zone, window)

    tracks = []
    vias = []
    for item in board.GetTracks():
        if isinstance(item, pcbnew.PCB_VIA):
            vias.append({
                "net": item.GetNetname(),
                "xy": xy(item.GetPosition()),
                "d": mm(item.GetWidth()),
                "drill": mm(item.GetDrill()),
            })
            continue
        a, b = xy(item.GetStart()), xy(item.GetEnd())
        tracks.append({
            "net": item.GetNetname(),
            "layer": item.GetLayerName(),
            "a": a,
            "b": b,
            "w": mm(item.GetWidth()),
        })

    footprints = {}
    for fp in board.GetFootprints():
        ref = fp.GetReference()
        pads = []
        for pad in fp.Pads():
            size = pad.GetSize()
            pads.append({
                "num": pad.GetNumber(),
                "net": pad.GetNetname(),
                "xy": xy(pad.GetPosition()),
                "sx": mm(size.x),
                "sy": mm(size.y),
                "drill": mm(pad.GetDrillSize().x),
                "rot": pad.GetOrientation().AsDegrees(),
                "npth": pad.GetAttribute() == pcbnew.PAD_ATTRIB_NPTH,
            })
        footprints[ref] = {
            "xy": xy(fp.GetPosition()),
            "rot": fp.GetOrientation().AsDegrees(),
            "value": fp.GetValue(),
            "pads": pads,
        }
    return {"outline": outline, "pours": pours, "tracks": tracks, "vias": vias, "fp": footprints}


def style_axes(ax):
    ax.set_xlim(*XLIM)
    ax.set_ylim(*YLIM)
    ax.set_aspect("equal")
    ax.set_axis_off()
    ax.set_facecolor(PAPER)


def add_poly(ax, poly: Polygon, **kw):
    ax.add_patch(PathPatch(path_from_poly(poly), **kw))


def rotated_rect(cx, cy, sx, sy, deg):
    import math
    a = math.radians(deg)
    c, s = math.cos(a), math.sin(a)
    hx, hy = sx / 2, sy / 2
    pts = []
    for lx, ly in ((-hx, -hy), (hx, -hy), (hx, hy), (-hx, hy)):
        pts.append((cx + lx * c - ly * s, cy + lx * s + ly * c))
    return pts


def draw_tracks(ax, tracks, nets, color, lw_mm, z=4, alpha=1.0):
    """Stroke a net along its real centreline. lw_mm is the drawn width."""
    # Convert mm of width to points using the axes scale after a draw.
    fig = ax.figure
    fig.canvas.draw()
    bbox = ax.get_window_extent()
    data_h = abs(ax.get_ylim()[1] - ax.get_ylim()[0])
    px_per_mm = bbox.height / data_h
    lw = lw_mm * px_per_mm * 72 / fig.dpi
    for seg in tracks:
        if seg["net"] not in nets:
            continue
        if seg["layer"] == "F.Cu" and color == BACK:
            continue
        if seg["layer"] == "B.Cu" and color == FRONT:
            continue
        (x1, y1), (x2, y2) = seg["a"], seg["b"]
        ax.plot([x1, x2], [y1, y2], color=color, lw=lw, solid_capstyle="round",
                solid_joinstyle="round", zorder=z, alpha=alpha)


def draw_pad(ax, pad, color):
    x, y = pad["xy"]
    if pad["drill"] > 0 and abs(pad["sx"] - pad["sy"]) < 0.05:
        r = pad["sx"] / 2
        if pad["npth"] or not pad["net"]:
            ax.add_patch(Circle((x, y), r, facecolor=HOLE, edgecolor=INK, lw=1.1, zorder=6))
            return
        ax.add_patch(Circle((x, y), r, facecolor=color, edgecolor="none", zorder=6))
        ax.add_patch(Circle((x, y), pad["drill"] / 2, facecolor=HOLE, edgecolor="none", zorder=7))
        return
    pts = rotated_rect(x, y, pad["sx"], pad["sy"], pad["rot"])
    ax.add_patch(MplPolygon(pts, closed=True, facecolor=color, edgecolor="none", zorder=6))


def net_color(net: str) -> str:
    if net in ("BTN1", "A1"):
        return BACK if net == "BTN1" else FRONT
    if net.startswith("LED") and net != "LED1":
        return NEIGHBOR
    if net == "LED1" or net == "A1":
        return FRONT
    if net == "GND":
        return GND
    if net.startswith("BTN") or net.startswith("A"):
        return NEIGHBOR
    return "#6b7280"


def badge(ax, x, y, n, color):
    ax.add_patch(Circle((x, y), 1.75, facecolor=color, edgecolor="white", lw=2.0, zorder=12))
    ax.text(x, y, str(n), ha="center", va="center", color="white", fontsize=22,
            fontweight="bold", zorder=13, fontfamily="DejaVu Sans")


def arrow(ax, start, end, color):
    ax.add_patch(FancyArrowPatch(
        start, end, arrowstyle="-|>", color=color, lw=1.7,
        mutation_scale=14, shrinkA=7, shrinkB=3, zorder=11,
        capstyle="round",
    ))


# Phone CSS pixels ≈ (font pt) / 72 * 390 / figure_width_inches.
# At 8.8 in wide, 26 pt body text is about 16 px on a phone. Do not go smaller.
FIG_W = 8.8


def draw_annotated(data, path: Path):
    import textwrap

    rows = [
        (BACK, "1", "BTN1 legs, the lower pair. Shorted together inside the switch, and tied by the blue trace. A press joins them to the upper pair, so GPIO4 reads LOW."),
        (BACK, "2", "Blue trace on the back, from those legs to J1 pin 4. Jumper pin 4 to ESP32 GPIO4."),
        (GND, "3", "GND legs, the upper pair. Shorted inside the switch. Both drop straight into the ground pour. No ground trace."),
        (FRONT, "4", "R1 is 100 ohm. The left pad comes from GPIO10. The right pad, nearer the switch, goes to the LED + hole."),
        (FRONT, "5", "LED + is the top hole, toward the rim, marked + on both sides. Meter the LED and fit that leg here."),
        (FRONT, "6", "Red trace is LED1 on the front. From J1 pin 3 (GPIO10), around the outside of the switch, into R1."),
        (GND, "7", "LED − is the bottom hole, toward the centre. The cathode drops into the same ground pour as the switch GND legs."),
        (GND, "8", "Rings are vias. Green ones stitch the front pour to the back pour. The blue one joins C1 to the button trace."),
        (INK, "9", "Peg holes, on the LED centre line, drilled 2.0 mm. The plastic pegs are about 1.5 mm and sit just inboard of the LED legs."),
        (INK, "10", "MH1, the nearest mounting hole, 2.7 mm, for an M2.5 screw. The dashed circle keeps copper out."),
        ("#78716c", "11", "C1 is the empty part beside the lower BTN leg. Do not solder it. The pull-up is already inside the ESP32."),
        (GND, "12", "From inside the phone, J1 pin 1 is the counter-clockwise end: button 2, LED 2, LED 1, button 1. No ground pin. Ground is the separate J6 socket."),
    ]
    wrapped = []
    for color, num, sentence in rows:
        lines = textwrap.wrap(sentence, width=40)
        height = 0.22 + len(lines) * 0.46
        wrapped.append((color, num, lines, height))
    title_h = 2.55
    plot_h = 8.15
    key_h = sum(h for *_, h in wrapped) + 0.15
    fig_h = title_h + plot_h + key_h + 0.28
    fig = plt.figure(figsize=(FIG_W, fig_h), dpi=DPI, facecolor=PAPER)

    fig.text(0.055, 1 - 0.22 / fig_h, "Button 1, from the front", fontsize=32,
             fontweight="bold", color=INK, fontfamily="DejaVu Sans", va="top")
    fig.text(
        0.055, 1 - 0.88 / fig_h,
        "Red lines are the front. Blue lines are the back.\n"
        "Pink wash is ground on the front, blue wash on the\n"
        "back. Where both cover the board, the wash is purple.\n"
        "Traces are drawn heavier than the real 0.25 mm.",
        fontsize=20, color="#44403c", fontfamily="DejaVu Sans", va="top", linespacing=1.35,
    )

    ax = fig.add_axes([0.02, (key_h + 0.18) / fig_h, 0.96, plot_h / fig_h])
    style_axes(ax)

    outline = data["outline"]
    add_poly(ax, outline, facecolor=BOARD_FILL, edgecolor=INK, lw=1.3, zorder=1)
    for poly in data["pours"]["B.Cu"]:
        add_poly(ax, poly, facecolor=POUR_B, edgecolor="none", alpha=0.55, zorder=2)
    for poly in data["pours"]["F.Cu"]:
        add_poly(ax, poly, facecolor=POUR_F, edgecolor="none", alpha=0.42, zorder=3)

    # Neighbour copper, so the button-2 trace beside the cathode is not a surprise.
    neighbor_nets = {"BTN2", "LED2", "A2", "BTN10", "LED10", "A10"}
    draw_tracks(ax, data["tracks"], neighbor_nets, NEIGHBOR, 0.35, z=4, alpha=0.95)

    draw_tracks(ax, data["tracks"], {"BTN1"}, HALO, 1.15, z=4)
    draw_tracks(ax, data["tracks"], {"LED1", "A1"}, HALO, 1.15, z=4)
    draw_tracks(ax, data["tracks"], {"BTN1"}, BACK, 0.62, z=5)
    draw_tracks(ax, data["tracks"], {"LED1", "A1"}, FRONT, 0.62, z=5)

    # Internal short of the GND pair (no copper trace; the part itself joins them).
    gnd = [p for p in data["fp"]["SW1"]["pads"] if p["net"] == "GND" and p["num"] == "2"]
    if len(gnd) == 2:
        (x1, y1), (x2, y2) = gnd[0]["xy"], gnd[1]["xy"]
        ax.plot([x1, x2], [y1, y2], color=GND, lw=1.3, ls=(0, (3, 2)), zorder=5)

    fp = data["fp"]
    for ref, color_of in (
        ("SW1", None),
        ("R1", None),
        ("C1", None),
        ("J1", None),
        ("MH1", None),
    ):
        for pad in fp[ref]["pads"]:
            if pad["npth"] or not pad["net"]:
                draw_pad(ax, pad, HOLE)
            elif ref == "C1":
                draw_pad(ax, pad, "#d6d3d1")
            else:
                draw_pad(ax, pad, net_color(pad["net"]))

    # Switch body, open so the pads stay visible. 12 mm square, 12 o'clock up.
    sx, sy = fp["SW1"]["xy"]
    ax.add_patch(Rectangle((sx - 6, sy - 6), 12, 12, fill=False, ec=INK, lw=1.15,
                           zorder=8, joinstyle="round"))

    # Mounting-hole keepout, 5 mm across.
    mx, my = fp["MH1"]["xy"]
    ax.add_patch(Circle((mx, my), 2.5, fill=False, ec=INK, lw=0.9, ls=(0, (2.2, 1.6)), zorder=8))

    # Vias in view.
    for via in data["vias"]:
        x, y = via["xy"]
        if not (XLIM[0] < x < XLIM[1] and YLIM[0] < y < YLIM[1]):
            continue
        color = GND if via["net"] == "GND" else net_color(via["net"])
        ax.add_patch(Circle((x, y), via["d"] / 2, facecolor=color, edgecolor="white",
                            lw=0.6, zorder=8))
        ax.add_patch(Circle((x, y), via["drill"] / 2, facecolor=HOLE, edgecolor="none", zorder=9))

    # TOP tick at the rim, matching the board silk.
    ax.annotate(
        "", xy=(0, 37.85), xytext=(0, 37.15),
        arrowprops=dict(arrowstyle="-|>", color=INK, lw=1.2, mutation_scale=10),
        zorder=9,
    )
    ax.plot([-0.5, 0, 0.5], [37.50, 37.85, 37.50], color=INK, lw=1.0, zorder=9)

    # Plus beside the outer LED hole. The silk on the board is on the trace
    # side of that hole; this copy sits clear of the trace so it stays readable.
    ax.add_patch(Circle((1.85, 34.55), 0.72, facecolor="white", edgecolor="none", zorder=10))
    ax.text(1.85, 34.55, "+", ha="center", va="center", fontsize=18, color=FRONT,
            fontweight="bold", zorder=11, fontfamily="DejaVu Sans")

    # Numbered arrows. The words are in the key, at phone size.
    # Button 1, front view, 12 o'clock up: LED + is the top hole, LED − the
    # bottom hole, pegs on that vertical line, GND the upper pair, BTN the lower.
    marks = [
        (1, BACK, (14.2, 23.6), (6.25, 26.50)),
        (2, BACK, (-12.2, 13.4), (1.75, 17.52)),
        (3, GND, (15.0, 30.2), (6.25, 31.50)),
        (4, FRONT, (-15.2, 26.4), (-9.91, 28.20)),
        (5, FRONT, (-13.6, 41.4), (0.00, 35.25)),
        (6, FRONT, (14.4, 40.6), (3.60, 36.70)),
        (7, GND, (-14.6, 20.6), (0.00, 22.75)),
        (8, GND, (-15.4, 16.2), (-8.22, 25.30)),
        (9, INK, (-5.8, 41.2), (0.00, 33.10)),
        (10, INK, (16.6, 36.2), (11.00, 33.86)),
        (11, "#78716c", (15.2, 19.6), (7.60, 22.20)),
        (12, GND, (16.2, 13.2), (8.88, 15.20)),
    ]
    for num, color, start, end in marks:
        badge(ax, *start, num, color)
        arrow(ax, start, end, color)
    # Second peg, same callout.
    arrow(ax, (-5.8, 41.2), (0.00, 24.90), INK)

    # Empty C1, so the arrow has a part to land on.
    ax.add_patch(Rectangle((5.85, 21.15), 3.5, 2.1, fill=False, ec="#78716c",
                           lw=1.1, ls=(0, (2, 1.4)), zorder=8))

    ax.plot([1.2, 11.2], [10.15, 10.15], color=INK, lw=1.6, solid_capstyle="butt", zorder=9)
    ax.plot([1.2, 1.2], [9.85, 10.45], color=INK, lw=1.6, zorder=9)
    ax.plot([11.2, 11.2], [9.85, 10.45], color=INK, lw=1.6, zorder=9)
    ax.text(6.2, 10.5, "10 mm", ha="center", va="bottom", fontsize=14, color=INK,
            fontfamily="DejaVu Sans")

    # Key. Data units are inches, so the type stays at phone size.
    key = fig.add_axes([0.0, 0.08 / fig_h, 1.0, key_h / fig_h])
    key.set_xlim(0, FIG_W)
    key.set_ylim(0, key_h)
    key.set_axis_off()
    key.set_facecolor(PAPER)
    y = key_h - 0.08
    for color, num, lines, height in wrapped:
        y -= height
        key.add_patch(Circle((0.48, y + height - 0.38), 0.30, facecolor=color, edgecolor="none"))
        key.text(0.48, y + height - 0.38, num, ha="center", va="center", color="white",
                 fontsize=20, fontweight="bold", fontfamily="DejaVu Sans")
        key.text(0.95, y + height - 0.22, "\n".join(lines), ha="left", va="top",
                 color=INK, fontsize=26, fontfamily="DejaVu Sans", linespacing=1.28)

    fig.savefig(path, dpi=DPI, facecolor=PAPER)
    plt.close(fig)


def draw_schematic(path: Path):
    # Coordinates are inches. 26 pt text is about 16 px once a phone fits
    # this page to its screen width.
    W, H = FIG_W, 13.6
    fig = plt.figure(figsize=(W, H), dpi=DPI, facecolor=PAPER)
    ax = fig.add_axes([0, 0, 1, 1])
    ax.set_xlim(0, W)
    ax.set_ylim(0, H)
    ax.set_axis_off()
    ax.set_facecolor(PAPER)

    def wire(x1, x2, y, color, lw=3.2):
        ax.plot([x1, x2], [y, y], color=color, lw=lw, solid_capstyle="round", zorder=2)

    def ground(x, y, color):
        ax.plot([x, x], [y, y - 0.28], color=color, lw=3.0, solid_capstyle="round", zorder=3)
        ax.plot([x - 0.28, x + 0.28], [y - 0.28, y - 0.28], color=color, lw=3.0, zorder=3)
        ax.plot([x - 0.18, x + 0.18], [y - 0.40, y - 0.40], color=color, lw=3.0, zorder=3)
        ax.plot([x - 0.08, x + 0.08], [y - 0.52, y - 0.52], color=color, lw=3.0, zorder=3)
        ax.text(x, y - 0.78, "GND", ha="center", va="top", fontsize=18, fontweight="bold",
                color=color, fontfamily="DejaVu Sans")

    def gpio_box(x, y, label, color, face):
        ax.add_patch(FancyBboxPatch(
            (x, y - 0.42), 1.85, 0.84,
            boxstyle="round,pad=0.02,rounding_size=0.12",
            facecolor=face, edgecolor=color, lw=2.4,
        ))
        ax.text(x + 0.92, y + 0.08, label, ha="center", va="center", fontsize=18,
                fontweight="bold", color=color, fontfamily="DejaVu Sans")
        ax.text(x + 0.92, y - 0.24, "ESP32", ha="center", va="center", fontsize=13,
                color="#57534e", fontfamily="DejaVu Sans")

    def note(y, color, sentence):
        ax.add_patch(Rectangle((0.38, y - 0.16), 0.12, 0.36, facecolor=color, edgecolor="none"))
        ax.text(0.68, y, sentence, ha="left", va="center", fontsize=21, color=INK,
                fontfamily="DejaVu Sans")

    ax.text(0.40, H - 0.28, "One button, two circuits", fontsize=32, fontweight="bold",
            color=INK, fontfamily="DejaVu Sans", va="top")
    ax.text(0.40, H - 1.05, "Button 1. The other nine are the same circuit,\nwith their own GPIO pins.",
            fontsize=20, color="#44403c", fontfamily="DejaVu Sans", va="top", linespacing=1.35)

    ax.text(0.40, 10.55, "The button", fontsize=26, fontweight="bold", color=BACK,
            fontfamily="DejaVu Sans", va="center")
    yb = 9.35
    gpio_box(0.40, yb, "GPIO4", BACK, "#eff6ff")
    wire(2.25, 3.15, yb, BACK)
    ax.add_patch(Circle((3.28, yb), 0.09, facecolor=BACK, edgecolor="none", zorder=4))
    ax.add_patch(Circle((4.55, yb), 0.09, facecolor=BACK, edgecolor="none", zorder=4))
    ax.plot([3.28, 4.35], [yb, yb + 0.62], color=BACK, lw=3.2, solid_capstyle="round", zorder=3)
    ax.text(3.95, yb + 0.78, "switch", ha="center", va="bottom", fontsize=16,
            color=BACK, fontfamily="DejaVu Sans")
    ax.text(3.95, yb - 0.28, "open until pressed", ha="center", va="top", fontsize=14,
            color="#57534e", fontfamily="DejaVu Sans")
    wire(4.64, 6.15, yb, BACK)
    ground(6.35, yb, GND)

    note(7.85, BACK, "GPIO4 — internal pull-up in ESP32, press = LOW.")
    note(7.25, BACK, "Switch — closes while pressed, so GPIO4 reads LOW.")
    note(6.65, GND, "GND — the ground pour the switch legs sit in.")

    ax.plot([0.40, 8.40], [6.15, 6.15], color="#e7e5e4", lw=1.4)
    ax.text(0.40, 5.55, "The light", fontsize=26, fontweight="bold", color=FRONT,
            fontfamily="DejaVu Sans", va="center")

    yl = 4.25
    gpio_box(0.40, yl, "GPIO10", FRONT, "#fef2f2")
    wire(2.25, 2.70, yl, FRONT)
    ax.add_patch(FancyBboxPatch(
        (2.70, yl - 0.32), 1.70, 0.64,
        boxstyle="round,pad=0.02,rounding_size=0.06",
        facecolor="#fff", edgecolor=FRONT, lw=2.4, zorder=3,
    ))
    ax.text(3.55, yl + 0.02, "100 Ω", ha="center", va="center", fontsize=18,
            fontweight="bold", color=FRONT, fontfamily="DejaVu Sans", zorder=4)
    ax.text(3.55, yl - 0.52, "R1", ha="center", va="top", fontsize=14,
            color="#57534e", fontfamily="DejaVu Sans")
    wire(4.40, 5.05, yl, FRONT)
    tri = [(5.05, yl + 0.38), (5.05, yl - 0.38), (5.85, yl)]
    ax.add_patch(MplPolygon(tri, closed=True, facecolor="#fff", edgecolor=FRONT, lw=2.4, zorder=3))
    ax.plot([5.95, 5.95], [yl - 0.42, yl + 0.42], color=FRONT, lw=2.6, zorder=3)
    ax.annotate("", xy=(5.85, yl + 0.78), xytext=(5.45, yl + 0.48),
                arrowprops=dict(arrowstyle="-|>", color=FRONT, lw=1.6, mutation_scale=12))
    ax.annotate("", xy=(6.20, yl + 0.78), xytext=(5.80, yl + 0.48),
                arrowprops=dict(arrowstyle="-|>", color=FRONT, lw=1.6, mutation_scale=12))
    ax.text(4.85, yl + 0.42, "+", ha="right", va="bottom", fontsize=16, color=FRONT,
            fontweight="bold", fontfamily="DejaVu Sans")
    ax.text(6.10, yl + 0.42, "−", ha="left", va="bottom", fontsize=16, color=GND,
            fontweight="bold", fontfamily="DejaVu Sans")
    ax.text(5.45, yl - 0.58, "LED, white", ha="center", va="top", fontsize=14,
            color="#57534e", fontfamily="DejaVu Sans")
    wire(6.05, 7.15, yl, GND)
    ground(7.35, yl, GND)

    note(2.55, FRONT, "GPIO10 — drives high to turn the white LED on.")
    note(1.95, FRONT, "100 ohm — keeps the white LED safe at 3.3 V.")
    note(1.35, FRONT, "LED — white. Current goes in at +, out at −.")
    note(0.75, GND, "GND — same pour. The LED cathode returns here.")
    ax.text(0.40, 0.22, "J1 pin 4 to GPIO4,   pin 3 to GPIO10.   Ground is J6, not a J1 pin.",
            ha="left", va="center", fontsize=18, color=INK, fontfamily="DejaVu Sans")

    fig.savefig(path, dpi=DPI, facecolor=PAPER)
    plt.close(fig)


def main():
    DOCS.mkdir(parents=True, exist_ok=True)
    ART.mkdir(parents=True, exist_ok=True)
    data = load()
    ann = DOCS / "annotated-button.png"
    sch = DOCS / "button-circuit.png"
    draw_annotated(data, ann)
    draw_schematic(sch)
    for src in (ann, sch):
        shutil.copy(src, ART / src.name)
        print(src, src.stat().st_size)


if __name__ == "__main__":
    main()
