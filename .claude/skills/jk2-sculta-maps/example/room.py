#!/usr/bin/env python3
"""Example level: a hall with a side room through a doorway, a balcony reached with the use key, light strips.
Writes build/room.sculta. Sculta is Z-up, metres; the game's player is 1.8 m tall and 0.85 m wide.
Every brush gets a slot with mat("slot"): the slot name is the key in tex/room.json."""
import os

L, SLOTS = [], []
COLOUR = {"floor": (0.26, 0.27, 0.3), "wall": (0.3, 0.3, 0.29), "ceiling": (0.2, 0.2, 0.22), "trim": (0.22, 0.22, 0.24),
          "console": (0.25, 0.25, 0.28), "door": (0.3, 0.3, 0.32), "lamp": (0.85, 0.9, 1.0), "red": (1.0, 0.3, 0.2)}
GLOW = {"lamp": 3.0, "red": 2.0}


def f(v):
    return f"{v:.4f}".rstrip("0").rstrip(".") or "0"


def mat(slot):
    if slot not in SLOTS:
        SLOTS.append(slot)
    c = COLOUR[slot]
    # a tiny roughness step per slot: Sculta merges materials with equal parameters (and their names)
    s = f'mat("{slot}", color=({f(c[0])}, {f(c[1])}, {f(c[2])}), roughness={0.5 + SLOTS.index(slot) * 0.003:.3f}'
    if slot in GLOW:
        s += f", emissive=({f(c[0])}, {f(c[1])}, {f(c[2])}), emissive_strength={GLOW[slot]}"
    return s + ")"


def box(slot, size, at):
    """One brush per line. size and at (the centre) in metres."""
    if min(size) <= 0:
        return
    L.append(f"b{len(L) + 1} = box({f(size[0])}, {f(size[1])}, {f(size[2])}, at=({f(at[0])}, {f(at[1])}, {f(at[2])}))"
             f" | {mat(slot)}")


T, H = 0.3, 4.0                          # wall thickness, hall height
# hall: x -5..5, y 0..12
box("floor", (10, 12, 0.2), (0, 6, -0.1))
box("ceiling", (10, 12, 0.2), (0, 6, H + 0.1))
box("wall", (10 + 2 * T, T, H + 0.4), (0, -T / 2, H / 2))                # back
box("wall", (10 + 2 * T, T, H + 0.4), (0, 12 + T / 2, H / 2))           # front
box("wall", (T, 12, H + 0.4), (-5 - T / 2, 6, H / 2))                    # left
# right wall with a doorway 2 m wide, 3 m high at y 5..7, into the side room
box("wall", (T, 5, H + 0.4), (5 + T / 2, 2.5, H / 2))
box("wall", (T, 5, H + 0.4), (5 + T / 2, 9.5, H / 2))
box("wall", (T, 2, H - 3.0 + 0.2), (5 + T / 2, 6, 3.0 + (H - 3.0) / 2 + 0.1))
for y in (5.0, 7.0):                                                      # door frame
    box("door", (0.5, 0.15, 3.0), (5 + T / 2, y + (0.075 if y < 6 else -0.075), 1.5))
box("door", (0.5, 2.0, 0.15), (5 + T / 2, 6, 3.0 - 0.075))
# side room: x 5.3..11.3, y 2..10, 3.2 m high
box("floor", (6, 8, 0.2), (8.3, 6, -0.1))
box("ceiling", (6, 8, 0.2), (8.3, 6, 3.3))
box("wall", (6 + T, T, 3.6), (8.3 + T / 2, 2 - T / 2, 1.6))
box("wall", (6 + T, T, 3.6), (8.3 + T / 2, 10 + T / 2, 1.6))
box("wall", (T, 8, 3.6), (11.3 + T / 2, 6, 1.6))
box("console", (0.6, 3.0, 1.0), (11.0, 6, 0.5))                         # console along the far wall
box("red", (0.05, 2.6, 0.08), (10.68, 6, 1.02))
# balcony along the back wall, 3 m up, with a rail
box("floor", (10, 2.5, 0.25), (0, 1.25, 2.875))
box("trim", (10, 0.12, 1.0), (0, 2.5, 3.5))
for x in (-4.5, -1.5, 1.5, 4.5):                                          # its columns
    box("trim", (0.3, 0.3, 2.75), (x, 2.35, 1.375))
# light strips under the ceiling and a trim line along the walls
for y in (3.5, 6.5, 9.5):
    box("lamp", (6.0, 0.25, 0.06), (0, y, H - 0.03))
box("lamp", (3.0, 0.25, 0.06), (8.3, 6, 3.17))
for x in (-5 + 0.06, 5 - 0.06):
    box("trim", (0.12, 12, 0.3), (x, 6, 0.15))

os.makedirs("build", exist_ok=True)
open("build/room.sculta", "w").write("\n".join(L) + "\n")
print(len(L), "brushes, slots:", SLOTS)
