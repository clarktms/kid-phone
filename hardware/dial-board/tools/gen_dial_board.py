#!/usr/bin/env python3
"""Generate the kid-phone 10-button dial board (KiCad 8).

Geometry is millimetres, Y up, origin at the dial centre. KiCad's board Y
grows toward the bottom of a front-view plot, so coordinates are mirrored
on the way into pcbnew (see to_k) and footprint-local Y is mirrored with
them. Footprint rotation stays equal to the math angle.

The connectors are five JST-XH 4-pin vertical sockets (B4B-XH-A), one
per pair of neighbouring buttons, plus one JST-XH 2-pin (B2B-XH-A) for
the shared ground. They stand on the bottom of the board, inside the
phone. Looking at that side with 12 o'clock still up, pin 1 is the
counter-clockwise end and the order is button, LED, LED, button. Both
pins of the 2-pin are GND. The latch faces the centre hole. A side-entry
S4B-XH-A would push its shroud about 9 mm further into the centre hole,
so the vertical part is the one that fits. GND is a pour on both layers.
"""

from __future__ import annotations

import csv
import heapq
import math
import os
import shutil
import subprocess
import uuid
from pathlib import Path

import numpy as np
import pcbnew
from shapely.geometry import Point, box, Polygon, LineString
from shapely.ops import unary_union, triangulate
from shapely import contains_xy

ROOT = Path(__file__).resolve().parents[1]
ART = Path("/opt/cursor/artifacts")

# --- board geometry ---------------------------------------------------------

R_OUT = 38.2          # 0.3 mm inside the DXF R38.5 wall
R_IN = 20.3           # 0.3 mm outside the DXF R20 hole
BTN_R = 29.0
PEG_OUT = 4.1         # local +X, on the LED axis, lands on r = 33.1
PEG_IN = -4.1         # local -X, on the LED axis, lands on r = 24.9
# Dial sketch origin. Board (0, 0) is DXF (DXF_OX, DXF_OY).
DXF_OX, DXF_OY = 7.5, 20.0

# Clockwise from the top, matching the 3D-printed dial face.
# Face order is counter-clockwise: 2 at 12 o'clock, then 1, 0, 9, ...
# Button 10 is also silkscreened "0".
BUTTONS = [
    (2, 90.0),
    (1, 54.0),
    (10, 18.0),
    (9, -18.0),
    (8, -54.0),
    (7, -90.0),
    (6, -126.0),
    (5, -162.0),
    (4, 162.0),
    (3, 126.0),
]

# Firmware preset Clark types on the setup page. Factory firmware is still
# the 4-button default (GPIO 4-7 / lights 15-18) until that page is saved.
BTN_GPIO = {1: 4, 2: 5, 3: 6, 4: 7, 5: 15, 6: 16, 7: 17, 8: 18, 9: 8, 10: 9}
LED_GPIO = {1: 10, 2: 11, 3: 12, 4: 13, 5: 14, 6: 38, 7: 39, 8: 40, 9: 41, 10: 42}

# One JST-XH 4-pin per neighbouring pair, in the gap between them, on the
# back of the board. Looking at the back (12 o'clock up), pin 1 is the
# counter-clockwise end: button, LED, LED, button. That end is the
# clockwise end in front-view math, because the back view is mirrored.
# J6 (2-pin, both pins GND) shares the J2 tab, on its front-view clockwise side.
PAIRS = (
    (2, 1, 72.0, "J1"),
    (10, 9, 0.0, "J2"),
    (8, 7, -72.0, "J3"),
    (6, 5, -144.0, "J4"),
    (4, 3, 144.0, "J5"),
)
PIN_R = 17.20         # pin-row radius. The latch side of the housing points inward;
                      # this keeps that silk inside the tab, not in the hole.
PITCH = 2.50
# Tangent offsets from a centred 4-pin, front-view CCW positive.
# Pin 1 is the back-view CCW end, which is -3.75 here.
SOCK4_OFF = (3.75, 1.25, -1.25, -3.75)
# J2 slides CCW, J6 sits CW, so the two courtyards share one tab.
J2_SHIFT = 4.45
J6_SHIFT = -6.95
SOCK2_OFF = (1.25, -1.25)
JST_LIB = "/usr/share/kicad/footprints/Connector_JST.pretty"
FP_4 = "JST_XH_B4B-XH-A_1x04_P2.50mm_Vertical"
FP_2 = "JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical"
TAB_INNER = 13.3      # unchanged: tabs still end 7.0 mm into the 20.3 mm hole
TAB_OUTER = 22.8
TAB_HALF = 7.2        # tangent half-width of a normal tab
J2_TAB_HALF = 11.55   # J2 tab, wide enough for J2 and J6
J2_WIDE_R = 20.45     # wide only while still clear of the switch bodies
LANE_R = 21.55        # signal lane, inside every switch pad

TW = 0.25             # JLC 0.20 mm min; 0.25 leaves margin
CLR = 0.20            # JLC 0.20 mm copper-to-copper
EDGE = 0.50           # copper-to-board-edge (Clark's floor)
HOLE_CU = 0.25        # copper-to-NPTH-hole
# Fitted value. Clark metered the SZBUHNA LEDs as white (faint on diode test).
# 100 ohm at 3.3 V is the default. 220 ohm is the alternate for red or green.
RES_OHM = 100
VIA_D = 0.60
VIA_DRILL = 0.30
VIA_R = VIA_D / 2
SW_PAD_D = 1.90       # four switch legs
SW_DRILL = 1.10
# LED legs share the peg axis. Centre distance to the 2.0 mm peg is 2.15 mm,
# so a 1.90 mm pad would clear the hole by only 0.20 mm. 1.80 mm leaves the
# 0.25 mm copper-to-hole floor. Drill stays 1.10 mm (0.35 mm annular ring).
LED_PAD_D = 1.80
PEG_D = 2.00          # real peg is ~1.5 mm; hole stays 2.0 so it cannot swell shut

R_PAD_X = 0.9125      # KiCad R_0805
R_PAD_SZ = (1.025, 1.40)
C_PAD_X = 0.95        # KiCad C_0805
C_PAD_SZ = (1.00, 1.45)

# Buttons next to the tongue are routed on the front copper only. The rest
# ride a back-copper arc. Filled in once lane count is known.
DIRECT_CCW = {10}
DIRECT_CW = {9}

# M2.5 clearance (M2 still passes). 5 mm keepout is the screw-head area.
# Buttons are every 36°, so a hole in every gap would be 36° apart and the
# screw head would land on a switch. Every other gap is 72° and misses the
# buttons. Five of those, including math 0° (3 o'clock, between buttons 10
# and 9), go all the way around. The sockets sit on the inner tabs, not
# out here.
MOUNT_R = 35.60
MOUNT_D = 2.70
MOUNT_KEEP = 2.50
MOUNT_SILK_R = 2.05
# Math degrees, 0 at 3 o'clock, counter-clockwise. MH1–MH4 are the original
# four; MH5 is the 3 o'clock hole.
MOUNT_ANGLES = (72.0, 144.0, 216.0, 288.0, 0.0)

# ESP32-S3 pins that must not be in the wiring table.
GPIO_STRAPPING = {0, 3, 45, 46}
GPIO_USB = {19, 20}
GPIO_PSRAM_N16R8 = {35, 36, 37}
GPIO_PSRAM_ALSO = {33, 34}  # other octal data lines; not used, reported only

SHEET_UUID = "3c8a1e2e-7b4a-4d5e-9f10-2b6c8d0e1f23"


def iu(mm: float) -> int:
    return int(round(mm * 1_000_000))


def to_k(x: float, y: float) -> tuple[float, float]:
    """Math (Y up) -> KiCad board coordinates (Y down on a front plot)."""
    return (x, -y)


def v2(x: float, y: float):
    return pcbnew.VECTOR2I(iu(x), iu(y))


def rad(deg: float) -> float:
    return math.radians(deg)


def world(angle: float, lx: float, ly: float, radius: float = BTN_R):
    """Footprint-local point to math world. +X is outward, +Y is CCW."""
    a = rad(angle)
    c, s = math.cos(a), math.sin(a)
    bx, by = radius * c, radius * s
    return (bx + lx * c - ly * s, by + lx * s + ly * c)


def pin_world(gap: float, off: float, radius: float = PIN_R) -> tuple[float, float]:
    """Socket pin. `off` is tangent, CCW positive, from the gap centre."""
    c, s = math.cos(rad(gap)), math.sin(rad(gap))
    return (radius * c + off * (-s), radius * s + off * c)


def _pin_row(ref, num, label, net, off, gap, buttons, sx, sy, drill) -> dict:
    x, y = pin_world(gap, off)
    # Outward of the housing, on the gap side of this pin, for the silk name.
    radius = math.hypot(x, y)
    ux, uy = x / radius, y / radius
    return {
        "ref": ref, "pin": int(num), "num": str(num), "label": label,
        "net": net, "off": off, "gap": gap, "buttons": buttons,
        "x": x, "y": y,
        # On the back, footprint +X runs toward front-view CCW (back-view CW
        # is the other way; pin 1 is the back-view CCW end). The pad's long
        # axis (sy) is radial. `r` is the circumradius for the trace checker.
        "orient": gap + 90.0,
        "r": math.hypot(sx, sy) / 2,
        "sx": sx, "sy": sy, "drill": drill,
        "label_x": x + 4.8 * ux,
        "label_y": y + 4.8 * uy,
        "label_ang": gap,
    }


def header_pin_table() -> list[dict]:
    """Five 4-pin sockets plus J6. Pin 1 is the CCW end as seen from the back."""
    rows = []
    for a, b, gap, ref in PAIRS:
        shift = J2_SHIFT if ref == "J2" else 0.0
        # b is clockwise of a on the face, so b is counter-clockwise on the back.
        spec = (
            ("1", "B%d" % b, "BTN%d" % b, shift + SOCK4_OFF[3]),
            ("2", "L%d" % b, "LED%d" % b, shift + SOCK4_OFF[2]),
            ("3", "L%d" % a, "LED%d" % a, shift + SOCK4_OFF[1]),
            ("4", "B%d" % a, "BTN%d" % a, shift + SOCK4_OFF[0]),
        )
        for num, label, net, off in spec:
            rows.append(_pin_row(ref, num, label, net, off, gap, (a, b), 1.70, 1.95, 0.95))
    for i, off in enumerate((SOCK2_OFF[1], SOCK2_OFF[0])):
        rows.append(_pin_row(
            "J6", i + 1, "GND", "GND", J6_SHIFT + off, 0.0, (0, 0),
            1.70, 2.00, 1.00,
        ))
    return rows


def net_name(kind: str, n: int) -> str:
    return ("BTN%d" % n) if kind == "B" else ("LED%d" % n)


# --- outline ----------------------------------------------------------------

def _tab_polygon(gap: float, half: float) -> Polygon:
    c, s = math.cos(rad(gap)), math.sin(rad(gap))
    pts = []
    for rr, tt in (
        (TAB_INNER, -half), (TAB_INNER, half),
        (TAB_OUTER, half), (TAB_OUTER, -half),
    ):
        pts.append((rr * c + tt * (-s), rr * s + tt * c))
    return Polygon(pts)


def _j2_tab() -> Polygon:
    """J2's tab is wider inside the hole so J6 can sit beside J2.

    The inner edge stays at TAB_INNER, so the tab does not reach any
    further into the centre hole. The wide part stops before the switch
    bodies; the outer neck is the original width.
    """
    # Gap is 0°, so x is radius and y is the CCW tangent.
    h, n, inner, wide, outer = J2_TAB_HALF, TAB_HALF, TAB_INNER, J2_WIDE_R, TAB_OUTER
    return Polygon([
        (inner, -h), (wide, -h), (wide, -n), (outer, -n),
        (outer, n), (wide, n), (wide, h), (inner, h),
    ])


def make_board_poly() -> Polygon:
    outer = Point(0, 0).buffer(R_OUT, resolution=128)
    inner = Point(0, 0).buffer(R_IN, resolution=128)
    tabs = []
    for _a, _b, gap, ref in PAIRS:
        tabs.append(_j2_tab() if ref == "J2" else _tab_polygon(gap, TAB_HALF))
    poly = unary_union([outer.difference(inner), *tabs]).buffer(0)
    if poly.geom_type != "Polygon":
        poly = max(poly.geoms, key=lambda g: g.area)
    if len(poly.interiors) != 1:
        raise SystemExit(f"board outline has {len(poly.interiors)} holes, want 1")
    return poly


def ring_pts(ring) -> list[tuple[float, float]]:
    pts = [(float(x), float(y)) for x, y in ring.coords]
    if len(pts) > 1 and pts[0] == pts[-1]:
        pts = pts[:-1]
    return pts


# --- parts ------------------------------------------------------------------

def switch_pads(angle: float) -> dict:
    """Local pad centres, matching Clark's meter of the SZBUHNA 12x12.

    Local +X is radially outward. The photo and the DXF agree that the two
    alignment nubs are on the LED axis, so the LED pins sit on local X and
    the nubs (DXF radii 24.9 and 33.1, 8.2 mm apart) sit 2.15 mm inboard of
    them. The four switch legs are on local Y. Each leg is always shorted
    to the leg 12.5 mm straight across (same lx). The contact closes
    between the 5 mm neighbours (same ly) only when the button is pressed.
    Both legs of a 12.5 mm pair share a pad number and a net, and the
    router ties them, so the switch works turned 180 degrees. The body is
    symmetric: turn it 180 degrees so the metered LED + leg drops into the
    silk + hole (the outer hole, toward the rim).
    """
    spec = [
        ("1", "BTN", -2.5, 6.25, SW_PAD_D / 2, SW_DRILL),   # 12.5 mm pair, across the body
        ("1", "BTN", -2.5, -6.25, SW_PAD_D / 2, SW_DRILL),
        ("2", "GND", 2.5, 6.25, SW_PAD_D / 2, SW_DRILL),    # the other 12.5 mm pair
        ("2", "GND", 2.5, -6.25, SW_PAD_D / 2, SW_DRILL),
        ("3", "A", 6.25, 0.0, LED_PAD_D / 2, SW_DRILL),     # anode, outer, silk +
        ("4", "K", -6.25, 0.0, LED_PAD_D / 2, SW_DRILL),    # cathode, inner, into the pour
    ]
    out = []
    for num, role, lx, ly, pr, drill in spec:
        x, y = world(angle, lx, ly)
        out.append({"num": num, "role": role, "lx": lx, "ly": ly,
                    "x": x, "y": y, "r": pr, "drill": drill, "dia": pr * 2})
    pegs = []
    for lx in (PEG_OUT, PEG_IN):
        x, y = world(angle, lx, 0.0)
        pegs.append({"x": x, "y": y, "r": PEG_D / 2, "drill": PEG_D})
    return {"pads": out, "pegs": pegs}


# The resistor sits on local +Y (CCW of the switch) and the debounce cap on
# local -Y. Both clear the 12 mm body. Signals leave inward, at r = LANE_R,
# so these 0805s are not in the way.
R_LOCAL = (-0.80, 9.00)
# Far enough toward the centre that the 0805 courtyard clears the next
# switch. The LED trace on the front crosses this area on the other layer.
C_LOCAL = (-6.8, -7.6)


def passive_center(n, kind, angle):
    return world(angle, *(R_LOCAL if kind == "r" else C_LOCAL))


def r_center(angle: float):
    return world(angle, *R_LOCAL)


def c_center(angle: float):
    return world(angle, *C_LOCAL)


def part_pad_world(center, orient, lx, ly=0.0):
    """Pad on a part whose footprint +X points along `orient` (math degrees)."""
    a = rad(orient)
    c, s = math.cos(a), math.sin(a)
    return (center[0] + lx * c - ly * s, center[1] + lx * s + ly * c)


# --- clearance model --------------------------------------------------------

class Circ:
    __slots__ = ("x", "y", "keep", "copper", "net", "kind", "ident")

    def __init__(self, x, y, copper, extra, net, kind, ident):
        self.x = x
        self.y = y
        self.copper = copper          # physical copper / hole radius
        self.keep = copper + extra    # min distance for a foreign trace centre
        self.net = net
        self.kind = kind
        self.ident = ident


def build_obstacles(board: Polygon, parts, skip_vias=True) -> list[Circ]:
    obs: list[Circ] = []
    n = 0
    for p in parts:
        for pad in p["pads"]:
            extra = CLR + TW / 2
            obs.append(Circ(pad["x"], pad["y"], pad["r"], extra, pad["net"], "pad", n))
            pad["ident"] = n
            n += 1
        for peg in p["pegs"]:
            obs.append(Circ(peg["x"], peg["y"], peg["r"], HOLE_CU + TW / 2, "", "peg", n))
            n += 1
        if "header_pads" in p:
            for pad in p["header_pads"]:
                extra = CLR + TW / 2
                obs.append(Circ(pad["x"], pad["y"], pad["r"], extra, pad["net"], "pad", n))
                pad["ident"] = n
                n += 1
    return obs


def trace_hits(obs: list[Circ], x, y, allow: set[int]) -> bool:
    for o in obs:
        if o.ident in allow:
            continue
        if (x - o.x) ** 2 + (y - o.y) ** 2 < (o.keep - 1e-6) ** 2:
            return True
    return False


def on_board(poly: Polygon, x, y, margin: float) -> bool:
    return poly.distance(Point(x, y)) >= margin or poly.contains(Point(x, y)) and (
        poly.boundary.distance(Point(x, y)) >= margin - 1e-9 or poly.contains(Point(x, y))
    )


def inside_margin(poly: Polygon, x, y, margin: float) -> bool:
    """True if (x,y) is at least `margin` inside poly."""
    p = Point(x, y)
    if not poly.contains(p):
        return False
    return poly.boundary.distance(p) + 1e-9 >= margin


def seg_ok(poly, obs, a, b, allow: set[int], edge_margin: float) -> bool:
    ax, ay = a
    bx, by = b
    length = math.hypot(bx - ax, by - ay)
    steps = max(1, int(length / 0.12))
    for i in range(steps + 1):
        t = i / steps
        x = ax + (bx - ax) * t
        y = ay + (by - ay) * t
        if not inside_margin(poly, x, y, edge_margin):
            return False
        if trace_hits(obs, x, y, allow):
            return False
    return True


# --- lanes, vias, arcs ------------------------------------------------------

def lane_is_clear(poly, obs, radius, a0, a1) -> bool:
    a = a0
    while a < a1 - 1e-9:
        x = radius * math.cos(rad(a))
        y = radius * math.sin(rad(a))
        if not inside_margin(poly, x, y, EDGE + TW / 2):
            return False
        if trace_hits(obs, x, y, set()):
            return False
        a += 1.0
    return True


def scan_clear_radii(poly, obs) -> list[tuple[float, float]]:
    """Inclusive bands of radii whose trace centre is clear on both arc sides."""
    bands = []
    run = None
    r = 21.05
    while r <= 37.55:
        ok = lane_is_clear(poly, obs, r, 8.0, 168.0) and lane_is_clear(poly, obs, r, -168.0, -8.0)
        if ok and run is None:
            run = r
        if not ok and run is not None:
            bands.append((run, r - 0.05))
            run = None
        r = round(r + 0.05, 5)
    if run is not None:
        bands.append((run, r - 0.05))
    return bands


def pick_lanes(bands, spacing) -> list[float]:
    """Pick lane radii from the outer edge of each band inward, honouring spacing."""
    chosen = []
    # Walk bands from outer to inner so the rim lane is kept.
    for lo, hi in sorted(bands, key=lambda b: -b[1]):
        r = hi - 0.05
        while r >= lo + 0.02:
            if all(abs(r - c) >= spacing - 1e-6 for c in chosen):
                chosen.append(round(r, 3))
            r -= spacing
    return sorted(chosen)


def arc_points(radius, a0, a1, step=2.0):
    """a0 -> a1 inclusive, degrees, shortest numeric interpolation (no wrap)."""
    n = max(1, int(abs(a1 - a0) / step))
    return [
        (radius * math.cos(rad(a0 + (a1 - a0) * i / n)),
         radius * math.sin(rad(a0 + (a1 - a0) * i / n)))
        for i in range(n + 1)
    ]


# --- grid router ------------------------------------------------------------

GS = 0.18
OX, OY = -42.0, -42.0


class Grid:
    def __init__(self, poly: Polygon, obs: list[Circ]):
        self.w = int(84.0 / GS) + 3
        self.h = int(84.0 / GS) + 3
        xs = OX + (np.arange(self.w) + 0.5) * GS
        ys = OY + (np.arange(self.h) + 0.5) * GS
        xx, yy = np.meshgrid(xs, ys, indexing="ij")
        inset = poly.buffer(- (EDGE + TW / 2))
        if inset.is_empty:
            raise RuntimeError("board inset vanished")
        inside = contains_xy(inset, xx.ravel(), yy.ravel()).reshape(self.w, self.h)
        self.base = np.ones((self.w, self.h), dtype=bool)  # True = blocked
        self.base[inside] = False
        for o in obs:
            self._stamp(self.base, o.x, o.y, o.keep, True)
        self.obs = obs
        self.poly = poly

    def _stamp(self, mask, x, y, r, value):
        if r <= 0:
            return
        i0 = max(0, int((x - r - OX) / GS) - 1)
        i1 = min(self.w - 1, int((x + r - OX) / GS) + 2)
        j0 = max(0, int((y - r - OY) / GS) - 1)
        j1 = min(self.h - 1, int((y + r - OY) / GS) + 2)
        r2 = r * r
        for i in range(i0, i1 + 1):
            cx = OX + (i + 0.5) * GS
            dx2 = (cx - x) ** 2
            if dx2 > r2:
                continue
            for j in range(j0, j1 + 1):
                cy = OY + (j + 0.5) * GS
                if dx2 + (cy - y) ** 2 <= r2:
                    mask[i, j] = value

    def _stamp_seg(self, mask, a, b, r, value):
        ax, ay = a
        bx, by = b
        length = math.hypot(bx - ax, by - ay)
        steps = max(1, int(length / (GS * 0.7)))
        for i in range(steps + 1):
            t = i / steps
            self._stamp(mask, ax + (bx - ax) * t, ay + (by - ay) * t, r, value)

    def mask_for(self, allow_ids: set[int], segs, vias) -> np.ndarray:
        m = self.base.copy()
        for o in self.obs:
            if o.ident in allow_ids:
                # Open the pad itself plus the clearance ring we painted.
                self._stamp(m, o.x, o.y, o.keep + GS, False)
        for (x, y, net, ident) in vias:
            if ident in allow_ids:
                continue
            self._stamp(m, x, y, VIA_R + CLR + TW / 2, True)
        for (a, b, ident) in segs:
            if ident in allow_ids:
                continue
            # Old trace half + clearance + the trace being routed.
            self._stamp_seg(m, a, b, TW + CLR, True)
        # Re-open allowed features so the trace can land on the copper.
        for o in self.obs:
            if o.ident in allow_ids:
                self._stamp(m, o.x, o.y, max(o.copper - 0.02, GS), False)
        for (x, y, net, ident) in vias:
            if ident in allow_ids:
                self._stamp(m, x, y, VIA_R - 0.02, False)
        return m

    def cells_in(self, x, y, r) -> list[tuple[int, int]]:
        out = []
        i0 = max(0, int((x - r - OX) / GS) - 1)
        i1 = min(self.w - 1, int((x + r - OX) / GS) + 2)
        j0 = max(0, int((y - r - OY) / GS) - 1)
        j1 = min(self.h - 1, int((y + r - OY) / GS) + 2)
        r2 = r * r
        for i in range(i0, i1 + 1):
            cx = OX + (i + 0.5) * GS
            for j in range(j0, j1 + 1):
                cy = OY + (j + 0.5) * GS
                if (cx - x) ** 2 + (cy - y) ** 2 <= r2:
                    out.append((i, j))
        return out

    def route(self, allow_ids, segs, vias, starts, goals) -> list[tuple[float, float]] | None:
        mask = self.mask_for(allow_ids, segs, vias)
        start_cells = []
        for x, y, r in starts:
            for c in self.cells_in(x, y, r):
                if not mask[c]:
                    start_cells.append(c)
        goal_set = set()
        for x, y, r in goals:
            for c in self.cells_in(x, y, r):
                if not mask[c]:
                    goal_set.add(c)
        if not start_cells or not goal_set:
            return None
        # Bound the search to the pads involved, with room to walk around.
        xs = [p[0] for p in starts] + [p[0] for p in goals]
        ys = [p[1] for p in starts] + [p[1] for p in goals]
        margin = 14.0
        i_lo = max(0, int((min(xs) - margin - OX) / GS))
        i_hi = min(self.w - 1, int((max(xs) + margin - OX) / GS))
        j_lo = max(0, int((min(ys) - margin - OY) / GS))
        j_hi = min(self.h - 1, int((max(ys) + margin - OY) / GS))

        def pack(i, j):
            return i * self.h + j

        sx, sy = starts[0][0], starts[0][1]
        gx, gy = goals[0][0], goals[0][1]

        def hcost(i, j):
            cx = OX + (i + 0.5) * GS
            cy = OY + (j + 0.5) * GS
            return math.hypot(cx - gx, cy - gy)

        open_h = []
        gscore = {}
        came = {}
        for s in start_cells:
            gscore[s] = 0.0
            heapq.heappush(open_h, (hcost(*s), 0.0, s))
        seen = 0
        best = None
        while open_h:
            f, g, (i, j) = heapq.heappop(open_h)
            if gscore.get((i, j), 1e18) < g - 1e-9:
                continue
            if (i, j) in goal_set:
                best = (i, j)
                break
            seen += 1
            if seen > 400000:
                return None
            for di, dj, step in (
                (1, 0, 1.0), (-1, 0, 1.0), (0, 1, 1.0), (0, -1, 1.0),
                (1, 1, 1.414), (1, -1, 1.414), (-1, 1, 1.414), (-1, -1, 1.414),
            ):
                ni, nj = i + di, j + dj
                if ni < i_lo or nj < j_lo or ni > i_hi or nj > j_hi:
                    continue
                if mask[ni, nj]:
                    continue
                if di and dj and (mask[i + di, j] or mask[i, j + dj]):
                    continue
                ng = g + step * GS
                key = (ni, nj)
                if ng + 1e-9 < gscore.get(key, 1e18):
                    gscore[key] = ng
                    came[key] = (i, j)
                    heapq.heappush(open_h, (ng + hcost(ni, nj), ng, key))
        if best is None:
            return None
        path = [best]
        while path[-1] in came:
            path.append(came[path[-1]])
        path.reverse()
        return [(OX + (i + 0.5) * GS, OY + (j + 0.5) * GS) for i, j in path]


def simplify(poly, obs, pts, allow) -> list[tuple[float, float]]:
    if len(pts) < 3:
        return pts
    out = [pts[0]]
    i = 0
    while i < len(pts) - 1:
        lo, hi = i + 1, len(pts) - 1
        best = i + 1
        while lo <= hi:
            mid = (lo + hi) // 2
            if seg_ok(poly, obs, pts[i], pts[mid], allow, EDGE + TW / 2 - 0.02):
                best = mid
                lo = mid + 1
            else:
                hi = mid - 1
        out.append(pts[best])
        i = best
    return out


# --- model ------------------------------------------------------------------

def check_gpios():
    used = set(BTN_GPIO.values()) | set(LED_GPIO.values())
    banned = GPIO_STRAPPING | GPIO_USB | GPIO_PSRAM_N16R8
    hit = sorted(used & banned)
    if hit:
        raise SystemExit(f"wiring uses forbidden ESP32-S3 GPIO(s) {hit}")
    soft = sorted(used & GPIO_PSRAM_ALSO)
    if soft:
        print("warning: GPIO also used as octal PSRAM data on some N16R8 modules", soft)
    print("GPIO check ok:", " ".join(f"GPIO{g}" for g in sorted(used)))


def _switch_body(angle: float) -> Polygon:
    return Polygon([world(angle, lx, ly) for lx, ly in ((-6, -6), (6, -6), (6, 6), (-6, 6))])


def make_mounts(poly: Polygon, flat_pads: list) -> list:
    """Five M2.5 holes, one in every other button gap. Raises if a keepout hits."""
    mounts = []
    for i, ang in enumerate(MOUNT_ANGLES, start=1):
        x = MOUNT_R * math.cos(rad(ang))
        y = MOUNT_R * math.sin(rad(ang))
        p = Point(x, y)
        if not poly.contains(p):
            raise SystemExit(f"MH{i} is off the board")
        edge = poly.boundary.distance(p)
        if edge < MOUNT_D / 2 + EDGE:
            raise SystemExit(f"MH{i} hole-to-edge {edge - MOUNT_D / 2:.2f} mm")
        for pad in flat_pads:
            gap = math.hypot(x - pad["x"], y - pad["y"]) - pad["r"]
            if gap < MOUNT_KEEP - 1e-6:
                raise SystemExit(f"MH{i} keepout hits {pad.get('net')} by {MOUNT_KEEP - gap:.2f} mm")
        for n, a in BUTTONS:
            gap = _switch_body(a).distance(p)
            if gap < MOUNT_KEEP - 1e-6:
                raise SystemExit(f"MH{i} keepout hits SW{n} body, gap {gap:.2f} mm")
        mounts.append({
            "n": i, "angle": ang, "x": x, "y": y,
            "drill": MOUNT_D, "r": MOUNT_D / 2,
        })
    return mounts


def assemble():
    _assert_metered_switch()
    poly = make_board_poly()
    print(f"board area {poly.area:.1f} mm^2  bounds {tuple(round(v,2) for v in poly.bounds)}")
    if len(poly.interiors) != 1:
        print(f"warning: {len(poly.interiors)} interior rings")

    parts = []
    all_pads_for_obs = []
    for n, ang in BUTTONS:
        sw = switch_pads(ang)
        for pad in sw["pads"]:
            if pad["role"] == "BTN":
                pad["net"] = "BTN%d" % n
            elif pad["role"] == "GND":
                pad["net"] = "GND"
            elif pad["role"] == "A":
                # Anode side of the series resistor. The header side is LEDn.
                pad["net"] = "A%d" % n
            else:
                pad["net"] = "GND"
        rc = passive_center(n, "r", ang)
        orient = ang + 90.0  # footprint +X along switch local +Y
        # Pad at footprint -X is toward the switch (anode / LED net).
        r1 = part_pad_world(rc, orient, -R_PAD_X)
        r2 = part_pad_world(rc, orient, R_PAD_X)
        cc = passive_center(n, "c", ang)
        # Cap sits on local -Y. Footprint +X is local +Y, so +X pad faces the switch.
        c1 = part_pad_world(cc, orient, C_PAD_X)    # BTN
        c2 = part_pad_world(cc, orient, -C_PAD_X)   # GND
        r_circ = math.hypot(R_PAD_SZ[0] / 2, R_PAD_SZ[1] / 2)
        c_circ = math.hypot(C_PAD_SZ[0] / 2, C_PAD_SZ[1] / 2)
        r_pads = [
            {"num": "1", "net": "A%d" % n, "x": r1[0], "y": r1[1], "r": r_circ,
             "lx": -R_PAD_X, "orient": orient, "sx": R_PAD_SZ[0], "sy": R_PAD_SZ[1]},
            {"num": "2", "net": "LED%d" % n, "x": r2[0], "y": r2[1], "r": r_circ,
             "lx": R_PAD_X, "orient": orient, "sx": R_PAD_SZ[0], "sy": R_PAD_SZ[1]},
        ]
        c_pads = [
            {"num": "1", "net": "BTN%d" % n, "x": c1[0], "y": c1[1], "r": c_circ,
             "lx": C_PAD_X, "orient": orient, "sx": C_PAD_SZ[0], "sy": C_PAD_SZ[1]},
            {"num": "2", "net": "GND", "x": c2[0], "y": c2[1], "r": c_circ,
             "lx": -C_PAD_X, "orient": orient, "sx": C_PAD_SZ[0], "sy": C_PAD_SZ[1]},
        ]
        parts.append({
            "n": n, "angle": ang, "pads": sw["pads"], "pegs": sw["pegs"],
            "r_center": rc, "c_center": cc, "orient": orient,
            "r_pads": r_pads, "c_pads": c_pads,
        })
        all_pads_for_obs.append({"pads": sw["pads"] + r_pads + c_pads, "pegs": sw["pegs"]})

    header_pads = header_pin_table()
    all_pads_for_obs.append({"pads": [], "pegs": [], "header_pads": header_pads})

    def copper_shape(pad):
        if "sx" in pad:
            hx, hy = pad["sx"] / 2.0, pad["sy"] / 2.0
            return Polygon([
                part_pad_world((pad["x"], pad["y"]), pad["orient"], lx, ly)
                for lx, ly in ((-hx, -hy), (hx, -hy), (hx, hy), (-hx, hy))
            ])
        return Point(pad["x"], pad["y"]).buffer(pad["r"], resolution=12)

    # Every copper pad must sit on the board with the 0.5 mm edge floor.
    for group in all_pads_for_obs:
        for pad in group["pads"] + group.get("header_pads", []):
            shape = copper_shape(pad)
            if not poly.buffer(0.01).covers(shape):
                raise SystemExit(f"pad {pad.get('net')} at ({pad['x']:.2f},{pad['y']:.2f}) leaves the board")
            edge = poly.boundary.distance(shape)
            if edge < EDGE - 1e-6:
                raise SystemExit(
                    f"pad {pad.get('net')} at ({pad['x']:.2f},{pad['y']:.2f}) "
                    f"copper-to-edge {edge:.2f} mm"
                )
        for peg in group["pegs"]:
            d = poly.boundary.distance(Point(peg["x"], peg["y"]))
            if not poly.contains(Point(peg["x"], peg["y"])) or d < peg["r"] + 0.25:
                raise SystemExit(f"peg at ({peg['x']:.2f},{peg['y']:.2f}) edge {d:.2f}")

    # Neighbour clearance. 0805 pads are rectangles; PTH pads are circles.
    flat = []
    for group in all_pads_for_obs:
        for pad in group["pads"] + group.get("header_pads", []):
            flat.append(pad)
        for peg in group["pegs"]:
            flat.append({"x": peg["x"], "y": peg["y"], "r": peg["r"], "net": "PEG"})
    shapes = [(pad, copper_shape(pad)) for pad in flat]
    for i, (a, ag) in enumerate(shapes):
        for b, bg in shapes[i + 1:]:
            if a.get("net") == b.get("net") and a.get("net") not in ("", "PEG"):
                continue
            gap = ag.distance(bg)
            need = 0.25 if "PEG" in (a.get("net"), b.get("net")) else CLR
            if gap + 1e-6 < need:
                raise SystemExit(
                    f"clash {a.get('net')} ({a['x']:.2f},{a['y']:.2f}) "
                    f"{b.get('net')} ({b['x']:.2f},{b['y']:.2f}) gap {gap:.2f} need {need:.2f}"
                )

    check_gpios()
    mounts = make_mounts(poly, flat)
    print("mounts", [(round(m["x"], 2), round(m["y"], 2)) for m in mounts])
    print("headers", [(pad["ref"], pad["label"], round(pad["x"], 2), round(pad["y"], 2)) for pad in header_pads if pad["pin"] == 1])
    return {
        "poly": poly,
        "parts": parts,
        "header_pads": header_pads,
        "arcs": [],
        "mounts": mounts,
    }




def _side(n: int) -> str:
    ang = dict(BUTTONS)[n]
    return "ccw" if ang > 0 else "cw"


def _fit_side(btns, lanes):
    """Return (arc_buttons, extra_direct). Buttons nearest the neck go direct first."""
    def neck_dist(n):
        return abs(dict(BUTTONS)[n])
    ordered = sorted(btns, key=neck_dist)  # closest to neck first
    # Each remaining button needs 2 lanes.
    arc = list(btns)
    extra = []
    for n in ordered:
        # One back-copper lane per button (the button net). LEDs stay on
        # the front copper, so the neck carries ten traces a side.
        if len(arc) <= len(lanes):
            break
        arc.remove(n)
        extra.append(n)
    # Preserve a stable angular order for the survivors: by descending pin Y later.
    return arc, extra


def _via_ok(poly, obs, signals, x, y, net) -> bool:
    if not inside_margin(poly, x, y, EDGE + VIA_R):
        return False
    for o in obs:
        if o.net == net and o.kind != "keep":
            continue
        if o.kind == "keep":
            need = o.copper + VIA_R + 0.05
        elif o.kind == "peg":
            need = o.copper + VIA_R + HOLE_CU
        else:
            need = o.copper + VIA_R + CLR
        if math.hypot(x - o.x, y - o.y) < need - 1e-6:
            return False
    for other in signals:
        if "bx" not in other:
            continue
        for vx, vy in ((other.get("bx"), other.get("by")), (other.get("nx"), other.get("ny"))):
            if vx is None:
                continue
            if other["net"] == net:
                continue
            if math.hypot(x - vx, y - vy) < VIA_D + CLR - 1e-6:
                return False
    return True


def _dist_point_seg(px, py, a, b) -> float:
    ax, ay = a
    bx, by = b
    vx, vy = bx - ax, by - ay
    l2 = vx * vx + vy * vy
    if l2 < 1e-12:
        return math.hypot(px - ax, py - ay)
    t = max(0.0, min(1.0, ((px - ax) * vx + (py - ay) * vy) / l2))
    return math.hypot(px - (ax + t * vx), py - (ay + t * vy))


# --- explicit signal geometry -----------------------------------------------
#
# The ring only has a few copper lanes that reach the header neck, so the long
# runs are drawn as fixed polylines instead of searched. The header rows follow
# ROW_ORDER, which is the order these runs arrive, and the tongue then fans out
# in that same order. Tracks on the inner lanes and in the tongue are 0.16 mm.

INNER_W = 0.16


def _slot_y():
    y = 2.40
    out = {}
    for n in ROW_ORDER:
        out[n] = round(y, 2)
        y -= 0.53
    return out


# Spine x for the tongue, keyed by button. The first six rows climb toward the
# top of the header and have to stay inside the circle; the last four drop
# below the neck where the tongue is wider.
_TONGUE_X = {1: 14.25, 2: 13.91, 3: 13.57, 4: 13.23, 10: 12.89, 9: 12.55,
             5: 15.10, 6: 15.55, 7: 16.00, 8: 16.45}

# Inner-lane runs: (radius, drop angle). Shared by the LED and button nets.
_LANE = {2: (21.62, 100.0), 3: (21.26, 136.0), 4: (20.90, 172.0),
         7: (21.62, -80.0), 6: (21.26, -115.5), 5: (20.90, -151.5)}


def _rpt(a, r):
    return (r * math.cos(rad(a)), r * math.sin(rad(a)))


def _fanout():
    """Spine x and row y for each button, ordered so the rows never cross.

    The rows that climb to the top of the header turn first (largest x); the
    rows that drop to the bottom turn on the far side of the tongue.
    """
    pin_y = {n: header_world(pin_for("L", n))[1] for n in ROW_ORDER}
    up = [n for n in ROW_ORDER if pin_y[n] > 1.0]
    down = [n for n in ROW_ORDER if pin_y[n] <= 1.0]
    spine_x, dive_y = {}, {}
    x = 14.2
    for i, n in enumerate(up):
        spine_x[n] = round(x, 2)
        dive_y[n] = round(1.55 - i * 0.36, 2)
        x -= 0.36
    x = 16.4
    for i, n in enumerate(reversed(down)):
        spine_x[n] = round(x, 2)
        dive_y[n] = round(-1.73 + i * 0.36, 2)
        x -= 0.42
    return spine_x, dive_y


def build_routes(model):
    """Polylines for every signal net, from its pad to its header pin.

    Each inner-lane arc ends on its own row and runs straight across to its
    spine. The row order matches the order the arcs are forced to arrive in,
    so a trace never has to cross another one on its way to the header.
    """
    spine_x, dive_y = _fanout()

    def resistor(n):
        q = next(p for p in model["parts"] if p["n"] == n)["r_pads"][1]
        return (q["x"], q["y"])

    def btnpad(n):
        part = next(p for p in model["parts"] if p["n"] == n)
        q = next(p for p in part["pads"] if p["role"] == "BTN" and p["lx"] < 0)
        return (q["x"], q["y"])

    led_ring = {}
    btn_ring = {}
    for n, (r, da) in _LANE.items():
        dy = dive_y[n]
        ea = math.degrees(math.asin(dy / r))
        led_ring[n] = ([resistor(n), _rpt(da, 30.0)] + arc_points(r, da, ea)
                       + [(spine_x[n], dy)])
        ba = dict(BUTTONS)[n]
        btn_ring[n] = ([btnpad(n), _rpt(ba, r)] + arc_points(r, ba, ea)
                       + [(spine_x[n], dy)])

    # The two rim buttons run around the outside. They drop down to their row
    # at the outer edge, clear of the buttons beside the neck, then run
    # straight in along the row.
    for n, sign, da in ((1, 1, 63.0), (8, -1, -44.0)):
        dy = dive_y[n]
        end = _rpt(sign * 12, 36.9)
        gate = (end[0], dy)
        tail = arc_points(36.9, da, sign * 12) + [gate, (spine_x[n], dy)]
        led_ring[n] = [resistor(n), _rpt(da, 30.0)] + tail
        # The button pad sits close to the LED pad, so its trace joins the rim
        # one millimetre further out.
        btn_ring[n] = [btnpad(n), _rpt(da, 31.2)] + tail

    # Buttons 10 and 9 sit on the neck. Their traces stay just inside the rim
    # drop and just outside the inner arcs, then run along their own row.
    for n, side, x_led, x_btn in ((10, 1, 21.6, 20.6), (9, -1, 21.6, 20.6)):
        dy = dive_y[n]
        led_ring[n] = [resistor(n), (x_led, side * 11.0), (x_led, dy),
                       (spine_x[n], dy)]
        btn_ring[n] = [btnpad(n), (x_btn, side * 6.0), (x_btn, dy),
                       (spine_x[n], dy)]

    routes = []
    for n in ROW_ORDER:
        px, py = header_world(pin_for("L", n))
        gy = py - 1.27
        sx, dy = spine_x[n], dive_y[n]
        tongue = [(sx, dy), (sx, gy), (9.8, gy), (9.8, py), (px, py)]
        routes.append(("LED%d" % n, "F", led_ring[n] + tongue[1:], INNER_W))
        bx, by = header_world(pin_for("B", n))
        bt = [(sx, dy), (sx, gy), (bx, gy), (bx, by)]
        routes.append(("BTN%d" % n, "B", btn_ring[n] + bt[1:], INNER_W))
    return routes


# --- route ------------------------------------------------------------------

def _ang(x: float, y: float) -> float:
    return math.degrees(math.atan2(y, x))


def _arc(radius: float, a0: float, a1: float, step: float = 2.5):
    """Shortest arc from a0 to a1, degrees. Includes both ends."""
    delta = (a1 - a0 + 180.0) % 360.0 - 180.0
    n = max(1, int(abs(delta) / step))
    pts = []
    for i in range(n + 1):
        a = a0 + delta * i / n
        pts.append((radius * math.cos(rad(a)), radius * math.sin(rad(a))))
    return pts


def _polyline(pts):
    out = []
    for a, b in zip(pts, pts[1:]):
        if math.hypot(b[0] - a[0], b[1] - a[1]) >= 0.02:
            out.append((a, b))
    return out


def route(model) -> dict:
    """BTN on the back, LED on the front, both on the inner lane.

    Each signal drops to r = LANE_R on its own angle, arcs to its header
    pin's angle, and runs out the tab. The two buttons on a header never
    share an angle, so the arcs do not meet. GND legs and the LED cathode
    are not traced; the pour picks them up.
    """
    fcu = []
    bcu = []
    vias = []
    headers = {pad["net"]: pad for pad in model["header_pads"]}
    # Clockwise button of the J2 pair: its LED arc has to stop short of J2.
    j2_cw = next(b for _a, b, _gap, ref in PAIRS if ref == "J2")

    def add(bucket, net, pts):
        for a, b in _polyline(pts):
            bucket.append({"net": net, "a": a, "b": b})

    for part in model["parts"]:
        n = part["n"]
        btn = [p for p in part["pads"] if p["role"] == "BTN"]
        anode = next(p for p in part["pads"] if p["role"] == "A")
        ri, ro = part["r_pads"]
        led_pin = headers["LED%d" % n]
        btn_pin = headers["BTN%d" % n]
        # The resistor sits on the CCW side of the switch and the header pin
        # sits on the CW side. Walk around the body on the outside, clear of
        # the outer LED pad (local +X) and the switch legs.
        ang = part["angle"]
        around = [
            (ro["x"], ro["y"]),
            world(ang, 2.4, 7.6),
            world(ang, 7.7, 6.4),
            world(ang, 7.7, -4.6),
            world(ang, -8.0, -4.6),
        ]
        la = _ang(led_pin["x"], led_pin["y"])
        gate = around[-1]
        ga = _ang(*gate)
        lane = math.hypot(*gate)
        # J2 sits to the counter-clockwise side of its gap, so both of its
        # LED pins are on the neck-CCW button's side of the shared lane.
        # The neck-CW button's arc would ride that circle straight through
        # that trace. Stop it short and cross the tab to the pin instead.
        if n == j2_cw:
            stop = 3.0
            stop_pt = (lane * math.cos(rad(stop)), lane * math.sin(rad(stop)))
            add(fcu, "LED%d" % n, around + _arc(lane, ga, stop)[1:] + [
                stop_pt, (led_pin["x"], led_pin["y"]),
            ])
        else:
            add(fcu, "LED%d" % n, around + _arc(lane, ga, la)[1:] + [
                (led_pin["x"], led_pin["y"]),
            ])
        add(fcu, "A%d" % n, [(anode["x"], anode["y"]), (ri["x"], ri["y"])])
        # The two BTN legs share an lx, 6.25 mm off the LED axis. A
        # straight inward drop at that offset runs through the neighbour's
        # debounce cap, so step toward the LED axis first (still clear of
        # the pegs on local Y = 0), then drop parallel to the axis.
        def _adist(pad, pin):
            d = (_ang(pad["x"], pad["y"]) - _ang(pin["x"], pin["y"]) + 180.0) % 360.0 - 180.0
            return abs(d)
        near = min(btn, key=lambda p: _adist(p, btn_pin))
        far = max(btn, key=lambda p: _adist(p, btn_pin))
        sign = 1.0 if near["ly"] > 0 else -1.0
        ly = sign * 4.2
        gate_lx = math.sqrt(LANE_R ** 2 - ly * ly) - BTN_R
        jog = world(ang, near["lx"], ly)
        gate = world(ang, gate_lx, ly)
        ba = _ang(btn_pin["x"], btn_pin["y"])
        add(bcu, "BTN%d" % n, [
            (near["x"], near["y"]), jog, gate,
            *_arc(LANE_R, _ang(*gate), ba)[1:],
            (btn_pin["x"], btn_pin["y"]),
        ])
        # Both legs of the 12.5 mm pair, so the switch works rotated 180.
        add(bcu, "BTN%d" % n, [(near["x"], near["y"]), (far["x"], far["y"])])
        # Debounce cap is on the CW side. Tie it to that BTN leg.
        cw = min(btn, key=lambda p: p["ly"])
        cbtn = part["c_pads"][0]
        vias.append({"net": "BTN%d" % n, "x": cbtn["x"], "y": cbtn["y"]})
        add(bcu, "BTN%d" % n, [(cbtn["x"], cbtn["y"]), (cw["x"], cw["y"])])

    stitches = _stitch_vias(model, fcu, bcu)
    routed = {"fcu": fcu, "bcu": bcu, "vias": vias, "stitches": stitches}
    _check_routes(model, routed)
    print(f"F.Cu segments {len(fcu)}  B.Cu {len(bcu)}  stitches {len(stitches)}")
    return routed


def _stitch_vias(model, fcu, bcu):
    poly = model["poly"]

    def blocked(x, y):
        p = Point(x, y)
        if not poly.covers(p):
            return True
        if poly.boundary.distance(p) < EDGE + VIA_R:
            return True
        for m in model["mounts"]:
            if math.hypot(x - m["x"], y - m["y"]) < MOUNT_KEEP + VIA_R:
                return True
        for part in model["parts"]:
            for peg in part["pegs"]:
                if math.hypot(x - peg["x"], y - peg["y"]) < peg["r"] + HOLE_CU + VIA_R:
                    return True
            for pad in part["pads"] + part["r_pads"] + part["c_pads"]:
                if math.hypot(x - pad["x"], y - pad["y"]) < pad["r"] + CLR + VIA_R:
                    return True
        for pad in model["header_pads"]:
            if math.hypot(x - pad["x"], y - pad["y"]) < pad["r"] + CLR + VIA_R:
                return True
        for seg in fcu + bcu:
            if _dist_point_seg(x, y, seg["a"], seg["b"]) < TW / 2 + CLR + VIA_R:
                return True
        return False

    pts = []
    for ang in range(0, 360, 18):
        for radius in (26.6, 33.9, 36.7):
            x = radius * math.cos(rad(ang))
            y = radius * math.sin(rad(ang))
            if not blocked(x, y):
                pts.append((round(x, 3), round(y, 3)))
    # Keep a bit of space between stitches so the drills do not gang up.
    kept = []
    for x, y in pts:
        if all(math.hypot(x - a, y - b) > 2.2 for a, b in kept):
            kept.append((x, y))
    return kept


def _check_routes(model, routed):
    """Reject a trace that leaves the board, hits a foreign pad, or crosses."""
    poly = model["poly"]
    pads = []
    for part in model["parts"]:
        for pad in part["pads"] + part["r_pads"] + part["c_pads"]:
            pads.append(pad)
        for peg in part["pegs"]:
            pads.append({"x": peg["x"], "y": peg["y"], "r": peg["r"], "net": "PEG", "peg": True})
    for pad in model["header_pads"]:
        pads.append(pad)
    problems = []

    def samples(a, b):
        ax, ay = a
        bx, by = b
        n = max(1, int(math.hypot(bx - ax, by - ay) / 0.08))
        return [
            (ax + (bx - ax) * k / n, ay + (by - ay) * k / n)
            for k in range(n + 1)
        ]

    layers = (("F", routed["fcu"]), ("B", routed["bcu"]))
    for layer, segs in layers:
        for seg in segs:
            bad = False
            for x, y in samples(seg["a"], seg["b"]):
                p = Point(x, y)
                if not poly.covers(p) or poly.boundary.distance(p) < EDGE + TW / 2 - 0.02:
                    problems.append(f"{seg['net']} {layer} edge at ({x:.2f},{y:.2f})")
                    bad = True
                    break
                for m in model["mounts"]:
                    if math.hypot(x - m["x"], y - m["y"]) < MOUNT_KEEP + TW / 2 - 0.02:
                        problems.append(f"{seg['net']} {layer} mount MH{m['n']}")
                        bad = True
                        break
                if bad:
                    break
                for pad in pads:
                    if pad.get("net") == seg["net"]:
                        continue
                    extra = HOLE_CU if pad.get("peg") else CLR
                    if math.hypot(x - pad["x"], y - pad["y"]) < pad["r"] + extra + TW / 2 - 0.01:
                        problems.append(
                            f"{seg['net']} {layer} hits {pad.get('label') or pad.get('net')} "
                            f"at ({x:.2f},{y:.2f})"
                        )
                        bad = True
                        break
                if bad:
                    break
        for i, s1 in enumerate(segs):
            for s2 in segs[i + 1:]:
                if s1["net"] == s2["net"]:
                    continue
                if _segs_close(s1["a"], s1["b"], s2["a"], s2["b"], TW + CLR - 0.005):
                    problems.append(f"cross {s1['net']} x {s2['net']} on {layer}")
    # Stitches too.
    for x, y in routed["stitches"]:
        if poly.boundary.distance(Point(x, y)) < EDGE + VIA_R - 0.02:
            problems.append(f"stitch edge ({x:.2f},{y:.2f})")
    if problems:
        for line in problems[:24]:
            print(" ", line)
        raise SystemExit(f"route check failed ({len(problems)})")


def _segs_close(a, b, c, d, need) -> bool:
    # Sample the first segment against the second.
    ax, ay = a
    bx, by = b
    length = math.hypot(bx - ax, by - ay)
    steps = max(1, int(length / 0.1))
    for i in range(steps + 1):
        t = i / steps
        x = ax + (bx - ax) * t
        y = ay + (by - ay) * t
        if _dist_point_seg(x, y, c, d) < need - 1e-6:
            return True
    return False


def write_debug_svg(model, routed, path: Path):
    poly = model["poly"]
    parts = []

    def xy(x, y):
        return f"{x:.3f},{-y:.3f}"

    out = [
        '<svg xmlns="http://www.w3.org/2000/svg" viewBox="-45 -45 90 90" width="900" height="900">',
        '<rect x="-45" y="-45" width="90" height="90" fill="#1e1e1e"/>',
        '<g fill="none" stroke-linejoin="round" stroke-linecap="round">',
    ]
    ext = " ".join(xy(x, y) for x, y in list(poly.exterior.coords))
    holes = []
    for ring in poly.interiors:
        holes.append(" ".join(xy(x, y) for x, y in ring.coords))
    # Filled board.
    d = f"M {ext}"
    for h in holes:
        d += f" M {h}"
    out.append(f'<path d="{d}" fill="#243044" fill-rule="evenodd" stroke="#8cf" stroke-width="0.08"/>')
    for sig_arc in model["arcs"]:
        pts = " ".join(xy(x, y) for x, y in sig_arc["pts"])
        out.append(f'<polyline points="{pts}" stroke="#e66" stroke-width="0.25"/>')
    for seg in routed["fcu"]:
        out.append(
            f'<line x1="{seg["a"][0]:.3f}" y1="{-seg["a"][1]:.3f}" '
            f'x2="{seg["b"][0]:.3f}" y2="{-seg["b"][1]:.3f}" stroke="#6cf" stroke-width="0.22"/>'
        )
    for seg in routed.get("bcu", []):
        out.append(
            f'<line x1="{seg["a"][0]:.3f}" y1="{-seg["a"][1]:.3f}" '
            f'x2="{seg["b"][0]:.3f}" y2="{-seg["b"][1]:.3f}" stroke="#f96" stroke-width="0.22"/>'
        )
    for v in routed["vias"] + [{"x": x, "y": y} for x, y in routed["stitches"]]:
        out.append(
            f'<circle cx="{v["x"]:.3f}" cy="{-v["y"]:.3f}" r="0.32" fill="none" stroke="#ff0" stroke-width="0.08"/>'
        )
    for part in model["parts"]:
        for pad in part["pads"] + part["r_pads"] + part["c_pads"]:
            col = "#fc8" if pad["net"].startswith("LED") else ("#8f8" if pad["net"] == "GND" else "#f88")
            out.append(
                f'<circle cx="{pad["x"]:.3f}" cy="{-pad["y"]:.3f}" r="{pad["r"]:.3f}" '
                f'fill="{col}" fill-opacity="0.85" stroke="none"/>'
            )
        for peg in part["pegs"]:
            out.append(
                f'<circle cx="{peg["x"]:.3f}" cy="{-peg["y"]:.3f}" r="{peg["r"]:.3f}" '
                f'fill="none" stroke="#fff" stroke-width="0.08"/>'
            )
    for pad in model["header_pads"]:
        out.append(
            f'<circle cx="{pad["x"]:.3f}" cy="{-pad["y"]:.3f}" r="{pad["r"]:.3f}" '
            f'fill="#ddd" stroke="none"/>'
        )
        out.append(
            f'<text x="{pad["x"]+1.3:.3f}" y="{-pad["y"]:.3f}" font-size="0.7" '
            f'fill="#fff" text-anchor="start">{pad["label"]}</text>'
        )
    for m in model["mounts"]:
        out.append(
            f'<circle cx="{m["x"]:.3f}" cy="{-m["y"]:.3f}" r="{MOUNT_KEEP:.2f}" '
            f'fill="none" stroke="#f6a" stroke-width="0.08" stroke-dasharray="0.4 0.25"/>'
        )
        out.append(
            f'<circle cx="{m["x"]:.3f}" cy="{-m["y"]:.3f}" r="{m["r"]:.3f}" '
            f'fill="none" stroke="#fff" stroke-width="0.12"/>'
        )
    out.append("</g></svg>")
    path.write_text("\n".join(out))
    print("debug svg", path)


# --- pcb --------------------------------------------------------------------

def _add_track(board, net, layer, a, b, width=TW):
    if math.hypot(b[0] - a[0], b[1] - a[1]) < 0.01:
        return
    tr = pcbnew.PCB_TRACK(board)
    ka, kb = to_k(*a), to_k(*b)
    tr.SetStart(v2(*ka))
    tr.SetEnd(v2(*kb))
    tr.SetWidth(iu(width))
    tr.SetLayer(layer)
    tr.SetNet(net)
    board.Add(tr)


def _add_via(board, net, x, y):
    via = pcbnew.PCB_VIA(board)
    via.SetPosition(v2(*to_k(x, y)))
    via.SetWidth(iu(VIA_D))
    via.SetDrill(iu(VIA_DRILL))
    via.SetViaType(pcbnew.VIATYPE_THROUGH)
    via.SetNet(net)
    board.Add(via)


def _add_line(board, layer, a, b, width):
    sh = pcbnew.PCB_SHAPE(board)
    sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
    sh.SetStart(v2(*to_k(*a)))
    sh.SetEnd(v2(*to_k(*b)))
    sh.SetLayer(layer)
    sh.SetWidth(iu(width))
    board.Add(sh)


def _add_text(board, layer, text, x, y, angle, size, thick, mirror=False):
    t = pcbnew.PCB_TEXT(board)
    t.SetText(text)
    kx, ky = to_k(x, y)
    t.SetPosition(v2(kx, ky))
    t.SetLayer(layer)
    t.SetTextSize(pcbnew.VECTOR2I(iu(size), iu(size)))
    t.SetTextThickness(iu(thick))
    t.SetHorizJustify(pcbnew.GR_TEXT_H_ALIGN_CENTER)
    t.SetVertJustify(pcbnew.GR_TEXT_V_ALIGN_CENTER)
    # Math angle, then the Y mirror flips the sense of rotation.
    t.SetTextAngle(pcbnew.EDA_ANGLE(-angle, pcbnew.DEGREES_T))
    if mirror:
        t.SetMirrored(True)
    board.Add(t)


def _fp_basics(board, ref, value, attrs):
    fp = pcbnew.FOOTPRINT(board)
    fp.SetReference(ref)
    fp.SetValue(value)
    board.Add(fp)
    fp.SetAttributes(attrs)
    fp.Reference().SetLayer(pcbnew.F_Fab)
    fp.Reference().SetVisible(False)
    fp.Value().SetLayer(pcbnew.F_Fab)
    fp.Value().SetVisible(False)
    return fp


def _courtyard(fp, hx, hy=None):
    # Local rectangle. Drawn before the footprint is moved, so these stay local.
    if hy is None:
        hy = hx
    pts = [(-hx, -hy), (hx, -hy), (hx, hy), (-hx, hy)]
    for i in range(4):
        sh = pcbnew.PCB_SHAPE(fp)
        sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
        sh.SetStart(v2(pts[i][0], pts[i][1]))
        sh.SetEnd(v2(pts[(i + 1) % 4][0], pts[(i + 1) % 4][1]))
        sh.SetLayer(pcbnew.F_CrtYd)
        sh.SetWidth(iu(0.05))
        fp.Add(sh)


def _smd_pad(fp, num, lx, ly, sx, sy, net, paste=True):
    pad = pcbnew.PAD(fp)
    pad.SetNumber(num)
    pad.SetAttribute(pcbnew.PAD_ATTRIB_SMD)
    pad.SetShape(pcbnew.PAD_SHAPE_ROUNDRECT if hasattr(pcbnew, "PAD_SHAPE_ROUNDRECT") else pcbnew.PAD_SHAPE_RECT)
    try:
        pad.SetRoundRectRadiusRatio(0.25)
    except Exception:
        pass
    pad.SetSize(pcbnew.VECTOR2I(iu(sx), iu(sy)))
    if paste:
        pad.SetLayerSet(pad.SMDMask())
    else:
        ls = pcbnew.LSET()
        ls.AddLayer(pcbnew.F_Cu)
        ls.AddLayer(pcbnew.F_Mask)
        pad.SetLayerSet(ls)
    # Footprint-local Y is mirrored relative to math-local Y. lx is along
    # footprint +X (the rotation axis we defined); ly stays 0 for these parts.
    pad.SetFPRelativePosition(v2(lx, -ly))
    fp.Add(pad)
    if net is not None:
        pad.SetNet(net)
    return pad


def _on_gap(gap: float, radius: float, tangent: float) -> tuple[float, float]:
    """Point at `radius`, shifted `tangent` mm counter-clockwise from the gap axis."""
    c, s = math.cos(rad(gap)), math.sin(rad(gap))
    return (radius * c + tangent * (-s), radius * s + tangent * c)


def _title_point(group: dict) -> tuple[float, float]:
    """Button numbers sit on the tab neck, outside the housing and the signal lane.

    The neck past r = 20.45 is only the original ±7.2 mm wide. J6's centre
    is closer to that edge than a label can be, so its text steps inward.
    """
    c, s = math.cos(rad(group["gap"])), math.sin(rad(group["gap"]))
    tangent = -s * group["cx"] + c * group["cy"]
    if group["ref"] == "J6":
        tangent = -5.0
    elif group["ref"] == "J2":
        tangent = 4.0
    # r = 20.9 is outside the housing (~20.0) and inside the debounce-cap
    # pads (~23.2). A label at 22.0 reaches those pads.
    return _on_gap(group["gap"], 20.90, tangent)


def _socket_groups(pads: list[dict]) -> list[dict]:
    """One entry per socket: centre of its pin row, and the silk title."""
    by_ref = {}
    for pad in pads:
        by_ref.setdefault(pad["ref"], []).append(pad)
    groups = []
    for ref, items in by_ref.items():
        cx = sum(p["x"] for p in items) / len(items)
        cy = sum(p["y"] for p in items) / len(items)
        gap = items[0]["gap"]
        if ref == "J6":
            title = "GND"
        else:
            a, b = items[0]["buttons"]
            title = "%d %d" % (a, b)
        groups.append({"ref": ref, "cx": cx, "cy": cy, "gap": gap, "title": title, "pads": items})
    return groups


def _place_jst_sockets(board, model, net):
    groups = {g["ref"]: g for g in _socket_groups(model["header_pads"])}
    for ref, group in groups.items():
        pads = sorted(group["pads"], key=lambda p: p["pin"])
        name = FP_2 if ref == "J6" else FP_4
        value = "B2B-XH-A" if ref == "J6" else "B4B-XH-A"
        fp = pcbnew.FootprintLoad(JST_LIB, name)
        if fp is None:
            raise SystemExit("missing footprint %s" % name)
        board.Add(fp)
        fp.SetReference(ref)
        fp.SetValue(value)
        # The library reference sits on the silk and runs off the narrow tab.
        # Button numbers and the pin-1 mark are drawn separately. Dropping the
        # library id keeps DRC from comparing this edited copy to Connector_JST.
        try:
            fp.SetFPID(pcbnew.LIB_ID())
        except Exception:
            pass
        try:
            fp.SetAttributes(
                pcbnew.FP_THROUGH_HOLE | pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES
            )
        except Exception:
            pass
        origin = pads[0]
        fp.SetPosition(v2(*to_k(origin["x"], origin["y"])))
        # Bottom side: the housing and its silk move to the back. gap+90
        # then puts pin 1 at the counter-clockwise end as seen from the
        # back, and the latch toward the centre hole.
        fp.Flip(fp.GetPosition(), False)
        fp.SetOrientation(pcbnew.EDA_ANGLE(origin["gap"] + 90.0, pcbnew.DEGREES_T))
        for field in (fp.Reference(), fp.Value()):
            field.SetVisible(False)
            field.SetLayer(pcbnew.B_Fab)
        by_num = {p.GetNumber(): p for p in fp.Pads()}
        for pad in pads:
            p = by_num[pad["num"]]
            p.SetNet(net(pad["net"]))
            got = p.GetPosition()
            exp = to_k(pad["x"], pad["y"])
            if abs(pcbnew.ToMM(got.x) - exp[0]) > 0.05 or abs(pcbnew.ToMM(got.y) - exp[1]) > 0.05:
                raise SystemExit(
                    f"{ref} pin {pad['pin']} landed "
                    f"{(round(pcbnew.ToMM(got.x), 2), round(pcbnew.ToMM(got.y), 2))} expected "
                    f"{(round(exp[0], 2), round(exp[1], 2))}"
                )


def write_pcb(model, routed, path: Path):
    board = pcbnew.BOARD()
    nets = {}

    def net(name):
        if name not in nets:
            board.Add(pcbnew.NETINFO_ITEM(board, name))
            nets[name] = board.FindNet(name)
        return nets[name]

    net("GND")
    for n, _ in BUTTONS:
        net("BTN%d" % n)
        net("LED%d" % n)

    # Outline.
    poly = model["poly"]
    for ring in [poly.exterior, *list(poly.interiors)]:
        pts = ring_pts(ring)
        for i in range(len(pts)):
            _add_line(board, pcbnew.Edge_Cuts, pts[i], pts[(i + 1) % len(pts)], 0.05)

    # Switches, resistors, caps.
    for part in model["parts"]:
        n = part["n"]
        ang = part["angle"]
        fp = _fp_basics(
            board, "SW%d" % n, "SW_LED_12mm",
            pcbnew.FP_THROUGH_HOLE | pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES,
        )
        # Graphics are stored footprint-local only if they are added before
        # the footprint is moved. After SetPosition, SetStart is board space.
        _courtyard(fp, 6.0)
        for _i, (a, b) in enumerate(_square(6.0)):
            sh = pcbnew.PCB_SHAPE(fp)
            sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
            sh.SetStart(v2(*a))
            sh.SetEnd(v2(*b))
            sh.SetLayer(pcbnew.F_Fab)
            sh.SetWidth(iu(0.1))
            fp.Add(sh)
        fp.SetPosition(v2(*to_k(*world(ang, 0, 0))))
        fp.SetOrientation(pcbnew.EDA_ANGLE(ang, pcbnew.DEGREES_T))
        for pad in part["pads"]:
            p = pcbnew.PAD(fp)
            p.SetNumber(pad["num"])
            p.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
            p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
            dia = pad["dia"]
            p.SetSize(pcbnew.VECTOR2I(iu(dia), iu(dia)))
            p.SetDrillSize(pcbnew.VECTOR2I(iu(SW_DRILL), iu(SW_DRILL)))
            p.SetLayerSet(p.PTHMask())
            # Math local -> footprint local (negate Y).
            p.SetFPRelativePosition(v2(pad["lx"], -pad["ly"]))
            fp.Add(p)
            p.SetNet(net(pad["net"]))
            # The inner LED pad sits in a pocket between the peg and the
            # button trace. A thermal spoke there lands on a scrap of pour.
            # Solid copper joins that pad to the ground zone on both layers.
            if pad["role"] == "K":
                p.SetZoneConnection(pcbnew.ZONE_CONNECTION_FULL)
            got = p.GetPosition()
            exp = to_k(pad["x"], pad["y"])
            if abs(pcbnew.ToMM(got.x) - exp[0]) > 0.02 or abs(pcbnew.ToMM(got.y) - exp[1]) > 0.02:
                raise SystemExit(
                    f"SW{n} pad {pad['num']} landed {(pcbnew.ToMM(got.x), pcbnew.ToMM(got.y))} "
                    f"expected {exp}"
                )
        for peg in part["pegs"]:
            p = pcbnew.PAD(fp)
            p.SetNumber("")
            p.SetAttribute(pcbnew.PAD_ATTRIB_NPTH)
            p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
            p.SetSize(pcbnew.VECTOR2I(iu(PEG_D), iu(PEG_D)))
            p.SetDrillSize(pcbnew.VECTOR2I(iu(PEG_D), iu(PEG_D)))
            p.SetLayerSet(p.UnplatedHoleMask())
            # pegs are on local X, ly = 0
            lx = PEG_OUT if peg["x"] * math.cos(rad(ang)) + peg["y"] * math.sin(rad(ang)) > BTN_R else PEG_IN
            p.SetFPRelativePosition(v2(lx, 0))
            p.SetLocalClearance(iu(HOLE_CU))
            try:
                p.SetZoneConnection(pcbnew.ZONE_CONNECTION_NONE)
            except Exception:
                pass
            fp.Add(p)

        # Resistor. Courtyard before the move, pads after.
        rf = _fp_basics(board, "R%d" % n, str(RES_OHM), pcbnew.FP_SMD)
        _courtyard(rf, 1.02, 0.68)
        rf.SetPosition(v2(*to_k(*part["r_center"])))
        rf.SetOrientation(pcbnew.EDA_ANGLE(part["orient"], pcbnew.DEGREES_T))
        for pad in part["r_pads"]:
            pd = _smd_pad(rf, pad["num"], pad["lx"], 0.0, R_PAD_SZ[0], R_PAD_SZ[1], net(pad["net"]))
            got = pd.GetPosition()
            exp = to_k(pad["x"], pad["y"])
            if abs(pcbnew.ToMM(got.x) - exp[0]) > 0.03 or abs(pcbnew.ToMM(got.y) - exp[1]) > 0.03:
                raise SystemExit(f"R{n} pad {pad['num']} mismatch")

        # Capacitor, DNP, no paste.
        cf = _fp_basics(
            board, "C%d" % n, "100nF",
            pcbnew.FP_SMD | pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_DNP,
        )
        try:
            cf.SetDNP(True)
        except Exception:
            pass
        _courtyard(cf, 1.02, 0.68)
        cf.SetPosition(v2(*to_k(*part["c_center"])))
        cf.SetOrientation(pcbnew.EDA_ANGLE(part["orient"], pcbnew.DEGREES_T))
        for pad in part["c_pads"]:
            _smd_pad(cf, pad["num"], pad["lx"], 0.0, C_PAD_SZ[0], C_PAD_SZ[1], net(pad["net"]), paste=False)

        # Button number just outside the body, on the outward side.
        # Order is BUTTONS: clockwise from 12 o'clock, matching the printed face.
        # Edit BUTTONS and PAIRS together, then regenerate.
        num_x, num_y = world(ang, 5.4, 7.9)
        label = "10" if n == 10 else str(n)
        _add_text(board, pcbnew.F_SilkS, label, num_x, num_y, ang - 90, 1.0, 0.15)
        if n == 10:
            zx, zy = world(ang, 6.8, 9.2)
            _add_text(board, pcbnew.F_SilkS, "0", zx, zy, ang - 90, 0.9, 0.12)
        # '+' beside the outer LED hole (local +X), clear of the pad and the peg.
        # The body is symmetric; Clark meters the LED and drops the + leg here.
        for layer in (pcbnew.F_SilkS, pcbnew.B_SilkS):
            for a, b in _plus_arms():
                _add_line(board, layer, world(ang, *a), world(ang, *b), 0.18)

    # JST-XH sockets on the bottom. Pin 1 is the CCW end when looking at
    # the back, and the latch faces the centre hole.
    _place_jst_sockets(board, model, net)

    for group in _socket_groups(model["header_pads"]):
        # Button numbers (or GND) on the back silk, so they face the cable.
        sx, sy = _title_point(group)
        ang = group["gap"] + 90.0
        _add_text(board, pcbnew.B_SilkS, group["title"], sx, sy, ang, 0.65, 0.11, mirror=True)

    for fp in board.GetFootprints():
        smd = bool(fp.GetAttributes() & pcbnew.FP_SMD)
        if smd and fp.GetLayer() != pcbnew.F_Cu:
            raise SystemExit("%s is an SMD part on the bottom" % fp.GetReference())
        if fp.GetReference().startswith("J") and fp.GetLayer() != pcbnew.B_Cu:
            raise SystemExit("%s is not on the bottom" % fp.GetReference())

    # 12 o'clock mark, matching the DXF +Y (top pocket). Arrow on the axis,
    # words in the gap so they are not hidden under the 12 o'clock button.
    # Kept inside the 38.2 mm edge so the stroke does not leave the board.
    _add_line(board, pcbnew.F_SilkS, (0.0, 37.15), (0.0, 37.85), 0.15)
    _add_line(board, pcbnew.F_SilkS, (-0.50, 37.50), (0.0, 37.85), 0.15)
    _add_line(board, pcbnew.F_SilkS, (0.50, 37.50), (0.0, 37.85), 0.15)
    top_x = 36.6 * math.cos(rad(108))
    top_y = 36.6 * math.sin(rad(108))
    _add_text(board, pcbnew.F_SilkS, "TOP", top_x, top_y, 18, 1.0, 0.15)

    for m in model["mounts"]:
        mf = _fp_basics(
            board, "MH%d" % m["n"], "M2.5",
            pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES,
        )
        _courtyard(mf, MOUNT_D / 2 + 0.25)
        mf.SetPosition(v2(*to_k(m["x"], m["y"])))
        p = pcbnew.PAD(mf)
        p.SetNumber("")
        p.SetAttribute(pcbnew.PAD_ATTRIB_NPTH)
        p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
        p.SetSize(pcbnew.VECTOR2I(iu(MOUNT_D), iu(MOUNT_D)))
        p.SetDrillSize(pcbnew.VECTOR2I(iu(MOUNT_D), iu(MOUNT_D)))
        p.SetLayerSet(p.UnplatedHoleMask())
        p.SetFPRelativePosition(v2(0, 0))
        p.SetLocalClearance(iu(HOLE_CU))
        try:
            p.SetZoneConnection(pcbnew.ZONE_CONNECTION_NONE)
        except Exception:
            pass
        mf.Add(p)
        for layer in (pcbnew.F_SilkS, pcbnew.B_SilkS):
            _add_circle(board, layer, m["x"], m["y"], MOUNT_SILK_R, 0.15)
        _add_rule_area(board, m["x"], m["y"], MOUNT_KEEP)

    # Tracks and vias.
    for arc in model["arcs"]:
        pts = arc["pts"]
        gnet = net(arc["net"])
        for i in range(len(pts) - 1):
            _add_track(board, gnet, pcbnew.B_Cu, pts[i], pts[i + 1])
    for seg in routed["fcu"]:
        _add_track(board, net(seg["net"]), pcbnew.F_Cu, seg["a"], seg["b"])
    for seg in routed.get("bcu", []):
        _add_track(board, net(seg["net"]), pcbnew.B_Cu, seg["a"], seg["b"])
    for v in routed["vias"]:
        _add_via(board, net(v["net"]), v["x"], v["y"])
    for x, y in routed["stitches"]:
        _add_via(board, net("GND"), x, y)

    # Zones.
    for layer in (pcbnew.F_Cu, pcbnew.B_Cu):
        z = pcbnew.ZONE(board)
        z.SetNet(net("GND"))
        z.SetLayer(layer)
        z.SetFillMode(pcbnew.ZONE_FILL_MODE_POLYGONS)
        z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
        z.SetLocalClearance(iu(0.22))
        z.SetMinThickness(iu(0.20))
        z.SetThermalReliefGap(iu(0.22))
        z.SetThermalReliefSpokeWidth(iu(0.40))
        z.SetHatchStyle(pcbnew.ZONE_BORDER_DISPLAY_STYLE_NO_HATCH if hasattr(pcbnew, "ZONE_BORDER_DISPLAY_STYLE_NO_HATCH") else 0)
        ol = z.Outline()
        ol.NewOutline()
        for x, y in ring_pts(poly.exterior):
            kx, ky = to_k(x, y)
            ol.Append(iu(kx), iu(ky))
        for ring in poly.interiors:
            idx = ol.NewHole()
            hole = ol.Hole(0, idx)
            for x, y in ring_pts(ring):
                kx, ky = to_k(x, y)
                hole.Append(iu(kx), iu(ky))
        board.Add(z)

    _tune_design_rules(board)
    path.parent.mkdir(parents=True, exist_ok=True)
    pcbnew.SaveBoard(str(path), board)
    print("saved", path)


def _add_circle(board, layer, x, y, radius, width):
    sh = pcbnew.PCB_SHAPE(board)
    sh.SetShape(pcbnew.SHAPE_T_CIRCLE)
    cx, cy = to_k(x, y)
    sh.SetCenter(v2(cx, cy))
    # A point on the circle. Y-flip does not change the radius.
    sh.SetEnd(v2(cx + radius, cy))
    sh.SetLayer(layer)
    sh.SetWidth(iu(width))
    board.Add(sh)


def _add_rule_area(board, x, y, radius):
    """Circular no-copper / no-track keepout. The NPTH pad itself is allowed."""
    ra = pcbnew.ZONE(board)
    ra.SetIsRuleArea(True)
    ra.SetDoNotAllowCopperPour(True)
    ra.SetDoNotAllowTracks(True)
    ra.SetDoNotAllowVias(True)
    ra.SetDoNotAllowPads(False)
    ra.SetDoNotAllowFootprints(False)
    try:
        ra.SetLayerSet(pcbnew.LSET.AllCuMask())
    except Exception:
        ra.SetLayer(pcbnew.F_Cu)
    ol = ra.Outline()
    ol.NewOutline()
    for i in range(32):
        a = 2 * math.pi * i / 32
        kx, ky = to_k(x + radius * math.cos(a), y + radius * math.sin(a))
        ol.Append(iu(kx), iu(ky))
    board.Add(ra)


def _square(h):
    pts = [(-h, -h), (h, -h), (h, h), (-h, h)]
    return [(pts[i], pts[(i + 1) % 4]) for i in range(4)]


def _courtyard_pts(fp, pts):
    for i in range(len(pts)):
        sh = pcbnew.PCB_SHAPE(fp)
        sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
        sh.SetStart(v2(*pts[i]))
        sh.SetEnd(v2(*pts[(i + 1) % len(pts)]))
        sh.SetLayer(pcbnew.F_CrtYd)
        sh.SetWidth(iu(0.05))
        fp.Add(sh)


def _tune_design_rules(board):
    ds = board.GetDesignSettings()
    try:
        ds.m_MinClearance = iu(CLR)
        ds.m_TrackMinWidth = iu(0.20)
        ds.m_CopperEdgeClearance = iu(EDGE)
        ds.m_HoleClearance = iu(HOLE_CU)
        ds.m_SilkClearance = iu(0.10)
        ds.m_MinThroughDrill = iu(0.30)
    except Exception as exc:
        print("design rule field skipped", exc)
    try:
        nc = ds.m_NetSettings.GetDefaultNetclass()
        nc.SetClearance(iu(CLR))
        nc.SetTrackWidth(iu(TW))
        nc.SetViaDiameter(iu(VIA_D))
        nc.SetViaDrill(iu(VIA_DRILL))
    except Exception as exc:
        print("netclass skipped", exc)


def fill_zones(path: Path):
    board = pcbnew.LoadBoard(str(path))
    filler = pcbnew.ZONE_FILLER(board)
    ok = filler.Fill(board.Zones())
    print("zone fill", ok)
    for z in board.Zones():
        try:
            area = z.CalculateFilledArea()
        except Exception:
            area = -1
        print(f"  filled raw area {area}")
    pcbnew.SaveBoard(str(path), board)


# --- schematic --------------------------------------------------------------

def _uid() -> str:
    return str(uuid.uuid4())


def write_schematic(path: Path, sym_uuids: dict):
    """A flat, label-connected schematic. Coordinates are KiCad Y-down."""
    u = _uid
    root = SHEET_UUID

    def prop(name, value, x, y, hide=False, size=1.27):
        hide_s = "\n\t\t\t\t(hide yes)" if hide else ""
        return f"""\t\t(property "{name}" "{value}"
\t\t\t(at {x} {y} 0)
\t\t\t(effects
\t\t\t\t(font
\t\t\t\t\t(size {size} {size})
\t\t\t\t){hide_s}
\t\t\t)
\t\t)"""

    def pin(num, name, x, y, ang, etype="passive"):
        return f"""\t\t\t(pin {etype} line
\t\t\t\t(at {x} {y} {ang})
\t\t\t\t(length 2.54)
\t\t\t\t(name "{name}" (effects (font (size 1.27 1.27))))
\t\t\t\t(number "{num}" (effects (font (size 1.27 1.27))))
\t\t\t)"""

    libs = []
    libs.append(f"""\t(symbol "dial-board:SW_LED"
\t\t(pin_names (offset 1.016))
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "SW", 0, -12.7)}
{prop("Value", "SW_LED", 0, 12.7)}
{prop("Footprint", "dial-board:SW_LED_12mm_peg", 0, 0, True)}
{prop("Datasheet", "https://www.amazon.com/dp/B0F2P86CCR", 0, 0, True)}
\t\t(symbol "SW_LED_0_1"
\t\t\t(rectangle (start -7.62 -5.08) (end 7.62 5.08)
\t\t\t\t(stroke (width 0.254) (type default))
\t\t\t\t(fill (type none))
\t\t\t)
\t\t)
\t\t(symbol "SW_LED_1_1"
{pin("1", "BTN", 0, -10.16, 90)}
{pin("2", "GND", 0, 10.16, 270)}
{pin("3", "A", 10.16, -2.54, 0)}
{pin("4", "K", 10.16, 2.54, 0)}
\t\t)
\t)""")
    libs.append(f"""\t(symbol "dial-board:R"
\t\t(pin_names (offset 0) hide)
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "R", 2.54, 0)}
{prop("Value", str(RES_OHM), -2.54, 0)}
{prop("Footprint", "dial-board:R_0805", 0, 0, True)}
{prop("Datasheet", "~", 0, 0, True)}
\t\t(symbol "R_0_1"
\t\t\t(rectangle (start -1.016 -2.54) (end 1.016 2.54)
\t\t\t\t(stroke (width 0.254) (type default))
\t\t\t\t(fill (type none))
\t\t\t)
\t\t)
\t\t(symbol "R_1_1"
{pin("1", "~", 0, -3.81, 90)}
{pin("2", "~", 0, 3.81, 270)}
\t\t)
\t)""")
    libs.append(f"""\t(symbol "dial-board:C"
\t\t(pin_names (offset 0) hide)
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "C", 2.54, 0)}
{prop("Value", "100nF", -2.54, 0)}
{prop("Footprint", "dial-board:C_0805", 0, 0, True)}
{prop("Datasheet", "~", 0, 0, True)}
\t\t(symbol "C_0_1"
\t\t\t(polyline (pts (xy -1.524 -0.508) (xy 1.524 -0.508))
\t\t\t\t(stroke (width 0.254) (type default)) (fill (type none)))
\t\t\t(polyline (pts (xy -1.524 0.508) (xy 1.524 0.508))
\t\t\t\t(stroke (width 0.254) (type default)) (fill (type none)))
\t\t)
\t\t(symbol "C_1_1"
{pin("1", "~", 0, -3.81, 90)}
{pin("2", "~", 0, 3.81, 270)}
\t\t)
\t)""")
    def jst_symbol(lib_id, value, footprint, npins):
        pins = [pin(str(n), str(n), 0, (n - 1) * 2.54, 180) for n in range(1, npins + 1)]
        top = (npins - 1) * 2.54 + 1.27
        return f"""\t(symbol "{lib_id}"
\t\t(pin_names (offset 1.016) hide)
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "J", 5.08, -2.54)}
{prop("Value", value, 7.62, top - 1)}
{prop("Footprint", footprint, 0, 0, True)}
{prop("Datasheet", "http://www.jst-mfg.com/product/pdf/eng/eXH.pdf", 0, 0, True)}
\t\t(symbol "{lib_id.split(':')[1]}_0_1"
\t\t\t(rectangle (start 0 -1.27) (end 5.08 {top})
\t\t\t\t(stroke (width 0.254) (type default))
\t\t\t\t(fill (type background))
\t\t\t)
\t\t)
\t\t(symbol "{lib_id.split(':')[1]}_1_1"
{chr(10).join(pins)}
\t\t)
\t)"""

    libs.append(jst_symbol(
        "dial-board:J4", "B4B-XH-A",
        "Connector_JST:JST_XH_B4B-XH-A_1x04_P2.50mm_Vertical", 4,
    ))
    libs.append(jst_symbol(
        "dial-board:J2P", "B2B-XH-A",
        "Connector_JST:JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical", 2,
    ))
    libs.append(f"""\t(symbol "dial-board:GND"
\t\t(power)
\t\t(pin_names (offset 0))
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "#PWR", 0, 5, True)}
{prop("Value", "GND", 0, 3.5)}
{prop("Footprint", "", 0, 0, True)}
{prop("Datasheet", "", 0, 0, True)}
\t\t(symbol "GND_0_1"
\t\t\t(polyline (pts (xy 0 0) (xy 0 1.27) (xy 1.27 1.27) (xy 0 2.54) (xy -1.27 1.27) (xy 0 1.27))
\t\t\t\t(stroke (width 0) (type default)) (fill (type none)))
\t\t)
\t\t(symbol "GND_1_1"
\t\t\t(pin power_in line (at 0 0 270) (length 0) hide
\t\t\t\t(name "GND" (effects (font (size 1.27 1.27))))
\t\t\t\t(number "1" (effects (font (size 1.27 1.27))))
\t\t\t)
\t\t)
\t)""")
    libs.append(f"""\t(symbol "dial-board:PWR_FLAG"
\t\t(power)
\t\t(pin_names (offset 0) hide)
\t\t(exclude_from_sim no)
\t\t(in_bom no)
\t\t(on_board yes)
{prop("Reference", "#FLG", 0, 5, True)}
{prop("Value", "PWR_FLAG", 0, 3.8)}
{prop("Footprint", "", 0, 0, True)}
{prop("Datasheet", "~", 0, 0, True)}
\t\t(symbol "PWR_FLAG_0_1"
\t\t\t(pin power_out line (at 0 0 90) (length 0)
\t\t\t\t(name "pwr" (effects (font (size 1.27 1.27))))
\t\t\t\t(number "1" (effects (font (size 1.27 1.27))))
\t\t\t)
\t\t)
\t\t(symbol "PWR_FLAG_1_1"
\t\t\t(polyline (pts (xy 0 0) (xy 0 1.27) (xy -1.016 1.905) (xy 0 2.54) (xy 1.016 1.905) (xy 0 1.27))
\t\t\t\t(stroke (width 0) (type default)) (fill (type none)))
\t\t)
\t)""")

    body = []
    wires = []

    def wire(x1, y1, x2, y2):
        x1, y1, x2, y2 = (round(float(v), 2) for v in (x1, y1, x2, y2))
        wires.append(f"""\t(wire
\t\t(pts (xy {x1} {y1}) (xy {x2} {y2}))
\t\t(stroke (width 0) (type default))
\t\t(uuid "{u()}")
\t)""")

    def label(name, x, y):
        x, y = round(float(x), 2), round(float(y), 2)
        wires.append(f"""\t(label "{name}"
\t\t(at {x} {y} 0)
\t\t(effects (font (size 1.27 1.27)) (justify left bottom))
\t\t(uuid "{u()}")
\t)""")

    def inst(lib_id, ref, value, x, y, su, dnp=False, footprint=""):
        x, y = round(float(x), 2), round(float(y), 2)
        dnp_s = "yes" if dnp else "no"
        fp_line = ""
        if footprint:
            fp_line = "\n" + prop("Footprint", footprint, x, y, True).replace("\t\t(property", "\t\t(property", 1)
        # properties inside an instance use one less indent level than lib props.
        return f"""\t(symbol
\t\t(lib_id "{lib_id}")
\t\t(at {x} {y} 0)
\t\t(unit 1)
\t\t(exclude_from_sim no)
\t\t(in_bom {"no" if dnp else "yes"})
\t\t(on_board yes)
\t\t(dnp {dnp_s})
\t\t(uuid "{su}")
\t\t(property "Reference" "{ref}"
\t\t\t(at {x} {round(y - 2.54, 2)} 0)
\t\t\t(effects (font (size 1.27 1.27)))
\t\t)
\t\t(property "Value" "{value}"
\t\t\t(at {x} {round(y + 2.54, 2)} 0)
\t\t\t(effects (font (size 1.27 1.27)))
\t\t)
\t\t(property "Footprint" "{footprint}"
\t\t\t(at {x} {y} 0)
\t\t\t(effects (font (size 1.27 1.27)) (hide yes))
\t\t)
\t\t(property "Datasheet" "~"
\t\t\t(at {x} {y} 0)
\t\t\t(effects (font (size 1.27 1.27)) (hide yes))
\t\t)
\t\t(instances
\t\t\t(project "dial-board"
\t\t\t\t(path "/{root}"
\t\t\t\t\t(reference "{ref}")
\t\t\t\t\t(unit 1)
\t\t\t\t)
\t\t\t)
\t\t)
\t)"""

    gnd_n = 1

    def gnd_at(x, y):
        nonlocal gnd_n
        su = _uid()
        sym_uuids[f"GND{gnd_n}"] = su
        gnd_n += 1
        body.append(inst("dial-board:GND", f"#PWR0{gnd_n:02d}", "GND", x, y, su, footprint=""))
        # Power symbol pin is at the origin, so it sits on (x, y).

    # Symbol coordinates are Y-up. A placed symbol flips that, so a pin at
    # symbol (px, py) lands at (inst_x + px, inst_y - py).
    for i, (n, _ang) in enumerate(BUTTONS):
        col = 30.0 + i * 40.0
        sy = 60.0
        body.append(inst("dial-board:SW_LED", f"SW{n}", "SW_LED_12mm", col, sy, sym_uuids[f"SW{n}"],
                         footprint="dial-board:SW_LED_12mm_peg"))
        # BTN pin is symbol (0, -10.16) -> schematic y = sy+10.16
        wire(col, sy + 10.16, col, sy + 15.24)
        label(f"BTN{n}", col, sy + 15.24)
        # GND pin is symbol (0, +10.16)
        wire(col, sy - 10.16, col, sy - 15.24)
        gnd_at(col, sy - 15.24)
        # Cathode is symbol (10.16, +2.54)
        wire(col + 10.16, sy - 2.54, col + 15.24, sy - 2.54)
        gnd_at(col + 15.24, sy - 2.54)
        # Anode is symbol (10.16, -2.54) -> y = sy+2.54, into resistor pin 1.
        # Resistor pin 1 is symbol (0, -3.81), so inst_y + 3.81 = sy+2.54.
        rx = col + 22.86
        ry = sy - 1.27
        wire(col + 10.16, sy + 2.54, rx, sy + 2.54)
        body.append(inst("dial-board:R", f"R{n}", str(RES_OHM), rx, ry, sym_uuids[f"R{n}"],
                         footprint="dial-board:R_0805"))
        # Resistor pin 2 is symbol (0, +3.81) -> y = ry-3.81
        wire(rx, ry - 3.81, rx, ry - 8.89)
        label(f"LED{n}", rx, ry - 8.89)
        # Cap. Pin 1 symbol (0, -3.81) is the BTN side.
        cx, cy = col - 15.24, sy
        body.append(inst("dial-board:C", f"C{n}", "100nF", cx, cy, sym_uuids[f"C{n}"],
                         dnp=True, footprint="dial-board:C_0805"))
        wire(cx, cy + 3.81, cx, cy + 8.89)
        label(f"BTN{n}", cx, cy + 8.89)
        wire(cx, cy - 3.81, cx, cy - 8.89)
        gnd_at(cx, cy - 8.89)

    # Socket pin k is at symbol y = (k-1)*2.54, which lands above the origin.
    for i, (a, b, _gap, ref) in enumerate(PAIRS):
        jx = 460.0 + i * 40.0
        jy = 80.0
        body.append(inst("dial-board:J4", ref, "B4B-XH-A", jx, jy, sym_uuids[ref],
                         footprint="Connector_JST:JST_XH_B4B-XH-A_1x04_P2.50mm_Vertical"))
        # Pin 1 is the back-view CCW end: the face-clockwise button of the pair.
        for pin_n, name in enumerate(("BTN%d" % b, "LED%d" % b, "LED%d" % a, "BTN%d" % a)):
            y = jy - pin_n * 2.54
            wire(jx, y, jx - 15.24, y)
            label(name, jx - 15.24, y)
    jx, jy = 460.0 + 5 * 40.0, 80.0
    body.append(inst("dial-board:J2P", "J6", "B2B-XH-A", jx, jy, sym_uuids["J6"],
                     footprint="Connector_JST:JST_XH_B2B-XH-A_1x02_P2.50mm_Vertical"))
    for pin_n in range(2):
        y = jy - pin_n * 2.54
        wire(jx, y, jx - 15.24, y)
        gnd_at(jx - 15.24, y)

    # One power flag so ERC sees a driver on GND.
    body.append(inst("dial-board:PWR_FLAG", "#FLG01", "PWR_FLAG", 20.0, 90.0, sym_uuids["FLG"],
                     footprint=""))
    wire(20.0, 90.0, 20.0, 97.0)
    gnd_at(20.0, 97.0)

    note = (
        "SZBUHNA meter: each switch leg is shorted to the leg 12.5 mm across the body. "
        "The contact closes between the 5 mm neighbours only when pressed. "
        "Pad 1 (both legs) is BTN, pad 2 (both legs) is GND. "
        f"LED is white; series resistor is {RES_OHM} ohm. "
        "Silk + marks the resistor-side LED hole. "
        "Meter each LED and fit its + leg in that hole; the switch works either way."
    )
    wires.append(f"""\t(text "{note}"
\t\t(at 25.4 110 0)
\t\t(effects (font (size 1.27 1.27)))
\t\t(uuid "{u()}")
\t)""")

    text = f"""(kicad_sch
\t(version 20231120)
\t(generator "gen_dial_board")
\t(generator_version "8.0")
\t(uuid "{root}")
\t(paper "A1")
\t(title_block
\t\t(title "kid-phone dial board")
\t\t(date "2026-11-09")
\t\t(rev "A")
\t\t(comment 1 "10 white-LED buttons, 100 ohm, five JST-XH 4-pin sockets plus one 2-pin ground")
\t\t(comment 2 "Silk + is the resistor-side LED hole; meter the LED before soldering")
\t)
\t(lib_symbols
{chr(10).join(libs)}
\t)
{chr(10).join(body)}
{chr(10).join(wires)}
\t(sheet_instances
\t\t(path "/"
\t\t\t(page "1")
\t\t)
\t)
)
"""
    path.write_text(text)
    print("schematic", path)


def write_project(path: Path):
    # Compact but complete enough for kicad-cli DRC to honour netclass clearance.
    path.write_text(r'''{
  "board": {
    "design_settings": {
      "defaults": { "board_outline_line_width": 0.05 },
      "meta": { "version": 2 },
      "rule_severities": {
        "annular_width": "error",
        "clearance": "error",
        "copper_edge_clearance": "error",
        "courtyards_overlap": "error",
        "drill_out_of_range": "error",
        "hole_clearance": "error",
        "hole_to_hole": "error",
        "silk_over_copper": "warning",
        "silk_edge_clearance": "warning",
        "starved_thermal": "warning",
        "text_height": "warning",
        "text_thickness": "warning",
        "track_width": "error",
        "tracks_crossing": "error",
        "unconnected_items": "error",
        "via_dangling": "warning"
      },
      "rules": {
        "max_error": 0.005,
        "min_clearance": 0.2,
        "min_copper_edge_clearance": 0.5,
        "min_hole_clearance": 0.2,
        "min_hole_to_hole": 0.25,
        "min_resolved_spokes": 2,
        "min_silk_clearance": 0.0,
        "min_text_height": 0.4,
        "min_text_thickness": 0.08,
        "min_through_hole_diameter": 0.3,
        "min_track_width": 0.2,
        "min_via_annular_width": 0.1,
        "min_via_diameter": 0.5,
        "solder_mask_to_copper_clearance": 0.0
      }
    }
  },
  "erc": {
    "meta": { "version": 0 },
    "rule_severities": {
      "endpoint_off_grid": "ignore",
      "pin_to_pin": "ignore"
    }
  },
  "meta": { "filename": "dial-board.kicad_pro", "version": 1 },
  "net_settings": {
    "classes": [
      {
        "name": "Default",
        "clearance": 0.2,
        "track_width": 0.25,
        "via_diameter": 0.6,
        "via_drill": 0.3,
        "diff_pair_gap": 0.25,
        "diff_pair_width": 0.2,
        "diff_pair_via_gap": 0.25,
        "microvia_diameter": 0.3,
        "microvia_drill": 0.1,
        "wire_width": 6.0,
        "bus_width": 12.0,
        "line_style": 0
      }
    ],
    "meta": { "version": 3 },
    "netclass_patterns": []
  },
  "sheets": [],
  "text_variables": {}
}
''')


def write_tables(path: Path):
    rows = []
    for pad in header_pin_table():
        if pad["ref"] == "J6":
            signal, gpio = "ground", "GND"
            serves = "all buttons"
        elif pad["net"].startswith("BTN"):
            n = int(pad["net"][3:])
            signal, gpio = "button (to GND)", BTN_GPIO[n]
            a, b = pad["buttons"]
            serves = "%d and %d" % (a, b)
        else:
            n = int(pad["net"][3:])
            signal, gpio = "LED anode (GPIO high)", LED_GPIO[n]
            a, b = pad["buttons"]
            serves = "%d and %d" % (a, b)
        rows.append({
            "header": pad["ref"],
            "header_pin": pad["pin"],
            "silk": pad["label"],
            "net": pad["net"],
            "signal": signal,
            "esp32_gpio": gpio,
            "serves": serves,
            "x_mm": round(pad["x"], 2),
            "y_mm": round(pad["y"], 2),
        })
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    print("wiring", path)


# UNI-ROYAL 0805W8F1000T5E. JLCPCB basic library, economic and standard PCBA.
# Checked against JLCPCB's parts list, November 2026.
LCSC_100R = "C17408"


def write_bom(path: Path):
    """JLCPCB assembly BOM. Only the ten resistors are machine-placed."""
    path.parent.mkdir(parents=True, exist_ok=True)
    with path.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Comment", "Designator", "Footprint", "LCSC Part #"])
        w.writerow([
            f"{RES_OHM}Ω 1% 0805",
            ",".join("R%d" % n for n, _ in BUTTONS),
            "0805",
            LCSC_100R,
        ])


def write_parts(path: Path):
    """Shopping list. Assembly does not use this file."""
    path.parent.mkdir(parents=True, exist_ok=True)
    rows = [
        ["SW1-SW10", "10", "12x12 mm 6-pin illuminated tactile, white LED, SZBUHNA / Amazon B0F2P86CCR",
         "hand solder", "",
         "Metered: each leg is shorted to the leg 12.5 mm across the body; "
         "the switch closes between the 5 mm neighbours only when pressed. "
         "Both legs of each 12.5 mm pair are tied to the same net, so the switch works either way. "
         "Before soldering, meter each LED on the diode setting and orient the part so the + leg goes in the silk + hole (the hole on the resistor side)."],
        ["R1-R10", "10", f"{RES_OHM} ohm 1% 0805", "JLCPCB economic PCBA, top side", LCSC_100R,
         "UNI-ROYAL 0805W8F1000T5E. Basic library, so economic assembly applies. "
         "This is the only line in fab/dial-board-bom.csv."],
        ["R alt", "10", "220 ohm 1% 0805", "substitute, do not fit both", "",
         "Not fitted. Use instead of 100 ohm if the LEDs are changed to red or green, and pick a basic-library 0805."],
        ["C1-C10", "10", "100 nF 0805", "do not place", "",
         "Debounce capacitors, DNP. Not in the assembly BOM or CPL. Firmware already uses internal pull-ups."],
        ["J1-J5", "5", "JST XH B4B-XH-A vertical 4-pin socket, 2.50 mm, through-hole", "hand solder, bottom", "",
         "On the back of the board, inside the phone. Looking at that side with 12 o'clock up, "
         "pin 1 is the counter-clockwise end: button, LED, LED, button. "
         "The latch faces the centre hole so the housing stays on the tab. About 10 mm tall, off the bottom."],
        ["J6", "1", "JST XH B2B-XH-A vertical 2-pin socket, 2.50 mm, through-hole", "hand solder, bottom", "",
         "Shared ground, on the back. Both pins are GND. Sits on the J2 tab, clockwise of J2 when you look at the face. "
         "The ground pour joins every switch and LED cathode to these two pins."],
        ["housings", "5 + 1", "JST XHP-4 (qty 5) and XHP-2 (qty 1)", "crimp, not soldered to the board", "",
         "Clark crimps these. One XHP-4 per button pair, one XHP-2 for ground."],
        ["contacts", "22", "JST SXH-001T-P0.6", "crimp", "",
         "20 for the five 4-pin plugs plus 2 for the ground plug. "
         "The other end of each wire is a Dupont female for the ESP32."],
        ["MH1-MH5", "5", "M2.5 screw, 2.7 mm clearance hole (M2 also fits)", "case hardware", "",
         "NPTH. 5 mm diameter keepout. Screw length depends on the printed posts."],
    ]
    with path.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Designators", "Qty", "Value", "Fit", "LCSC", "Note"])
        w.writerows(rows)


# --- fab, stl, plots --------------------------------------------------------

def run(cmd: list[str]):
    print("+", " ".join(cmd))
    subprocess.check_call(cmd)


def export_fab(pcb: Path):
    gerber = ROOT / "fab" / "gerber"
    if gerber.exists():
        shutil.rmtree(gerber)
    gerber.mkdir(parents=True)
    run([
        "kicad-cli", "pcb", "export", "gerbers",
        "-o", str(gerber),
        "--layers", "F.Cu,B.Cu,F.SilkS,B.SilkS,F.Mask,B.Mask,F.Paste,B.Paste,Edge.Cuts",
        str(pcb),
    ])
    run([
        "kicad-cli", "pcb", "export", "drill",
        "-o", str(gerber),
        "--format", "excellon",
        "--excellon-separate-th",
        "--generate-map",
        "--map-format", "gerberx2",
        str(pcb),
    ])
    zip_path = ROOT / "fab" / "dial-board-gerbers.zip"
    if zip_path.exists():
        zip_path.unlink()
    run(["zip", "-j", str(zip_path), *[str(p) for p in sorted(gerber.iterdir())]])
    pos = ROOT / "fab" / "dial-board-pos.csv"
    run([
        "kicad-cli", "pcb", "export", "pos",
        "--format", "csv", "--units", "mm", "--side", "front",
        "-o", str(pos), str(pcb),
    ])
    write_jlc_cpl(pos, ROOT / "fab" / "dial-board-cpl.csv")


def write_jlc_cpl(pos_path: Path, cpl_path: Path):
    """JLCPCB centroid file for the ten resistors.

    KiCad's position export already uses the same Y-up numbers as the
    Fabrication Toolkit JLCPCB recommends: Mid Y is the negation of the
    board's Y-down coordinate, and Rotation is the footprint angle.
    An 0805 is pads-along-X at 0°, which is how JLCPCB draws that package,
    so the angle is used as exported. 180° is the same part.
    """
    rows = []
    with pos_path.open(newline="") as f:
        for rec in csv.DictReader(f):
            ref = rec["Ref"].strip('"')
            if not ref.startswith("R") or ref.startswith("REF"):
                continue
            rot = float(rec["Rot"]) % 360.0
            rows.append({
                "Designator": ref,
                "Mid X": f"{float(rec['PosX']):.4f}",
                "Mid Y": f"{float(rec['PosY']):.4f}",
                "Layer": "Top" if rec["Side"].strip().lower() == "top" else "Bottom",
                "Rotation": f"{rot:.0f}" if abs(rot - round(rot)) < 1e-6 else f"{rot:.1f}",
            })
    rows.sort(key=lambda r: int(r["Designator"][1:]))
    if len(rows) != 10:
        raise SystemExit(f"CPL has {len(rows)} resistors, expected 10")
    with cpl_path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=["Designator", "Mid X", "Mid Y", "Layer", "Rotation"])
        w.writeheader()
        w.writerows(rows)
    print("cpl", cpl_path, "rows", len(rows))


def export_plots(pcb: Path):
    img = ROOT / "images"
    img.mkdir(parents=True, exist_ok=True)
    top_svg = img / "dial-board-top.svg"
    bot_svg = img / "dial-board-bottom.svg"
    run([
        "kicad-cli", "pcb", "export", "svg",
        "-o", str(top_svg),
        "--layers", "F.Cu,F.SilkS,F.Mask,Edge.Cuts",
        "--page-size-mode", "2",
        "--exclude-drawing-sheet",
        str(pcb),
    ])
    run([
        "kicad-cli", "pcb", "export", "svg",
        "-o", str(bot_svg),
        "--layers", "B.Cu,B.SilkS,B.Mask,Edge.Cuts",
        "--page-size-mode", "2",
        "--exclude-drawing-sheet",
        "--mirror",
        str(pcb),
    ])
    render = ROOT / "renders"
    render.mkdir(parents=True, exist_ok=True)
    top_png = render / "dial-board-top.png"
    bot_png = render / "dial-board-bottom.png"
    svg_to_png(top_svg, top_png)
    svg_to_png(bot_svg, bot_png)
    ART.mkdir(parents=True, exist_ok=True)
    for src in (top_png, bot_png):
        shutil.copy(src, ART / src.name)


def svg_to_png(svg: Path, png: Path, width=1600):
    if shutil.which("rsvg-convert"):
        run(["rsvg-convert", "-w", str(width), "-o", str(png), str(svg)])
        return
    try:
        import cairosvg
        cairosvg.svg2png(url=str(svg), write_to=str(png), output_width=width)
        return
    except Exception:
        pass
    # Last resort.
    subprocess.check_call([
        "python3", "-m", "pip", "install", "--user", "cairosvg",
    ])
    import cairosvg
    cairosvg.svg2png(url=str(svg), write_to=str(png), output_width=width)


def export_stl(model, routed, path: Path):
    poly = model["poly"]
    holes = []
    for part in model["parts"]:
        for pad in part["pads"]:
            holes.append((pad["x"], pad["y"], (pad["drill"] + 0.2) / 2))
        for peg in part["pegs"]:
            holes.append((peg["x"], peg["y"], peg["drill"] / 2))  # no extra tolerance
        for pad in part["r_pads"] + part["c_pads"]:
            pass
    for pad in model["header_pads"]:
        holes.append((pad["x"], pad["y"], (pad["drill"] + 0.2) / 2))
    for m in model["mounts"]:
        # +0.2 mm print tolerance, same as the other drills. Pegs are the exception.
        holes.append((m["x"], m["y"], (m["drill"] + 0.2) / 2))
    for v in routed["vias"]:
        holes.append((v["x"], v["y"], (VIA_DRILL + 0.2) / 2))
    for x, y in routed["stitches"]:
        holes.append((x, y, (VIA_DRILL + 0.2) / 2))
    disks = [Point(x, y).buffer(r, resolution=12) for x, y, r in holes]
    solid = poly.difference(unary_union(disks))
    if solid.geom_type == "MultiPolygon":
        solid = max(solid.geoms, key=lambda g: g.area)
    tris = [t for t in triangulate(solid) if solid.contains(t.representative_point())]
    print(f"stl triangles {len(tris)} holes {len(holes)} area {solid.area:.1f}")
    path.parent.mkdir(parents=True, exist_ok=True)
    _write_extruded_stl(path, tris, solid, 1.6)


def _write_extruded_stl(path: Path, tris, poly: Polygon, thickness: float):
    import struct
    faces = []

    def add(a, b, c):
        ux, uy, uz = (b[0] - a[0], b[1] - a[1], b[2] - a[2])
        vx, vy, vz = (c[0] - a[0], c[1] - a[1], c[2] - a[2])
        nx = uy * vz - uz * vy
        ny = uz * vx - ux * vz
        nz = ux * vy - uy * vx
        norm = math.sqrt(nx * nx + ny * ny + nz * nz) or 1.0
        faces.append((nx / norm, ny / norm, nz / norm, a, b, c))

    for t in tris:
        (x1, y1), (x2, y2), (x3, y3) = t.exterior.coords[:3]
        # Top, normal +Z. Shapely triangles are CCW in Y-up, which is +Z.
        add((x1, y1, thickness), (x2, y2, thickness), (x3, y3, thickness))
        add((x1, y1, 0.0), (x3, y3, 0.0), (x2, y2, 0.0))

    def walls(ring, thickness):
        pts = ring_pts(ring)
        for i in range(len(pts)):
            x1, y1 = pts[i]
            x2, y2 = pts[(i + 1) % len(pts)]
            add((x1, y1, 0), (x2, y2, 0), (x2, y2, thickness))
            add((x1, y1, 0), (x2, y2, thickness), (x1, y1, thickness))

    # Exterior is CCW. Walking it, material is on the left, so the wall
    # winding above points outward if we go (bottom a, bottom b, top b).
    walls(poly.exterior, thickness)
    for hole in poly.interiors:
        # Interiors are CW, which already has material on the left.
        walls(hole, thickness)

    with path.open("wb") as f:
        f.write(b"kid-phone dial-board fit test".ljust(80, b"\0"))
        f.write(struct.pack("<I", len(faces)))
        for nx, ny, nz, a, b, c in faces:
            f.write(struct.pack(
                "<12fH",
                nx, ny, nz,
                a[0], a[1], a[2],
                b[0], b[1], b[2],
                c[0], c[1], c[2],
                0,
            ))
    print("stl", path, "faces", len(faces))


def write_sym_lib(path: Path):
    # The schematic embeds its symbols. This file is what the symbol table points at
    # so the editor can place another switch later. It is a copy of the embedded lib.
    text = (ROOT / "dial-board.kicad_sch").read_text()
    start = text.index("(lib_symbols")
    # naive matching
    depth = 0
    end = start
    for i, ch in enumerate(text[start:], start):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth == 0:
                end = i + 1
                break
    body = text[start:end]
    body = body.replace('(symbol "dial-board:', '(symbol "', 1) if False else body
    # Strip the lib id prefix inside the embedded section.
    body = body.replace('(symbol "dial-board:', '(symbol "')
    path.write_text(f'(kicad_symbol_lib (version 20231120) (generator "gen_dial_board")\n{body[len("(lib_symbols"):-1]}\n)\n')


def write_fp_table():
    (ROOT / "fp-lib-table").write_text(
        '(fp_lib_table\n'
        '  (version 7)\n'
        '  (lib (name "dial-board")(type "KiCad")(uri "${KIPRJMOD}/dial-board.pretty")(options "")(descr "Dial board footprints"))\n'
        ')\n'
    )
    (ROOT / "sym-lib-table").write_text(
        '(sym_lib_table\n'
        '  (version 7)\n'
        '  (lib (name "dial-board")(type "KiCad")(uri "${KIPRJMOD}/sym/dial-board.kicad_sym")(options "")(descr "Dial board symbols"))\n'
        ')\n'
    )


def _plus_arms():
    """Silk '+' beside the outer LED hole. Local millimetres."""
    cx, cy, h = 7.55, 1.55, 0.80
    return [((cx - h, cy), (cx + h, cy)), ((cx, cy - h), (cx, cy + h))]


def _assert_metered_switch():
    """12.5 mm pairs are the internal shorts; 5 mm pairs are the contact.

    Net assignment is unchanged: the always-joined legs are the 12.5 mm
    pair. The footprint is rotated so those pairs lie perpendicular to the
    LED pins, and the LED pins share the peg axis.
    """
    pads = switch_pads(0.0)["pads"]
    by_num = {}
    for pad in pads:
        by_num.setdefault(pad["num"], []).append(pad)
    for num, role in (("1", "BTN"), ("2", "GND")):
        a, b = by_num[num]
        dist = math.hypot(a["lx"] - b["lx"], a["ly"] - b["ly"])
        if abs(dist - 12.5) > 0.05 or a["role"] != role or b["role"] != role:
            raise SystemExit(f"pad {num} is not a 12.5 mm {role} pair ({dist:.2f} mm)")
        if abs(a["lx"] - b["lx"]) > 0.05:
            raise SystemExit(f"pad {num} joined pair is not perpendicular to the LED axis")
    for ly in (-6.25, 6.25):
        pair = [p for p in pads if abs(p["ly"] - ly) < 0.01 and p["num"] in ("1", "2")]
        if len(pair) != 2:
            raise SystemExit(f"expected two switch legs at ly={ly}")
        dist = abs(pair[0]["lx"] - pair[1]["lx"])
        if abs(dist - 5.0) > 0.05 or pair[0]["role"] == pair[1]["role"]:
            raise SystemExit(f"5 mm neighbours at y={ly} are not the switch contact")
    for role, lx in (("A", 6.25), ("K", -6.25)):
        led = next(p for p in pads if p["role"] == role)
        if abs(led["ly"]) > 0.01 or abs(led["lx"] - lx) > 0.01:
            raise SystemExit(f"LED {role} is not on the peg axis")
        peg_lx = PEG_OUT if lx > 0 else PEG_IN
        gap = abs(lx - peg_lx)
        if abs(gap - 2.15) > 0.02:
            raise SystemExit(f"LED {role} is {gap:.2f} mm from its peg, want 2.15")


def _samples(a, b, step=0.12):
    ax, ay = a
    bx, by = b
    length = math.hypot(bx - ax, by - ay)
    n = max(1, int(math.ceil(length / step)))
    for i in range(n + 1):
        t = i / n
        yield (ax + (bx - ax) * t, ay + (by - ay) * t)


def audit_geometry(model, routed):
    """Copper stays 0.5 mm off the edge and out of every hole. Silk stays off the holes."""
    poly = model["poly"]
    pegs = [(p["x"], p["y"], p["r"]) for part in model["parts"] for p in part["pegs"]]
    holes = [(m["x"], m["y"], m["r"], "MH%d" % m["n"]) for m in model["mounts"]]
    holes += [(x, y, r, "peg") for x, y, r in pegs]
    copper = []
    for part in model["parts"]:
        for pad in part["pads"] + part["r_pads"] + part["c_pads"]:
            copper.append((pad["x"], pad["y"], pad["r"], pad["net"]))
    for pad in model["header_pads"]:
        copper.append((pad["x"], pad["y"], pad["r"], "J1." + pad["label"]))
    for seg in routed["fcu"] + routed.get("bcu", []):
        for x, y in _samples(seg["a"], seg["b"]):
            copper.append((x, y, TW / 2, seg["net"]))
    for arc in model["arcs"]:
        pts = arc["pts"]
        for i in range(len(pts) - 1):
            for x, y in _samples(pts[i], pts[i + 1]):
                copper.append((x, y, TW / 2, arc["net"]))
    for via in routed["vias"]:
        copper.append((via["x"], via["y"], VIA_R, via["net"]))
    for x, y in routed["stitches"]:
        copper.append((x, y, VIA_R, "GND"))

    problems = []
    min_edge = 99.0
    min_mount = 99.0
    for x, y, r, what in copper:
        p = Point(x, y)
        if not poly.buffer(0.02).contains(p):
            problems.append(f"{what} at ({x:.2f},{y:.2f}) is off the board")
            continue
        edge = poly.boundary.distance(p) - r
        min_edge = min(min_edge, edge)
        if edge < EDGE - 0.02:
            problems.append(f"{what} copper-to-edge {edge:.2f} mm at ({x:.2f},{y:.2f})")
        for hx, hy, hr, name in holes:
            gap = math.hypot(x - hx, y - hy) - r - hr
            if name.startswith("MH"):
                # Keepout is measured from the hole centre, not the hole wall.
                centre_gap = math.hypot(x - hx, y - hy) - r
                min_mount = min(min_mount, centre_gap)
                if centre_gap < MOUNT_KEEP - 0.02:
                    problems.append(f"{what} is {centre_gap:.2f} mm from {name} centre")
            elif name == "peg" and gap < HOLE_CU - 0.02:
                problems.append(f"{what} is {gap:.2f} mm from peg copper keepout")
            elif gap < -0.02:
                problems.append(f"{what} hits {name} by {-gap:.2f} mm")

    # Silkscreen: numbers, polarity mark, orientation text, arrow, pin labels, rings.
    silk = []
    for part in model["parts"]:
        ang = part["angle"]
        silk.append((*world(ang, 5.4, 7.9), 0.6, "num"))
        for arm in _plus_arms():
            for lx, ly in arm:
                silk.append((*world(ang, lx, ly), 0.12, "+"))
        if part["n"] == 10:
            silk.append((*world(ang, 6.8, 9.2), 0.5, "0"))
    silk.append((36.6 * math.cos(rad(108)), 36.6 * math.sin(rad(108)), 1.15, "TOP"))
    for x, y in ((0.0, 37.85), (-0.50, 37.50), (0.50, 37.50), (0.0, 37.15)):
        silk.append((x, y, 0.12, "arrow"))
    for group in _socket_groups(model["header_pads"]):
        silk.append((*_title_point(group), 0.55, group["title"]))
    for x, y, r, what in silk:
        p = Point(x, y)
        if not poly.contains(p) or poly.boundary.distance(p) < r:
            problems.append(f"silk {what} leaves the board at ({x:.2f},{y:.2f})")
        for hx, hy, hr, name in holes:
            if math.hypot(x - hx, y - hy) < hr + r - 0.02:
                problems.append(f"silk {what} hits {name}")
    for m in model["mounts"]:
        outer = MOUNT_SILK_R + 0.08
        inner = MOUNT_SILK_R - 0.08
        if poly.boundary.distance(Point(m["x"], m["y"])) < outer:
            problems.append(f"MH{m['n']} silk ring leaves the board")
        if inner < m["r"]:
            problems.append(f"MH{m['n']} silk ring crosses the hole")

    print(f"audit copper-to-edge min {min_edge:.2f} mm, mount-centre clearance min {min_mount:.2f} mm")
    if problems:
        for line in problems[:30]:
            print("  ", line)
        raise SystemExit(f"geometry audit failed ({len(problems)} problems)")
    return {"min_edge": min_edge, "min_mount": min_mount}


def export_dxf(model, path: Path):
    """Board outline and every hole, in the original dial.dxf frame (origin 7.5, 20)."""
    def dx(x, y):
        return x + DXF_OX, y + DXF_OY

    ents = []

    def line(x1, y1, x2, y2, layer):
        a, b = dx(x1, y1)
        c, d = dx(x2, y2)
        ents.append(
            "0\nLINE\n8\n%s\n10\n%.4f\n20\n%.4f\n30\n0\n11\n%.4f\n21\n%.4f\n31\n0\n"
            % (layer, a, b, c, d)
        )

    def circle(x, y, r, layer):
        a, b = dx(x, y)
        ents.append(
            "0\nCIRCLE\n8\n%s\n10\n%.4f\n20\n%.4f\n30\n0\n40\n%.4f\n" % (layer, a, b, r)
        )

    def ring(coords, layer):
        pts = ring_pts(coords)
        for i in range(len(pts)):
            line(pts[i][0], pts[i][1], pts[(i + 1) % len(pts)][0], pts[(i + 1) % len(pts)][1], layer)

    ring(model["poly"].exterior, "OUTLINE")
    for hole in model["poly"].interiors:
        ring(hole, "OUTLINE")
    for m in model["mounts"]:
        circle(m["x"], m["y"], m["r"], "HOLE_MOUNT")
    for part in model["parts"]:
        for peg in part["pegs"]:
            circle(peg["x"], peg["y"], peg["r"], "HOLE_PEG")
        for pad in part["pads"]:
            layer = "HOLE_LED" if pad["role"] in ("A", "K") else "HOLE_SWITCH"
            circle(pad["x"], pad["y"], pad["drill"] / 2, layer)
            circle(pad["x"], pad["y"], pad["r"], "PADS")
        for pad in part["r_pads"] + part["c_pads"]:
            circle(pad["x"], pad["y"], pad["r"], "PADS")
    for pad in model["header_pads"]:
        circle(pad["x"], pad["y"], pad["drill"] / 2, "HOLE_HEADER")
        circle(pad["x"], pad["y"], pad["r"], "PADS")

    layers = [
        ("0", 7), ("OUTLINE", 7), ("HOLE_MOUNT", 1), ("HOLE_PEG", 3),
        ("HOLE_SWITCH", 5), ("HOLE_LED", 4), ("HOLE_HEADER", 6), ("PADS", 8),
    ]
    layer_table = ["0\nTABLE\n2\nLAYER\n70\n%d\n" % len(layers)]
    for name, color in layers:
        layer_table.append("0\nLAYER\n2\n%s\n70\n0\n62\n%d\n6\nCONTINUOUS\n" % (name, color))
    layer_table.append("0\nENDTAB\n")
    body = (
        "0\nSECTION\n2\nHEADER\n9\n$INSUNITS\n70\n4\n0\nENDSEC\n"
        "0\nSECTION\n2\nTABLES\n" + "".join(layer_table) + "0\nENDSEC\n"
        "0\nSECTION\n2\nENTITIES\n" + "".join(ents) + "0\nENDSEC\n0\nEOF\n"
    )
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(body)
    print("dxf", path)


def export_pdf(model, path: Path):
    """1:1 drawing on US Letter. Front and back, both actual size.

    1 mm = 72/25.4 pt. The front is math coordinates (Y up). The back is
    mirrored left-right with 12 o'clock still at the top, which is how the
    board looks from inside the phone.
    """
    pt = 72.0 / 25.4
    page_w = 612.0
    ox = page_w / 2.0
    cmds = ["0.4 w", "0 0 0 RG", "0 0 0 rg"]

    def text(s, x_pt, y_pt, size=9):
        safe = s.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
        cmds.append("BT /F1 %.1f Tf %.2f %.2f Td (%s) Tj ET" % (size, x_pt, y_pt, safe))

    def draw_view(cy, mirror, face):
        sign = -1.0 if mirror else 1.0

        def X(x):
            return ox + sign * x * pt

        def Y(y):
            return cy + y * pt

        def stroke_ring(coords):
            pts = [(X(x), Y(y)) for x, y in ring_pts(coords)]
            if not pts:
                return
            cmds.append("%.2f %.2f m" % pts[0])
            for x, y in pts[1:]:
                cmds.append("%.2f %.2f l" % (x, y))
            cmds.append("h S")

        def circle(x, y, r, fill=False):
            k = 0.5522847498
            cx, cy_, rr = X(x), Y(y), r * pt
            cmds.append("%.2f %.2f m" % (cx + rr, cy_))
            cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx + rr, cy_ + k * rr, cx + k * rr, cy_ + rr, cx, cy_ + rr))
            cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx - k * rr, cy_ + rr, cx - rr, cy_ + k * rr, cx - rr, cy_))
            cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx - rr, cy_ - k * rr, cx - k * rr, cy_ - rr, cx, cy_ - rr))
            cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx + k * rr, cy_ - rr, cx + rr, cy_ - k * rr, cx + rr, cy_))
            cmds.append("b" if fill else "s")

        cmds.append("1.1 w")
        cmds.append("0 0 0 RG")
        stroke_ring(model["poly"].exterior)
        for hole in model["poly"].interiors:
            stroke_ring(hole)
        cmds.append("0.35 w")
        for m in model["mounts"]:
            circle(m["x"], m["y"], m["r"])
        for part in model["parts"]:
            for peg in part["pegs"]:
                circle(peg["x"], peg["y"], peg["r"])
            for pad in part["pads"]:
                circle(pad["x"], pad["y"], pad["drill"] / 2)
        for pad in model["header_pads"]:
            circle(pad["x"], pad["y"], pad["drill"] / 2)
        cmds.append("0.6 0.15 0.1 RG")
        cmds.append("0.25 w")
        for part in model["parts"]:
            pads = part["pads"] if face else part["pads"]
            for pad in pads:
                circle(pad["x"], pad["y"], pad["r"])
            if face:
                for pad in part["r_pads"] + part["c_pads"]:
                    circle(pad["x"], pad["y"], pad["r"])
        for pad in model["header_pads"]:
            circle(pad["x"], pad["y"], pad["r"])
        cmds.append("0 0 0 RG")
        cmds.append("0.8 w")
        cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(0), Y(39.2), X(0), Y(42.5)))
        cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(-1.2), Y(41.2), X(0), Y(42.5)))
        cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(1.2), Y(41.2), X(0), Y(42.5)))
        text("12 o'clock", X(-10), Y(43.6), 8)
        if face:
            for n, ang in BUTTONS:
                x, y = world(ang, 16.5, 0)
                text(str(n), X(x) - 3, Y(y) - 2, 8)
                cmds.append("0.7 w")
                ax, ay = world(ang, 1.75, 6.50)
                bx, by = world(ang, 3.35, 6.50)
                cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(ax), Y(ay), X(bx), Y(by)))
                ax, ay = world(ang, 2.55, 5.70)
                bx, by = world(ang, 2.55, 7.30)
                cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(ax), Y(ay), X(bx), Y(by)))
        else:
            for group in _socket_groups(model["header_pads"]):
                sx, sy = _title_point(group)
                text(group["title"], X(sx) - 6, Y(sy) - 2, 7)
                pin1 = min(group["pads"], key=lambda p: p["pin"])
                cmds.append("0 0 0 rg")
                circle(pin1["x"], pin1["y"], 0.55, fill=True)

    text("PRINT AT 100% / ACTUAL SIZE. Two views, do not scale either one.", 36, 770, 12)
    text("Do not use fit-to-page. Check the 50 mm bar with a ruler before poking legs through.", 36, 754, 9)
    text("FRONT  faceplate side. Buttons and resistors. + is the LED anode hole.", 36, 732, 10)
    draw_view(590.0, False, True)
    text("BACK  inside the phone. Sockets. 12 o'clock still up; left and right are swapped.", 36, 448, 10)
    text("Filled hole is pin 1. From that end, counter-clockwise on this view: button, LED, LED, button.", 36, 434, 8)
    draw_view(290.0, True, False)
    bar_x, bar_y = 72.0, 40.0
    bar_w = 50.0 * pt
    cmds.append("0 0 0 RG")
    cmds.append("1.2 w")
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x, bar_y, bar_x + bar_w, bar_y))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x, bar_y - 6, bar_x, bar_y + 6))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x + bar_w, bar_y - 6, bar_x + bar_w, bar_y + 6))
    text("0", bar_x - 8, bar_y + 10, 9)
    text("50 mm", bar_x + bar_w - 18, bar_y + 10, 9)

    stream = "\n".join(cmds).encode("latin-1")
    objects = []

    def add(data: bytes):
        objects.append(data)

    add(b"<< /Type /Catalog /Pages 2 0 R >>")
    add(b"<< /Type /Pages /Kids [3 0 R] /Count 1 >>")
    add(
        b"<< /Type /Page /Parent 2 0 R /MediaBox [0 0 612 792] "
        b"/Contents 4 0 R /Resources << /Font << /F1 5 0 R >> >> >>"
    )
    add(b"<< /Length %d >>\nstream\n" % len(stream) + stream + b"\nendstream")
    add(b"<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>")

    out = bytearray(b"%PDF-1.4\n")
    xref = [0]
    for i, obj in enumerate(objects, start=1):
        xref.append(len(out))
        out += b"%d 0 obj\n" % i
        out += obj
        out += b"\nendobj\n"
    xref_pos = len(out)
    out += b"xref\n0 %d\n" % (len(objects) + 1)
    out += b"0000000000 65535 f \n"
    for pos in xref[1:]:
        out += b"%010d 00000 n \n" % pos
    out += b"trailer << /Size %d /Root 1 0 R >>\nstartxref\n%d\n%%%%EOF\n" % (len(objects) + 1, xref_pos)
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(out)
    print("pdf", path, "bytes", len(out))


def main():
    os.chdir(ROOT)
    model = assemble()
    try:
        routed = route(model)
    except SystemExit:
        # Still emit whatever we can? route raises before partial return.
        raise
    img = ROOT / "images"
    img.mkdir(parents=True, exist_ok=True)
    audit = audit_geometry(model, routed)
    print("audit", audit)
    write_debug_svg(model, routed, img / "route-debug.svg")
    export_dxf(model, ROOT / "fit-test" / "dial-board-outline.dxf")
    export_pdf(model, ROOT / "fit-test" / "dial-board-1to1.pdf")
    ART.mkdir(parents=True, exist_ok=True)
    shutil.copy(ROOT / "fit-test" / "dial-board-1to1.pdf", ART / "dial-board-1to1.pdf")
    pcb_path = ROOT / "dial-board.kicad_pcb"
    write_pcb(model, routed, pcb_path)
    fill_zones(pcb_path)
    sym_uuids = {f"SW{n}": _uid() for n, _ in BUTTONS}
    sym_uuids.update({f"R{n}": _uid() for n, _ in BUTTONS})
    sym_uuids.update({f"C{n}": _uid() for n, _ in BUTTONS})
    for _a, _b, _g, ref in PAIRS:
        sym_uuids[ref] = _uid()
    sym_uuids["J6"] = _uid()
    sym_uuids["FLG"] = _uid()
    sch = ROOT / "dial-board.kicad_sch"
    write_schematic(sch, sym_uuids)
    (ROOT / "sym").mkdir(exist_ok=True)
    write_sym_lib(ROOT / "sym" / "dial-board.kicad_sym")
    write_project(ROOT / "dial-board.kicad_pro")
    write_fp_table()
    write_tables(ROOT / "wiring.csv")
    write_bom(ROOT / "fab" / "dial-board-bom.csv")
    write_parts(ROOT / "fab" / "dial-board-parts.csv")
    export_stl(model, routed, ROOT / "fit-test" / "dial-board-fit-test.stl")
    export_plots(pcb_path)
    export_fab(pcb_path)
    report = ROOT / "fab" / "drc-report.txt"
    rc = subprocess.call([
        "kicad-cli", "pcb", "drc",
        "--severity-error", "--severity-warning",
        "--exit-code-violations",
        "-o", str(report),
        str(pcb_path),
    ])
    print(report.read_text()[:4000])
    erc_report = ROOT / "fab" / "erc-report.txt"
    rc2 = subprocess.call([
        "kicad-cli", "sch", "erc",
        "--severity-error", "--severity-warning",
        "--exit-code-violations",
        "-o", str(erc_report),
        str(sch),
    ])
    print(erc_report.read_text()[:3000])
    print("drc exit", rc, "erc exit", rc2)
    if rc != 0 or rc2 != 0:
        raise SystemExit(f"DRC/ERC failed drc={rc} erc={rc2}")


if __name__ == "__main__":
    main()
