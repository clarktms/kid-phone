#!/usr/bin/env python3
"""Generate the kid-phone 10-button dial board (KiCad 8).

Geometry is millimetres, Y up, origin at the dial centre. KiCad's board Y
grows toward the bottom of a front-view plot, so coordinates are mirrored
on the way into pcbnew (see to_k) and footprint-local Y is mirrored with
them. Footprint rotation stays equal to the math angle.

The connector is a right-angle unshrouded 2x13 2.54 mm male pin header on
the back. Its body and mating pins point into the dial's centre hole so
Dupont jumpers plug in sideways instead of standing off the back of the
board.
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
PEG_OUT = 4.1         # local +X, lands on r = 33.1
PEG_IN = -4.1         # local -X, lands on r = 24.9
# Dial sketch origin. Board (0, 0) is DXF (DXF_OX, DXF_OY).
DXF_OX, DXF_OY = 7.5, 20.0

# Clockwise from the top. Button 10 is also silkscreened "0".
BUTTONS = [
    (1, 90.0),
    (2, 54.0),
    (3, 18.0),
    (4, -18.0),
    (5, -54.0),
    (6, -90.0),
    (7, -126.0),
    (8, -162.0),
    (9, 162.0),
    (10, 126.0),
]

# Firmware preset Clark types on the setup page. Factory firmware is still
# the 4-button default (GPIO 4-7 / lights 15-18) until that page is saved.
BTN_GPIO = {1: 4, 2: 5, 3: 6, 4: 7, 5: 15, 6: 16, 7: 17, 8: 18, 9: 8, 10: 9}
LED_GPIO = {1: 10, 2: 11, 3: 12, 4: 13, 5: 14, 6: 38, 7: 39, 8: 40, 9: 41, 10: 42}

# Header origin is pin 1. Rotation 180 puts the right-angle body on -X,
# into the centre hole. Odd pins are the outer column (B / GND), even pins
# the inner column (L / GND).
HDR_X = 11.04
HDR_Y = 15.24
HDR_PITCH = 2.54

TW = 0.25             # 10 mil
CLR = 0.20            # 8 mil copper-to-copper
EDGE = 0.50           # copper-to-board-edge (Clark's floor)
HOLE_CU = 0.25        # copper-to-NPTH-hole
# Fitted value. Clark metered the SZBUHNA LEDs as white (faint on diode test).
# 100 ohm at 3.3 V is the default. 220 ohm is the alternate for red or green.
RES_OHM = 100
VIA_D = 0.60
VIA_DRILL = 0.30
VIA_R = VIA_D / 2
SW_PAD_D = 1.90
SW_DRILL = 1.10
HDR_PAD_D = 1.70
HDR_DRILL = 1.00
PEG_D = 2.00          # real peg is ~1.5 mm; hole stays 2.0 so it cannot swell shut

R_PAD_X = 0.9125      # KiCad R_0805
R_PAD_SZ = (1.025, 1.40)
C_PAD_X = 0.95        # KiCad C_0805
C_PAD_SZ = (1.00, 1.45)

# Buttons next to the tongue are routed on the front copper only. The rest
# ride a back-copper arc. Filled in once lane count is known.
DIRECT_CCW = {3}
DIRECT_CW = {4}

# M2.5 clearance (M2 still passes). 5 mm keepout is the screw-head area.
# Exact 90° and exact 120° spacing both land on a button axis because the
# buttons are every 36°. These four sit in real gaps, 72° apart, and leave
# the wider sector across the header (the +X / 3-o'clock side).
MOUNT_R = 35.60
MOUNT_D = 2.70
MOUNT_KEEP = 2.50
MOUNT_SILK_R = 2.05
MOUNT_ANGLES = (72.0, 144.0, 216.0, 288.0)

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


def header_local(pin: int) -> tuple[float, float]:
    idx = pin - 1
    col = idx % 2
    row = idx // 2
    return (0.0 if col == 0 else HDR_PITCH, row * HDR_PITCH)


def header_world(pin: int) -> tuple[float, float]:
    lx, ly = header_local(pin)
    # Footprint rotation 180 about pin 1.
    return (HDR_X - lx, HDR_Y - ly)


# Header row order, top to bottom. This matches the order the traces reach the
# neck, so the tongue fans out without one net having to cross another. It is
# not button-number order; the README maps each header pin to its GPIO.
# Top to bottom. The inner-lane arcs can only arrive in one order without
# crossing: 9, 10, 1 descending on the left and 6, 7, 8 descending on the
# right. The two rim buttons (2 and 5) slot in just inside those runs so their
# traces cross the ring below the arcs. It is a routing order, not a
# button-number order, and the README maps every pin back to its GPIO.
ROW_ORDER = [9, 10, 1, 2, 3, 4, 5, 6, 7, 8]


def pin_for(kind: str, n: int) -> int:
    """kind 'B' or 'L'. Row comes from ROW_ORDER, not from the button number."""
    row = ROW_ORDER.index(n)
    return 2 * row + (1 if kind == "B" else 2)


def net_name(kind: str, n: int) -> str:
    return ("BTN%d" % n) if kind == "B" else ("LED%d" % n)


# --- outline ----------------------------------------------------------------

def make_board_poly() -> Polygon:
    outer = Point(0, 0).buffer(R_OUT, resolution=96)
    inner = Point(0, 0).buffer(R_IN, resolution=96)
    # Header tongue: the part of the centre hole to the right of x=6.55,
    # bridged back to the ring by the neck. Filling the whole chord avoids
    # the two crescent pockets a shorter island left beside the header.
    tongue = inner.intersection(box(6.55, -16.90, R_IN + 0.2, 16.90))
    neck = box(6.55, -3.15, 24.30, 3.15)
    poly = outer.difference(inner).union(tongue).union(neck).buffer(0)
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

    Each leg is always shorted to the leg directly across the body (the
    12.5 mm pair). The contact closes between the 5 mm neighbours only
    when the button is pressed. Both legs of a 12.5 mm pair share a pad
    number and a net, and the router ties them, so the switch works in
    either orientation. The body is symmetric: turn it 180 degrees so the
    metered LED + leg drops into the silk + hole (the resistor side).
    """
    spec = [
        ("1", "BTN", -6.25, -2.5, SW_PAD_D / 2, SW_DRILL),  # 12.5 mm pair
        ("1", "BTN", 6.25, -2.5, SW_PAD_D / 2, SW_DRILL),
        ("2", "GND", -6.25, 2.5, SW_PAD_D / 2, SW_DRILL),  # the other 12.5 mm pair
        ("2", "GND", 6.25, 2.5, SW_PAD_D / 2, SW_DRILL),
        ("3", "A", 0.0, 6.25, SW_PAD_D / 2, SW_DRILL),  # anode hole, silk +
        ("4", "K", 0.0, -6.25, SW_PAD_D / 2, SW_DRILL),
    ]
    out = []
    for num, role, lx, ly, pr, drill in spec:
        x, y = world(angle, lx, ly)
        out.append({"num": num, "role": role, "lx": lx, "ly": ly,
                    "x": x, "y": y, "r": pr, "drill": drill})
    pegs = []
    for lx in (PEG_OUT, PEG_IN):
        x, y = world(angle, lx, 0.0)
        pegs.append({"x": x, "y": y, "r": PEG_D / 2, "drill": PEG_D})
    return {"pads": out, "pegs": pegs}


# Neighbouring 0805s share a 36 degree gap, so they cannot sit at the same
# radius. The resistor stays just outside the lane bundle (r ~ 29.6) and
# the debounce cap sits inside it (r ~ 25.2). Both are far enough along
# local Y that their courtyards clear the 12 mm switch body.
R_LOCAL = (-0.80, 9.00)   # anode side. Local +Y points at the resistor.
C_LOCAL = (-5.20, -8.40)

# Buttons 3 and 4 face the header neck. At the default spot, button 3's
# debounce cap and button 4's LED resistor sit on y = 0 and block every trace
# into the tongue. Each one slides a few millimetres further around its own
# switch, staying on the same side of the body so the short copper link back to
# the switch pad does not cross the part, and staying between the inner lane
# and the outer rim so neither corridor closes.
PASSIVE_LOCAL = {3: {"c": (-5.2, -12.0)}, 4: {"r": (-4.2, 12.4)}}


def passive_center(n, kind, angle):
    default = R_LOCAL if kind == "r" else C_LOCAL
    lx, ly = PASSIVE_LOCAL.get(n, {}).get(kind, default)
    return world(angle, lx, ly)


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
    """Four M2.5 holes in the gaps. Raises if the 5 mm keepout does not fit."""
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
                pad["net"] = "LED%d" % n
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
            {"num": "1", "net": "LED%d" % n, "x": r1[0], "y": r1[1], "r": r_circ,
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

    header_pads = []
    for pin in range(1, 27):
        x, y = header_world(pin)
        if pin <= 20:
            n = ROW_ORDER[(pin - 1) // 2]
            kind = "B" if pin % 2 == 1 else "L"
            net = net_name(kind, n)
            label = ("B%d" % n) if kind == "B" else ("L%d" % n)
        else:
            net = "GND"
            label = "GND"
        header_pads.append({
            "pin": pin, "net": net, "label": label,
            "x": x, "y": y, "r": HDR_PAD_D / 2, "drill": HDR_DRILL,
            "num": str(pin),
        })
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
    obs = build_obstacles(poly, all_pads_for_obs)
    for i, m in enumerate(mounts):
        # Copper and traces stay outside the 5 mm keepout (plus clearance).
        obs.append(Circ(m["x"], m["y"], MOUNT_KEEP, CLR + TW / 2, "", "keep", 9000 + i))
    bands = scan_clear_radii(poly, obs)
    print("clear radius bands:", [(round(a, 2), round(b, 2)) for a, b in bands])
    lanes = pick_lanes(bands, 0.78)
    print("lanes:", lanes)
    if len(lanes) < 1:
        raise SystemExit("not enough clear lanes")

    # Outer lane -> highest header Y on each side.
    ccw_btns = [n for n, _ in BUTTONS if n not in DIRECT_CCW and _side(n) == "ccw"]
    cw_btns = [n for n, _ in BUTTONS if n not in DIRECT_CW and _side(n) == "cw"]
    # If there are fewer lanes than arc signals, demote the buttons closest
    # to the neck (lowest |angle| on that side) to direct routing.
    ccw_btns, extra_c = _fit_side(ccw_btns, lanes)
    cw_btns, extra_w = _fit_side(cw_btns, lanes)
    DIRECT_CCW.update(extra_c)
    DIRECT_CW.update(extra_w)
    print("direct CCW", sorted(DIRECT_CCW), "CW", sorted(DIRECT_CW))
    print("arc CCW", ccw_btns, "CW", cw_btns)

    signals = []  # arc signals
    for side, btns, sign in (("ccw", ccw_btns, 1), ("cw", cw_btns, -1)):
        sigs = []
        for n in btns:
            # Button net only. The LED net is routed on the front copper.
            kind = "B"
            pin = pin_for(kind, n)
            hx, hy = header_world(pin)
            sigs.append({"n": n, "kind": kind, "net": net_name(kind, n),
                         "pin": pin, "hx": hx, "hy": hy, "side": side})
        sigs.sort(key=lambda s: -s["hy"])
        # Highest pin Y gets the outermost lane.
        lane_order = list(reversed(lanes))
        if len(sigs) > len(lane_order):
            raise SystemExit("lane assignment overflow")
        for sig, radius in zip(sigs, lane_order):
            sig["lane"] = radius
            # Stagger the neck via so adjacent-lane vias clear each other.
            idx = lanes.index(radius)
            sig["neck_ang"] = sign * (7.5 + idx * 1.35)
            signals.append(sig)

    # Button-end via, nudged off the switch body toward the neck.
    for sig in signals:
        ang = dict(BUTTONS)[sig["n"]]
        sign = 1 if sig["side"] == "ccw" else -1
        # Toward the neck: CCW buttons decrease angle, CW buttons increase
        # (angles are negative, neck is near 0).
        direction = -1 if sig["side"] == "ccw" else 1
        placed = None
        for delta in (14, 18, 11, 22, 8, 26, 6, 30):
            a = ang + direction * delta
            # Keep the via on the same side of the neck as the button.
            if sig["side"] == "ccw" and a <= sig["neck_ang"] + 3:
                continue
            if sig["side"] == "cw" and a >= sig["neck_ang"] - 3:
                continue
            x = sig["lane"] * math.cos(rad(a))
            y = sig["lane"] * math.sin(rad(a))
            if _via_ok(poly, obs, signals, x, y, sig["net"]):
                placed = (a, x, y)
                break
        if placed is None:
            raise SystemExit(f"no button via for {sig['net']} lane {sig['lane']}")
        sig["btn_ang"], sig["bx"], sig["by"] = placed

    # Neck vias.
    for sig in signals:
        a = sig["neck_ang"]
        x = sig["lane"] * math.cos(rad(a))
        y = sig["lane"] * math.sin(rad(a))
        if not _via_ok(poly, obs, signals, x, y, sig["net"]):
            # Walk the angle outward until it fits.
            found = False
            direction = 1 if sig["side"] == "ccw" else -1
            for extra in (1.0, 2.0, 3.0, 4.0, -1.0, 5.0):
                aa = a + direction * extra
                xx = sig["lane"] * math.cos(rad(aa))
                yy = sig["lane"] * math.sin(rad(aa))
                if _via_ok(poly, obs, signals, xx, yy, sig["net"]):
                    sig["neck_ang"], x, y = aa, xx, yy
                    found = True
                    break
            if not found:
                raise SystemExit(f"no neck via for {sig['net']}")
        sig["nx"], sig["ny"] = x, y

    # Back-copper arcs. Reject a lane that clips another signal's via.
    arcs = []
    for sig in signals:
        pts = arc_points(sig["lane"], sig["btn_ang"], sig["neck_ang"], step=2.0)
        allow = set()
        for i in range(len(pts) - 1):
            if not seg_ok(poly, obs, pts[i], pts[i + 1], allow, EDGE + TW / 2 - 0.02):
                raise SystemExit(f"arc blocked for {sig['net']} at {pts[i]}")
            # Foreign vias.
            for other in signals:
                if other["net"] == sig["net"]:
                    continue
                for vx, vy in ((other["bx"], other["by"]), (other["nx"], other["ny"])):
                    if _dist_point_seg(vx, vy, pts[i], pts[i + 1]) < VIA_R + CLR + TW / 2 - 1e-6:
                        raise SystemExit(f"arc {sig['net']} clips via of {other['net']}")
        arcs.append({"net": sig["net"], "pts": pts, "sig": sig})

    print(f"arc signals {len(signals)}")
    return {
        "poly": poly,
        "parts": parts,
        "header_pads": header_pads,
        "obs": obs,
        "lanes": lanes,
        "signals": signals,
        "arcs": arcs,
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
_TONGUE_X = {2: 14.25, 1: 13.91, 10: 13.57, 9: 13.23, 3: 12.89, 4: 12.55,
             8: 15.10, 7: 15.55, 6: 16.00, 5: 16.45}

# Inner-lane runs: (radius, drop angle). Shared by the LED and button nets.
_LANE = {1: (21.62, 100.0), 10: (21.26, 136.0), 9: (20.90, 172.0),
         6: (21.62, -80.0), 7: (21.26, -115.5), 8: (20.90, -151.5)}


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
    for n, sign, da in ((2, 1, 63.0), (5, -1, -44.0)):
        dy = dive_y[n]
        end = _rpt(sign * 12, 36.9)
        gate = (end[0], dy)
        tail = arc_points(36.9, da, sign * 12) + [gate, (spine_x[n], dy)]
        led_ring[n] = [resistor(n), _rpt(da, 30.0)] + tail
        # The button pad sits close to the LED pad, so its trace joins the rim
        # one millimetre further out.
        btn_ring[n] = [btnpad(n), _rpt(da, 31.2)] + tail

    # Buttons 3 and 4 sit on the neck. Their traces stay just inside the rim
    # drop and just outside the inner arcs, then run along their own row.
    for n, side, x_led, x_btn in ((3, 1, 21.6, 20.6), (4, -1, 21.6, 20.6)):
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

def route(model) -> dict:
    poly = model["poly"]
    obs = model["obs"]
    grid = Grid(poly, obs)
    segs = []          # (a, b, net) committed F.Cu, ident is net string for allow
    # Use ident integers on segs separately.
    fcu = []           # dicts
    vias = []          # (x, y, net, ident)

    next_id = 10000

    def allow_for(net, extra_ids):
        ids = set(extra_ids)
        for o in obs:
            if o.net == net:
                ids.add(o.ident)
        return ids

    def commit_fcu(net, pts, allow):
        nonlocal next_id
        if len(pts) < 2:
            return
        ident = next_id
        next_id += 1
        for i in range(len(pts) - 1):
            if not seg_ok(poly, obs, pts[i], pts[i + 1], allow, EDGE + TW / 2 - 0.02):
                raise SystemExit(f"commit failed {net}")
            # Other F.Cu
            for prev in fcu:
                if prev["net"] == net:
                    continue
                if _segs_close(pts[i], pts[i + 1], prev["a"], prev["b"], TW + CLR):
                    raise SystemExit(f"{net} crosses {prev['net']}")
            fcu.append({"net": net, "a": pts[i], "b": pts[i + 1], "ident": ident})
        return ident

    bcu = []

    def store_for(layer):
        return fcu if layer == "F" else bcu

    def commit_layer(layer, net, pts, allow):
        nonlocal next_id
        if len(pts) < 2:
            return None
        ident = next_id
        next_id += 1
        store = store_for(layer)
        for i in range(len(pts) - 1):
            if not seg_ok(poly, obs, pts[i], pts[i + 1], allow, EDGE + TW / 2 - 0.02):
                raise SystemExit(f"commit failed {net} {layer}")
            for prev in store:
                if prev["net"] == net:
                    continue
                if _segs_close(pts[i], pts[i + 1], prev["a"], prev["b"], TW + CLR):
                    raise SystemExit(f"{net} crosses {prev['net']} on {layer}")
            store.append({"net": net, "a": pts[i], "b": pts[i + 1], "ident": ident, "layer": layer})
        return ident

    def do_route(net, starts, goals, tag, layer="F", extra_allow=()):
        allow = allow_for(net, extra_allow)
        store = store_for(layer)
        seg_obs = [(s["a"], s["b"], s["ident"]) for s in store]
        via_obs = [(v["x"], v["y"], v["net"], v["ident"]) for v in vias]
        raw = grid.route(allow, seg_obs, via_obs, starts, goals)
        if raw is None:
            partial = {"fcu": fcu, "bcu": bcu, "vias": vias, "stitches": []}
            (ROOT / "images").mkdir(parents=True, exist_ok=True)
            write_debug_svg(model, partial, ROOT / "images" / "route-fail.svg")
            raise SystemExit(f"no route for {net} ({tag}) start {starts[0][:2]} goal {goals[0][:2]}")

        def crosses(pts):
            for i in range(len(pts) - 1):
                for prev in store:
                    if prev["net"] == net:
                        continue
                    if _segs_close(pts[i], pts[i + 1], prev["a"], prev["b"], TW + CLR):
                        return prev["net"]
            return None

        pts = simplify(poly, obs, raw, allow)
        hit = crosses(pts)
        if hit:
            # The chord cut a trace the grid had walked around.
            pts = raw
            hit = crosses(pts)
            if hit:
                raise SystemExit(f"{net} ({tag}) crosses {hit}")
        commit_layer(layer, net, pts, allow)
        print(f"  routed {net} {tag} {layer} ({len(pts)} pts)")

    # Local copper that does not depend on the maze.
    print("local ties")
    for part in model["parts"]:
        n = part["n"]
        ang = part["angle"]
        # BTN tie along local Y = -2.5, GND tie along +2.5. Both clear the pegs.
        for role, yy in (("BTN", -2.5), ("GND", 2.5)):
            a = world(ang, -6.25, yy)
            b = world(ang, 6.25, yy)
            net = "BTN%d" % n if role == "BTN" else "GND"
            allow = allow_for(net, [])
            if not seg_ok(poly, obs, a, b, allow, EDGE + TW / 2 - 0.02):
                raise SystemExit(f"tie blocked {net}")
            commit_fcu(net, [a, b], allow)
        # Anode to resistor pad 1.
        anode = next(p for p in part["pads"] if p["role"] == "A")
        rpad = part["r_pads"][0]
        allow = allow_for("LED%d" % n, [])
        if not seg_ok(poly, obs, (anode["x"], anode["y"]), (rpad["x"], rpad["y"]), allow,
                      EDGE + TW / 2 - 0.02):
            raise SystemExit(f"anode link blocked LED{n}")
        commit_fcu("LED%d" % n, [(anode["x"], anode["y"]), (rpad["x"], rpad["y"])], allow)

    # Neck slots. Ten button nets on the back, ten LED nets on the front,
    # stacked in header order with a ground gap in the middle. The neck is
    # only 6.3 mm tall, which is ten 0.25 mm traces plus that gap.
    def slot_y(n):
        if n <= 5:
            return 2.45 - (n - 1) * 0.475
        return -0.55 - (n - 6) * 0.475

    slots = {}
    print("neck slots")
    for n, _ang in BUTTONS:
        y = slot_y(n)
        ring = (22.5, y)
        tongue = (17.0, y)
        for kind, layer in (("B", "B"), ("L", "F")):
            net = net_name(kind, n)
            allow = allow_for(net, [])
            ident = commit_layer(layer, net, [ring, tongue], allow)
            if ident is None:
                raise SystemExit(f"neck slot failed {net}")
            slots[(kind, n)] = {"y": y, "ring": ring, "tongue": tongue, "ident": ident, "layer": layer}

    # Ground strap through the gap so the pour on the ring reaches the tongue.
    g_allow = allow_for("GND", [])
    for layer in ("F", "B"):
        commit_layer(layer, "GND", [(16.6, 0.0), (23.2, 0.0)], g_allow)

    # Vias for arc signals, checked against the ties.
    for sig in model["signals"]:
        for tag, x, y in (("b", sig["bx"], sig["by"]), ("n", sig["nx"], sig["ny"])):
            vias.append({"x": x, "y": y, "net": sig["net"], "ident": next_id, "tag": tag})
            next_id += 1

    # Buttons 3 and 4 sit on the neck. Their tracks are drawn by hand so they
    # reach the slot without cutting across the bundle. Everyone else is a
    # back-copper arc (button) or a front-copper route into the same slots (LED).
    hand = {
        ("L", 3): [(18.0, 16.0), (16.2, 9.0), (15.6, 3.2), (15.6, 1.50)],
        ("L", 4): [(26.5, 2.2), (23.8, 1.7), (23.8, 1.025)],
        ("B", 3): [(20.2, 3.6), (18.8, 2.3)],
        ("B", 4): [(18.0, -6.0), (18.2, -1.5), (20.8, 0.3)],
    }

    def lay_hand(kind, n, src):
        slot = slots[(kind, n)]
        net = net_name(kind, n)
        pts = [(src["x"], src["y"]), *hand[(kind, n)], slot["ring"]]
        ident = commit_layer(slot["layer"], net, pts, allow_for(net, [slot["ident"]]))
        print(f"  hand {net} {slot['layer']} ({len(pts)} pts)")
        return ident

    # LED arcs share the button-net lanes, on the front copper. The two
    # layers stack, so the bundle does not need a second set of radii.
    print("led arcs")
    led_arc = {}
    for arc in model["arcs"]:
        n = arc["sig"]["n"]
        net = "LED%d" % n
        led_arc[n] = commit_layer("F", net, arc["pts"], allow_for(net, []))
        print(f"  arc {net}")

    # LED nets on the front: resistor to the neck slot, slot to the header pin.
    print("led routes")
    for n, _ang in sorted(BUTTONS, key=lambda t: abs(t[1])):
        part = next(p for p in model["parts"] if p["n"] == n)
        slot = slots[("L", n)]
        src = part["r_pads"][1]
        extra = [slot["ident"]]
        if ("L", n) in hand:
            extra.append(lay_hand("L", n, src))
        else:
            sig = next(s for s in model["signals"] if s["n"] == n)
            extra.append(led_arc[n])
            do_route("LED%d" % n,
                     [(src["x"], src["y"], src["r"] * 0.6)],
                     [(sig["bx"], sig["by"], 0.35)],
                     "led-arc", "F", extra)
            do_route("LED%d" % n,
                     [(sig["nx"], sig["ny"], 0.35)],
                     [(slot["ring"][0], slot["ring"][1], 0.35)],
                     "led-neck", "F", extra)
        slot["extra"] = extra

    print("led pins")
    for n, _ang in BUTTONS:
        slot = slots[("L", n)]
        hp = next(p for p in model["header_pads"] if p["pin"] == pin_for("L", n))
        do_route("LED%d" % n,
                 [(slot["tongue"][0], slot["tongue"][1], 0.35)],
                 [(hp["x"], hp["y"], hp["r"] * 0.6)],
                 "led-pin", "F", slot["extra"])

    # Direct button nets (no arc) on the back copper.
    print("direct button routes")
    for part in model["parts"]:
        n = part["n"]
        if n not in DIRECT_CCW and n not in DIRECT_CW:
            continue
        slot = slots[("B", n)]
        src = next(p for p in part["pads"] if p["role"] == "BTN" and p["lx"] < 0)
        hp = next(p for p in model["header_pads"] if p["pin"] == pin_for("B", n))
        extra = [slot["ident"]]
        if ("B", n) in hand:
            extra.append(lay_hand("B", n, src))
        else:
            do_route("BTN%d" % n,
                     [(src["x"], src["y"], src["r"] * 0.6)],
                     [(slot["ring"][0], slot["ring"][1], 0.35)],
                     "btn-ring", "B", extra)
        slot["extra"] = extra

    # Arc button nets: neck via to its slot, slot to the header, then the
    # switch pad to the button via. All on the back copper.
    print("arc button routes")
    for sig in sorted(model["signals"], key=lambda s: -s["hy"]):
        slot = slots[("B", sig["n"])]
        via_ident = next(v["ident"] for v in vias if v["net"] == sig["net"] and v["tag"] == "n")
        btn_ident = next(v["ident"] for v in vias if v["net"] == sig["net"] and v["tag"] == "b")
        hp = next(p for p in model["header_pads"] if p["pin"] == sig["pin"])
        do_route(sig["net"],
                 [(sig["nx"], sig["ny"], VIA_R * 0.55)],
                 [(slot["ring"][0], slot["ring"][1], 0.35)],
                 "arc-ring", "B", (slot["ident"], via_ident))
        slot["extra"] = [slot["ident"], via_ident]
        part = next(p for p in model["parts"] if p["n"] == sig["n"])
        src = next(p for p in part["pads"] if p["role"] == "BTN" and p["lx"] < 0)
        do_route(sig["net"],
                 [(src["x"], src["y"], src["r"] * 0.6)],
                 [(sig["bx"], sig["by"], VIA_R * 0.55)],
                 "arc-pad", "B", (btn_ident,))

    print("button pins")
    for n, _ang in BUTTONS:
        slot = slots[("B", n)]
        hp = next(p for p in model["header_pads"] if p["pin"] == pin_for("B", n))
        do_route("BTN%d" % n,
                 [(slot["tongue"][0], slot["tongue"][1], 0.35)],
                 [(hp["x"], hp["y"], hp["r"] * 0.6)],
                 "btn-pin", "B", slot.get("extra", [slot["ident"]]))

    # Debounce caps last: they are local and can walk around the LED tracks.
    print("caps")
    for part in model["parts"]:
        n = part["n"]
        src = part["c_pads"][0]
        dst = next(p for p in part["pads"] if p["role"] == "BTN" and p["lx"] > 0)
        do_route("BTN%d" % n,
                 [(src["x"], src["y"], src["r"] * 0.65)],
                 [(dst["x"], dst["y"], dst["r"] * 0.6)],
                 "cap", "F")

    # GND stitching vias in the open left gap, if they clear.
    stitches = []
    for ang in (180, 108, -108, 144, -144):
        for radius in (23.4, 34.6):
            x = radius * math.cos(rad(ang))
            y = radius * math.sin(rad(ang))
            if _via_ok(poly, obs, model["signals"], x, y, "GND"):
                # Also clear of F.Cu.
                bad = False
                for s in fcu + bcu:
                    if _dist_point_seg(x, y, s["a"], s["b"]) < VIA_R + CLR + TW / 2:
                        bad = True
                        break
                if not bad:
                    stitches.append((x, y))
    print(f"F.Cu segments {len(fcu)}  B.Cu {len(bcu)}  stitches {len(stitches)}")
    return {"fcu": fcu, "bcu": bcu, "vias": vias, "stitches": stitches}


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


def _courtyard(fp, half):
    # Local square. Y is the footprint axis; a centred square is symmetric.
    pts = [(-half, -half), (half, -half), (half, half), (-half, half)]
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
        fp = _fp_basics(board, "SW%d" % n, "SW_LED_12mm", pcbnew.FP_THROUGH_HOLE)
        fp.SetPosition(v2(*to_k(*world(ang, 0, 0))))
        fp.SetOrientation(pcbnew.EDA_ANGLE(ang, pcbnew.DEGREES_T))
        for pad in part["pads"]:
            p = pcbnew.PAD(fp)
            p.SetNumber(pad["num"])
            p.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
            p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
            p.SetSize(pcbnew.VECTOR2I(iu(SW_PAD_D), iu(SW_PAD_D)))
            p.SetDrillSize(pcbnew.VECTOR2I(iu(SW_DRILL), iu(SW_DRILL)))
            p.SetLayerSet(p.PTHMask())
            # Math local -> footprint local (negate Y).
            p.SetFPRelativePosition(v2(pad["lx"], -pad["ly"]))
            fp.Add(p)
            p.SetNet(net(pad["net"]))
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
        # 6.6 (the stock 12 mm part) makes neighbouring courtyards overlap at
        # this pitch. 6.2 still encloses the 12 mm body and clears the next button.
        _courtyard(fp, 6.2)
        # Fab outline of the 12 mm body.
        for i, (a, b) in enumerate(_square(6.0)):
            sh = pcbnew.PCB_SHAPE(fp)
            sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
            sh.SetStart(v2(*a))
            sh.SetEnd(v2(*b))
            sh.SetLayer(pcbnew.F_Fab)
            sh.SetWidth(iu(0.1))
            fp.Add(sh)

        # Resistor.
        rf = _fp_basics(board, "R%d" % n, str(RES_OHM), pcbnew.FP_SMD)
        rf.SetPosition(v2(*to_k(*part["r_center"])))
        rf.SetOrientation(pcbnew.EDA_ANGLE(part["orient"], pcbnew.DEGREES_T))
        for pad in part["r_pads"]:
            pd = _smd_pad(rf, pad["num"], pad["lx"], 0.0, R_PAD_SZ[0], R_PAD_SZ[1], net(pad["net"]))
            got = pd.GetPosition()
            exp = to_k(pad["x"], pad["y"])
            if abs(pcbnew.ToMM(got.x) - exp[0]) > 0.03 or abs(pcbnew.ToMM(got.y) - exp[1]) > 0.03:
                raise SystemExit(f"R{n} pad {pad['num']} mismatch")
        _courtyard(rf, 1.6)

        # Capacitor, DNP, no paste.
        cf = _fp_basics(
            board, "C%d" % n, "100nF",
            pcbnew.FP_SMD | pcbnew.FP_EXCLUDE_FROM_BOM | pcbnew.FP_EXCLUDE_FROM_POS_FILES | pcbnew.FP_DNP,
        )
        try:
            cf.SetDNP(True)
        except Exception:
            pass
        cf.SetPosition(v2(*to_k(*part["c_center"])))
        cf.SetOrientation(pcbnew.EDA_ANGLE(part["orient"], pcbnew.DEGREES_T))
        for pad in part["c_pads"]:
            _smd_pad(cf, pad["num"], pad["lx"], 0.0, C_PAD_SZ[0], C_PAD_SZ[1], net(pad["net"]), paste=False)
        _courtyard(cf, 1.6)

        # Button number just outside the body, on the outward side.
        # Order is BUTTONS: clockwise from 12 o'clock. Edit that table to renumber.
        num_x, num_y = world(ang, 8.0, 0.0)
        label = "10" if n == 10 else str(n)
        _add_text(board, pcbnew.F_SilkS, label, num_x, num_y, ang - 90, 1.0, 0.15)
        if n == 10:
            zx, zy = world(ang, 8.0, 2.05)
            _add_text(board, pcbnew.F_SilkS, "0", zx, zy, ang - 90, 0.9, 0.12)
        # Clear '+' on the anode hole (the one toward the resistor), both sides.
        # The body is symmetric; Clark meters the LED and drops the + leg here.
        for layer in (pcbnew.F_SilkS, pcbnew.B_SilkS):
            _add_line(board, layer, world(ang, 1.75, 6.50), world(ang, 3.35, 6.50), 0.18)
            _add_line(board, layer, world(ang, 2.55, 5.70), world(ang, 2.55, 7.30), 0.18)

    # Header. Pads in the footprint's own coordinates; rotation 180.
    hf = _fp_basics(board, "J1", "PinHeader_2x13_RA", pcbnew.FP_THROUGH_HOLE)
    hf.SetPosition(v2(*to_k(HDR_X, HDR_Y)))
    hf.SetOrientation(pcbnew.EDA_ANGLE(180, pcbnew.DEGREES_T))
    for pad in model["header_pads"]:
        lx, ly = header_local(pad["pin"])
        p = pcbnew.PAD(hf)
        p.SetNumber(pad["num"])
        p.SetAttribute(pcbnew.PAD_ATTRIB_PTH)
        # Round, including pin 1. A square corner on the tongue fails the
        # 0.5 mm copper-to-edge rule. Pin 1 is the silk "1".
        p.SetShape(pcbnew.PAD_SHAPE_CIRCLE)
        p.SetSize(pcbnew.VECTOR2I(iu(HDR_PAD_D), iu(HDR_PAD_D)))
        p.SetDrillSize(pcbnew.VECTOR2I(iu(HDR_DRILL), iu(HDR_DRILL)))
        p.SetLayerSet(p.PTHMask())
        p.SetFPRelativePosition(v2(lx, -ly))
        hf.Add(p)
        p.SetNet(net(pad["net"]))
        got = p.GetPosition()
        exp = to_k(pad["x"], pad["y"])
        if abs(pcbnew.ToMM(got.x) - exp[0]) > 0.02 or abs(pcbnew.ToMM(got.y) - exp[1]) > 0.02:
            raise SystemExit(f"J1 pin {pad['pin']} mismatch got {(pcbnew.ToMM(got.x), pcbnew.ToMM(got.y))} {exp}")
    # Body outline on the back, hanging in local +X (math -X after the 180 rotation).
    body = [(2.2, -1.4), (12.6, -1.4), (12.6, 31.9), (2.2, 31.9)]
    for i in range(4):
        sh = pcbnew.PCB_SHAPE(hf)
        sh.SetShape(pcbnew.SHAPE_T_SEGMENT)
        sh.SetStart(v2(*body[i]))
        sh.SetEnd(v2(*body[(i + 1) % 4]))
        sh.SetLayer(pcbnew.B_Fab)
        sh.SetWidth(iu(0.1))
        hf.Add(sh)
    _courtyard_pts(hf, [(-1.6, -1.7), (13.2, -1.7), (13.2, 32.3), (-1.6, 32.3)])

    # Pin labels on the back, one per pin. B labels sit just outside the odd
    # column; L labels sit just inside the even column, toward the hole.
    for pad in model["header_pads"]:
        if pad["pin"] % 2 == 1:
            lx = pad["x"] + 1.35
        else:
            lx = pad["x"] - 1.15
        _add_text(board, pcbnew.B_SilkS, pad["label"], lx, pad["y"], 90, 0.55, 0.12, mirror=True)
    # Pin-1 marker, back and front.
    p1 = model["header_pads"][0]
    _add_text(board, pcbnew.B_SilkS, "1", p1["x"] + 1.35, p1["y"] + 1.15, 0, 0.6, 0.12, mirror=True)
    _add_text(board, pcbnew.F_SilkS, "1", p1["x"], p1["y"] + 1.35, 0, 0.7, 0.12)
    _add_text(board, pcbnew.B_SilkS, "J1 BACK", 10.2, 0.0, 90, 0.8, 0.12, mirror=True)

    # 12 o'clock mark, matching the DXF +Y (top pocket). Arrow on the axis,
    # words in the gap so they are not hidden under button 1.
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
        _courtyard(mf, MOUNT_D / 2 + 0.25)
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
        ds.m_MinClearance = iu(0.15)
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
    jpins = []
    for pin_n in range(1, 27):
        jpins.append(pin(str(pin_n), str(pin_n), 0, (pin_n - 1) * 2.54, 180))
    libs.append(f"""\t(symbol "dial-board:J"
\t\t(pin_names (offset 1.016) hide)
\t\t(exclude_from_sim no)
\t\t(in_bom yes)
\t\t(on_board yes)
{prop("Reference", "J", 5.08, -2.54)}
{prop("Value", "PinHeader_2x13_RA", 7.62, 33)}
{prop("Footprint", "dial-board:PinHeader_2x13_RA_Back", 0, 0, True)}
{prop("Datasheet", "~", 0, 0, True)}
\t\t(symbol "J_0_1"
\t\t\t(rectangle (start 0 -1.27) (end 5.08 66.04)
\t\t\t\t(stroke (width 0.254) (type default))
\t\t\t\t(fill (type background))
\t\t\t)
\t\t)
\t\t(symbol "J_1_1"
{chr(10).join(jpins)}
\t\t)
\t)""")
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
        wires.append(f"""\t(wire
\t\t(pts (xy {x1} {y1}) (xy {x2} {y2}))
\t\t(stroke (width 0) (type default))
\t\t(uuid "{u()}")
\t)""")

    def label(name, x, y):
        wires.append(f"""\t(label "{name}"
\t\t(at {x} {y} 0)
\t\t(effects (font (size 1.27 1.27)) (justify left bottom))
\t\t(uuid "{u()}")
\t)""")

    def inst(lib_id, ref, value, x, y, su, dnp=False, footprint=""):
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
\t\t\t(at {x} {y - 2.54} 0)
\t\t\t(effects (font (size 1.27 1.27)))
\t\t)
\t\t(property "Value" "{value}"
\t\t\t(at {x} {y + 2.54} 0)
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

    for i, (n, _ang) in enumerate(BUTTONS):
        col = 30.0 + i * 35.0
        sy = 55.0
        su = sym_uuids[f"SW{n}"]
        body.append(inst("dial-board:SW_LED", f"SW{n}", "SW_LED_12mm", col, sy, su,
                         footprint="dial-board:SW_LED_12mm_peg"))
        # BTN pin (col, sy-10.16)
        wire(col, sy - 10.16, col, sy - 15.24)
        label(f"BTN{n}", col, sy - 15.24)
        # GND pin
        wire(col, sy + 10.16, col, sy + 15.24)
        gnd_at(col, sy + 15.24)
        # Anode to resistor
        wire(col + 10.16, sy - 2.54, col + 20.32, sy - 2.54)
        # Resistor origin so pin 1 is at (col+20.32, sy-2.54): origin y = that + 3.81
        ry = sy - 2.54 + 3.81
        rx = col + 20.32
        body.append(inst("dial-board:R", f"R{n}", str(RES_OHM), rx, ry, sym_uuids[f"R{n}"],
                         footprint="dial-board:R_0805"))
        wire(rx, ry + 3.81, rx, ry + 8.89)
        label(f"LED{n}", rx, ry + 8.89)
        # Cathode to GND
        wire(col + 10.16, sy + 2.54, col + 15.24, sy + 2.54)
        gnd_at(col + 15.24, sy + 2.54)
        # Cap to the left
        cx, cy = col - 12.7, sy
        body.append(inst("dial-board:C", f"C{n}", "100nF", cx, cy, sym_uuids[f"C{n}"],
                         dnp=True, footprint="dial-board:C_0805"))
        wire(cx, cy - 3.81, cx, cy - 8.89)
        label(f"BTN{n}", cx, cy - 8.89)
        wire(cx, cy + 3.81, cx, cy + 7.62)
        gnd_at(cx, cy + 7.62)

    # Connector
    jx, jy = 400.0, 25.0
    body.append(inst("dial-board:J", "J1", "PinHeader_2x13_RA", jx, jy, sym_uuids["J1"],
                     footprint="dial-board:PinHeader_2x13_RA_Back"))
    for pin_n in range(1, 27):
        y = jy + (pin_n - 1) * 2.54
        wire(jx, y, jx - 12.7, y)
        if pin_n <= 20:
            nn = (pin_n + 1) // 2
            kind = "B" if pin_n % 2 else "L"
            label(net_name(kind, nn), jx - 12.7, y)
        else:
            gnd_at(jx - 12.7, y)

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
\t\t(comment 1 "10 white-LED buttons, 100 ohm, back 2x13 right-angle pin header")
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
        "min_clearance": 0.15,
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
    for part_n, _ in BUTTONS:
        for kind, gpio_map, signal in (
            ("B", BTN_GPIO, "button (to GND)"),
            ("L", LED_GPIO, "LED anode (GPIO high)"),
        ):
            pin = pin_for(kind, part_n)
            x, y = header_world(pin)
            rows.append({
                "header_pin": pin,
                "silk": ("B%d" % part_n) if kind == "B" else ("L%d" % part_n),
                "net": net_name(kind, part_n),
                "signal": signal,
                "esp32_gpio": gpio_map[part_n],
                "x_mm": round(x, 2),
                "y_mm": round(y, 2),
            })
    for pin in range(21, 27):
        x, y = header_world(pin)
        rows.append({
            "header_pin": pin,
            "silk": "GND",
            "net": "GND",
            "signal": "ground",
            "esp32_gpio": "GND",
            "x_mm": round(x, 2),
            "y_mm": round(y, 2),
        })
    with path.open("w", newline="") as f:
        w = csv.DictWriter(f, fieldnames=list(rows[0].keys()))
        w.writeheader()
        w.writerows(rows)
    print("wiring", path)


def write_bom(path: Path):
    path.parent.mkdir(parents=True, exist_ok=True)
    rows = [
        ["SW1-SW10", "10", "12x12 mm 6-pin illuminated tactile, white LED, SZBUHNA / Amazon B0F2P86CCR",
         "hand solder", "",
         "Metered: each leg is shorted to the leg 12.5 mm across the body; "
         "the switch closes between the 5 mm neighbours only when pressed. "
         "Both legs of each 12.5 mm pair are tied to the same net, so the switch works either way. "
         "Before soldering, meter each LED on the diode setting and orient the part so the + leg goes in the silk + hole (the hole on the resistor side)."],
        ["R1-R10", "10", f"{RES_OHM} ohm 1% 0805 (fitted)", "JLCPCB SMT", "C17561",
         "White LEDs (metered, faint on diode test). "
         "Change RES_OHM at the top of tools/gen_dial_board.py and regenerate. "
         "Alternate: 220 ohm for red or green. "
         "Example LCSC C17561 is 100 ohm 1% 0805; confirm the basic-part number at order time."],
        ["R alt", "10", "220 ohm 1% 0805", "substitute, do not fit both", "C17513",
         "Not fitted. Use instead of 100 ohm if the LEDs are changed to red or green."],
        ["C1-C10", "10", "100 nF 0805", "do not place", "C1525",
         "Debounce capacitors, DNP. Firmware already uses internal pull-ups. Footprints are on the board if a contact chatters."],
        ["J1", "1", "Pin header 2x13 male right-angle 2.54 mm, unshrouded", "hand solder on BACK", "",
         "Fitted option. Body and Dupont pins point into the centre hole. "
         "Straight 2x13 is the taller alternate; see the README stack-height table. Do not fit both."],
        ["J1 alt", "1", "Pin header 2x13 male vertical 2.54 mm, unshrouded", "alternate, not fitted", "",
         "Only if the case has ~16 mm clear behind the dial. Same pinout."],
        ["MH1-MH4", "4", "M2.5 screw, 2.7 mm clearance hole (M2 also fits)", "case hardware", "",
         "NPTH. 5 mm diameter keepout. Screw length depends on the printed posts."],
        ["jumpers", "1", "Female-female Dupont jumper strip, peelable, 20 cm", "wiring", "",
         "26 wires if every pin including the extra GND pins is used. 21 is the electrical minimum; use at least two GND wires."],
    ]
    with path.open("w", newline="") as f:
        w = csv.writer(f)
        w.writerow(["Designators", "Qty", "Value", "Fit", "LCSC example", "Note"])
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
    # Keep only the ten resistors in the JLCPCB CPL.
    lines = pos.read_text().splitlines()
    header, *rest = lines
    kept = [ln for ln in rest if ln.startswith('"R') or ln.startswith("R")]
    cpl = ROOT / "fab" / "dial-board-cpl.csv"
    cpl.write_text("\n".join([header, *kept]) + "\n")
    print("cpl rows", len(kept))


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
    top_png = img / "dial-board-top.png"
    bot_png = img / "dial-board-bottom.png"
    svg_to_png(top_svg, top_png)
    svg_to_png(bot_svg, bot_png)
    ART.mkdir(parents=True, exist_ok=True)
    for src in (top_png, bot_png, img / "route-debug.svg"):
        if src.exists():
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


def _assert_metered_switch():
    """Clark's meter: 12.5 mm pairs are the internal shorts; 5 mm pairs are the contact."""
    pads = switch_pads(0.0)["pads"]
    by_num = {}
    for pad in pads:
        by_num.setdefault(pad["num"], []).append(pad)
    for num, role in (("1", "BTN"), ("2", "GND")):
        a, b = by_num[num]
        dist = math.hypot(a["lx"] - b["lx"], a["ly"] - b["ly"])
        if abs(dist - 12.5) > 0.05 or a["role"] != role or b["role"] != role:
            raise SystemExit(f"pad {num} is not a 12.5 mm {role} pair ({dist:.2f} mm)")
    for lx in (-6.25, 6.25):
        pair = [p for p in pads if abs(p["lx"] - lx) < 0.01 and p["num"] in ("1", "2")]
        dist = abs(pair[0]["ly"] - pair[1]["ly"])
        if abs(dist - 5.0) > 0.05 or pair[0]["role"] == pair[1]["role"]:
            raise SystemExit(f"5 mm neighbours at x={lx} are not the switch contact")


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
            elif gap < -0.02:
                problems.append(f"{what} hits {name} by {-gap:.2f} mm")

    # Silkscreen: numbers, polarity mark, orientation text, arrow, pin labels, rings.
    silk = []
    for part in model["parts"]:
        ang = part["angle"]
        silk.append((*world(ang, 8.0, 0.0), 0.65, "num"))
        for lx, ly in ((1.75, 6.50), (3.35, 6.50), (2.55, 5.70), (2.55, 7.30)):
            silk.append((*world(ang, lx, ly), 0.12, "+"))
        if part["n"] == 10:
            silk.append((*world(ang, 8.0, 2.05), 0.55, "0"))
    silk.append((36.6 * math.cos(rad(108)), 36.6 * math.sin(rad(108)), 1.15, "TOP"))
    for x, y in ((0.0, 37.85), (-0.50, 37.50), (0.50, 37.50), (0.0, 37.15)):
        silk.append((x, y, 0.12, "arrow"))
    for pad in model["header_pads"]:
        lx = pad["x"] + (1.35 if pad["pin"] % 2 else -1.15)
        silk.append((lx, pad["y"], 0.40, pad["label"]))
    silk.append((model["header_pads"][0]["x"], model["header_pads"][0]["y"] + 1.35, 0.45, "pin1"))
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
    """1:1 drawing on US Letter. 1 mm = 72/25.4 pt. Y-up, so math coordinates map directly."""
    pt = 72.0 / 25.4
    page_w, page_h = 612.0, 792.0
    ox, oy = page_w / 2.0, page_h / 2.0 + 10

    def X(x):
        return ox + x * pt

    def Y(y):
        return oy + y * pt

    cmds = ["0.4 w", "0 0 0 RG", "0 0 0 rg"]

    def stroke_ring(coords):
        pts = [(X(x), Y(y)) for x, y in ring_pts(coords)]
        if not pts:
            return
        cmds.append("%.2f %.2f m" % pts[0])
        for x, y in pts[1:]:
            cmds.append("%.2f %.2f l" % (x, y))
        cmds.append("h S")

    def circle(x, y, r, stroke=True, fill=False):
        # Four-cubic circle.
        k = 0.5522847498
        cx, cy, rr = X(x), Y(y), r * pt
        cmds.append("%.2f %.2f m" % (cx + rr, cy))
        cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx + rr, cy + k * rr, cx + k * rr, cy + rr, cx, cy + rr))
        cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx - k * rr, cy + rr, cx - rr, cy + k * rr, cx - rr, cy))
        cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx - rr, cy - k * rr, cx - k * rr, cy - rr, cx, cy - rr))
        cmds.append("%.2f %.2f %.2f %.2f %.2f %.2f c" % (cx + k * rr, cy - rr, cx + rr, cy - k * rr, cx + rr, cy))
        cmds.append("b" if fill else "s")

    cmds.append("1.1 w")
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
            pass
    for pad in model["header_pads"]:
        circle(pad["x"], pad["y"], pad["drill"] / 2)
    # Pad copper, so Clark can see where the legs land, not only the drills.
    cmds.append("0.6 0.15 0.1 RG")
    cmds.append("0.25 w")
    for part in model["parts"]:
        for pad in part["pads"] + part["r_pads"] + part["c_pads"]:
            circle(pad["x"], pad["y"], pad["r"])
    for pad in model["header_pads"]:
        circle(pad["x"], pad["y"], pad["r"])
    cmds.append("0 0 0 RG")

    def text(s, x_pt, y_pt, size=9):
        safe = s.replace("\\", "\\\\").replace("(", "\\(").replace(")", "\\)")
        cmds.append("BT /F1 %.1f Tf %.2f %.2f Td (%s) Tj ET" % (size, x_pt, y_pt, safe))

    text("PRINT AT 100% / ACTUAL SIZE", 36, 748, 14)
    text("Do not use fit-to-page or shrink-to-fit.", 36, 730, 11)
    text("Check the 50 mm bar with a ruler before poking switch legs through the paper.", 36, 714, 10)
    text("Black = outline and drills. Red = copper pads. Arrow is 12 o'clock / DXF +Y.", 36, 698, 9)
    # 50 mm scale bar, lower left, with end ticks.
    bar_x, bar_y = 72.0, 48.0
    bar_w = 50.0 * pt
    cmds.append("1.2 w")
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x, bar_y, bar_x + bar_w, bar_y))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x, bar_y - 6, bar_x, bar_y + 6))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (bar_x + bar_w, bar_y - 6, bar_x + bar_w, bar_y + 6))
    text("0", bar_x - 8, bar_y + 10, 9)
    text("50 mm", bar_x + bar_w - 18, bar_y + 10, 9)
    # 12 o'clock arrow, in page space, just outside the outline.
    cmds.append("0.8 w")
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(0), Y(39.2), X(0), Y(42.5)))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(-1.2), Y(41.2), X(0), Y(42.5)))
    cmds.append("%.2f %.2f m %.2f %.2f l S" % (X(1.2), Y(41.2), X(0), Y(42.5)))
    text("TOP / 12 o'clock", X(-14), Y(43.4), 8)
    text("+ marks the anode hole (resistor side). Meter the LED; the switch works either way.", 36, 682, 9)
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
    sym_uuids["J1"] = _uid()
    sym_uuids["FLG"] = _uid()
    sch = ROOT / "dial-board.kicad_sch"
    write_schematic(sch, sym_uuids)
    (ROOT / "sym").mkdir(exist_ok=True)
    write_sym_lib(ROOT / "sym" / "dial-board.kicad_sym")
    write_project(ROOT / "dial-board.kicad_pro")
    write_fp_table()
    write_tables(ROOT / "wiring.csv")
    write_bom(ROOT / "fab" / "dial-board-bom.csv")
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
