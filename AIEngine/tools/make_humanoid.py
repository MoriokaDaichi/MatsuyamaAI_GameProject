#!/usr/bin/env python3
"""Generate the rigged, animated low-poly humanoid test asset (assets/models/humanoid.glb).

Run from the AIEngine directory (Blender 4.5, headless):

    blender --background --python tools\\make_humanoid.py

Optional preview render (written under AIEngine/shots/, which is git-ignored):

    blender --background --python tools\\make_humanoid.py -- --preview [png_path] [Action] [frame]

The script is self-contained and deterministic: it builds the mesh, materials,
armature, vertex weights and the two looping actions ("Idle", "Walk") from scratch,
then exports a single binary glTF (.glb) without Draco. No external textures,
no machine-specific paths and no user preferences are required.

Conventions
-----------
* Blender is Z-up; the character faces -Y in Blender, which the glTF exporter
  (+Y up) turns into the engine convention: +Z forward, +Y up, +X to the character's
  left. Feet rest on y = 0, the character is centred on X = 0, total height 1.80 m.
* Armature bone names: Hips, Spine, Chest, Neck, Head, UpperArm.L/R, LowerArm.L/R,
  UpperLeg.L/R, LowerLeg.L/R, Foot.L/R (15 bones). Hands are skinned to LowerArm.*.
* Actions: "Idle" (2.0 s loop, 48 frames @ 24 fps) and "Walk" (1.0 s loop, 24 frames).
  Both loop seamlessly: the last key is identical to the first key.
* The walk cycle is "in place" (no root translation); the game moves the character.

Layout (worktree-relative):
    AIEngine/tools/make_humanoid.py      <- this file
    AIEngine/assets/models/humanoid.glb  <- generated output
"""

from __future__ import annotations

import math
import sys
from pathlib import Path

import bmesh
import bpy
from mathutils import Matrix, Vector

# ---------------------------------------------------------------------------
# Paths (everything is resolved relative to this file; no absolute paths)
# ---------------------------------------------------------------------------
TOOLS_DIR = Path(__file__).resolve().parent
AIENGINE_DIR = TOOLS_DIR.parent
OUTPUT_GLB = AIENGINE_DIR / "assets" / "models" / "humanoid.glb"
DEFAULT_PREVIEW_PNG = AIENGINE_DIR / "shots" / "humanoid_preview.png"
PREVIEW_RESOLUTION = (720, 900)
PREVIEW_SAMPLES = 32

FPS = 24
MESH_NAME = "Humanoid"
ARMATURE_NAME = "Armature"
RIG_DATA_NAME = "HumanoidRig"

# ---------------------------------------------------------------------------
# Materials: simple PBR base colours (given as sRGB hex, stored linear for glTF)
# ---------------------------------------------------------------------------
MATERIAL_ORDER = ["Jacket", "Trim", "Pants", "Boots", "Skin", "Helmet", "Visor", "Accent"]
MATERIAL_SPECS = {
    # name      sRGB hex   metallic roughness  optional emission
    "Jacket": dict(hex="#2AA7BD", metallic=0.0, roughness=0.62),
    "Trim": dict(hex="#175A6B", metallic=0.0, roughness=0.55),
    "Pants": dict(hex="#262D3D", metallic=0.0, roughness=0.80),
    "Boots": dict(hex="#16181E", metallic=0.05, roughness=0.55),
    "Skin": dict(hex="#F2C7A0", metallic=0.0, roughness=0.70),
    "Helmet": dict(hex="#1D2D3A", metallic=0.15, roughness=0.42),
    "Visor": dict(hex="#0B2E3A", metallic=0.0, roughness=0.20, emission="#45E0FF", emission_strength=2.5),
    "Accent": dict(hex="#F28C28", metallic=0.0, roughness=0.45),
}


def _srgb_to_linear(c: float) -> float:
    if c <= 0.04045:
        return c / 12.92
    return ((c + 0.055) / 1.055) ** 2.4


def hex_to_linear_rgba(hex_color: str) -> tuple[float, float, float, float]:
    h = hex_color.lstrip("#")
    r, g, b = (int(h[i : i + 2], 16) / 255.0 for i in (0, 2, 4))
    return (_srgb_to_linear(r), _srgb_to_linear(g), _srgb_to_linear(b), 1.0)


# ---------------------------------------------------------------------------
# Skeleton definition
#   (name, head, tail, parent, connected)   -- armature space == Blender world (Z up)
# ---------------------------------------------------------------------------
BONES = [
    ("Hips", (0.0, 0.0, 0.930), (0.0, 0.0, 1.040), None, False),
    ("Spine", (0.0, 0.0, 1.040), (0.0, 0.0, 1.190), "Hips", True),
    ("Chest", (0.0, 0.0, 1.190), (0.0, 0.0, 1.430), "Spine", True),
    ("Neck", (0.0, 0.0, 1.430), (0.0, 0.0, 1.530), "Chest", True),
    ("Head", (0.0, 0.0, 1.530), (0.0, 0.0, 1.790), "Neck", True),
    ("UpperArm.L", (0.235, 0.0, 1.395), (0.275, 0.0, 1.115), "Chest", False),
    ("LowerArm.L", (0.275, 0.0, 1.115), (0.308, 0.0, 0.858), "UpperArm.L", True),
    ("UpperArm.R", (-0.235, 0.0, 1.395), (-0.275, 0.0, 1.115), "Chest", False),
    ("LowerArm.R", (-0.275, 0.0, 1.115), (-0.308, 0.0, 0.858), "UpperArm.R", True),
    ("UpperLeg.L", (0.100, 0.0, 0.930), (0.100, 0.0, 0.500), "Hips", False),
    ("LowerLeg.L", (0.100, 0.0, 0.500), (0.100, 0.0, 0.105), "UpperLeg.L", True),
    ("Foot.L", (0.100, 0.0, 0.105), (0.100, -0.170, 0.035), "LowerLeg.L", True),
    ("UpperLeg.R", (-0.100, 0.0, 0.930), (-0.100, 0.0, 0.500), "Hips", False),
    ("LowerLeg.R", (-0.100, 0.0, 0.500), (-0.100, 0.0, 0.105), "UpperLeg.R", True),
    ("Foot.R", (-0.100, 0.0, 0.105), (-0.100, -0.170, 0.035), "LowerLeg.R", True),
]
BONE_NAMES = [b[0] for b in BONES]


# ---------------------------------------------------------------------------
# Low-poly primitive helpers. Each returns (verts, faces) with local indices.
# Winding is fixed later by recalculating outward normals per closed island.
# ---------------------------------------------------------------------------
def loft(rings, mirror_x: float = 1.0):
    """Closed loft through horizontal rectangular rings (bottom -> top).

    Each ring is (z, width_x, depth_y, center_y[, center_x]).
    """
    verts = []
    for ring in rings:
        z, w, d, cy = ring[0], ring[1], ring[2], ring[3]
        cx = (ring[4] if len(ring) > 4 else 0.0) * mirror_x
        hw, hd = w * 0.5, d * 0.5
        verts.extend(
            [
                (cx - hw, cy - hd, z),
                (cx + hw, cy - hd, z),
                (cx + hw, cy + hd, z),
                (cx - hw, cy + hd, z),
            ]
        )
    n = len(rings)
    faces = [(3, 2, 1, 0)]
    for i in range(n - 1):
        a, b = i * 4, (i + 1) * 4
        for k in range(4):
            k2 = (k + 1) % 4
            faces.append((a + k, a + k2, b + k2, b + k))
    t = (n - 1) * 4
    faces.append((t, t + 1, t + 2, t + 3))
    return verts, faces


def box(center, size):
    """Axis-aligned box given by centre (x, y, z) and full size (sx, sy, sz)."""
    cx, cy, cz = center
    hx, hy, hz = size[0] * 0.5, size[1] * 0.5, size[2] * 0.5
    verts = [
        (cx - hx, cy - hy, cz - hz),
        (cx + hx, cy - hy, cz - hz),
        (cx + hx, cy + hy, cz - hz),
        (cx - hx, cy + hy, cz - hz),
        (cx - hx, cy - hy, cz + hz),
        (cx + hx, cy - hy, cz + hz),
        (cx + hx, cy + hy, cz + hz),
        (cx - hx, cy + hy, cz + hz),
    ]
    faces = [(0, 1, 2, 3), (4, 5, 6, 7), (0, 1, 5, 4), (1, 2, 6, 5), (2, 3, 7, 6), (3, 0, 4, 7)]
    return verts, faces


def prism(p0, p1, r0, r1, segments=8):
    """N-gon frustum from p0 (radius r0) to p1 (radius r1)."""
    p0, p1 = Vector(p0), Vector(p1)
    axis = (p1 - p0).normalized()
    ref = Vector((0.0, 1.0, 0.0)) if abs(axis.z) > 0.9 else Vector((0.0, 0.0, 1.0))
    b1 = ref.cross(axis).normalized()
    b2 = axis.cross(b1).normalized()
    phase = math.pi / segments  # flat faces point along +-X / +-Y for vertical limbs
    verts = []
    for p, r in ((p0, r0), (p1, r1)):
        for k in range(segments):
            a = phase + 2.0 * math.pi * k / segments
            v = p + (math.cos(a) * b1 + math.sin(a) * b2) * r
            verts.append((v.x, v.y, v.z))
    faces = []
    for k in range(segments):
        k2 = (k + 1) % segments
        faces.append((k, k2, segments + k2, segments + k))
    faces.append(tuple(reversed(range(segments))))
    faces.append(tuple(range(segments, 2 * segments)))
    return verts, faces


def icosphere(center, radius):
    """Low-poly icosahedron (12 verts, 20 triangles) used for ball joints."""
    t = (1.0 + math.sqrt(5.0)) / 2.0
    raw = [
        (-1, t, 0), (1, t, 0), (-1, -t, 0), (1, -t, 0),
        (0, -1, t), (0, 1, t), (0, -1, -t), (0, 1, -t),
        (t, 0, -1), (t, 0, 1), (-t, 0, -1), (-t, 0, 1),
    ]
    faces = [
        (0, 11, 5), (0, 5, 1), (0, 1, 7), (0, 7, 10), (0, 10, 11),
        (1, 5, 9), (5, 11, 4), (11, 10, 2), (10, 7, 6), (7, 1, 8),
        (3, 9, 4), (3, 4, 2), (3, 2, 6), (3, 6, 8), (3, 8, 9),
        (4, 9, 5), (2, 4, 11), (6, 2, 10), (8, 6, 7), (9, 8, 1),
    ]
    c = Vector(center)
    verts = [tuple((Vector(v).normalized() * radius) + c) for v in raw]
    return verts, faces


# ---------------------------------------------------------------------------
# Mesh builder: collects geometry, per-face material and per-vertex skin weights
# ---------------------------------------------------------------------------
class MeshBuilder:
    def __init__(self):
        self.verts: list[Vector] = []
        self.faces: list[tuple[int, ...]] = []
        self.face_materials: list[int] = []
        self.weights: list[list[tuple[str, float]]] = []
        self.part_ranges: list[tuple[str, int, int]] = []  # (label, first_vert, last_vert_excl)

    def add(self, verts, faces, material, weights, label=""):
        """weights: bone name, or callable(co) -> list[(bone, weight)], or explicit list."""
        base = len(self.verts)
        for v in verts:
            v = Vector(v)
            self.verts.append(v)
            if callable(weights):
                ws = list(weights(v))
            elif isinstance(weights, str):
                ws = [(weights, 1.0)]
            else:
                ws = list(weights)
            ws = [(b, float(w)) for b, w in ws if w > 0.0]
            total = sum(w for _, w in ws)
            if total <= 0.0:
                raise ValueError(f"part {label!r} has a vertex without weights")
            self.weights.append([(b, w / total) for b, w in ws])  # normalise to sum 1
        mi = MATERIAL_ORDER.index(material)
        for f in faces:
            self.faces.append(tuple(base + i for i in f))
            self.face_materials.append(mi)
        self.part_ranges.append((label, base, len(self.verts)))


# ---------------------------------------------------------------------------
# Character geometry. Blender space: +X = character's left, -Y = forward, +Z = up.
# All parts are closed shells; most are rigidly bound to one bone, only the
# jacket torso blends between Spine and Chest for a smooth waist bend.
# ---------------------------------------------------------------------------
def build_character(mb: MeshBuilder) -> None:
    # ---------------- Pelvis / belt (Hips) ----------------
    mb.add(
        *loft(
            [
                (0.845, 0.315, 0.190, 0.000),  # crotch
                (0.880, 0.360, 0.215, 0.000),
                (0.935, 0.392, 0.228, 0.000),  # widest over the hip joints
                (0.995, 0.350, 0.205, 0.000),
            ]
        ),
        "Pants",
        "Hips",
        label="pelvis",
    )
    mb.add(*loft([(0.990, 0.362, 0.224, 0.000), (1.048, 0.362, 0.224, 0.000)]), "Boots", "Hips", label="belt")
    mb.add(*box((0.0, -0.120, 1.019), (0.078, 0.024, 0.048)), "Accent", "Hips", label="buckle")

    # ---------------- Jacket torso (Spine <-> Chest blend) ----------------
    def jacket_weights(co: Vector):
        z = co.z
        if z <= 1.085:
            return [("Spine", 1.0)]
        if z >= 1.235:
            return [("Chest", 1.0)]
        t = (z - 1.085) / (1.235 - 1.085)
        t = t * t * (3.0 - 2.0 * t)  # smoothstep
        return [("Spine", 1.0 - t), ("Chest", t)]

    mb.add(
        *loft(
            [
                (1.030, 0.325, 0.195, 0.000),  # hem over the belt
                (1.080, 0.322, 0.192, 0.000),  # waist
                (1.150, 0.340, 0.200, 0.000),
                (1.230, 0.385, 0.218, 0.000),
                (1.330, 0.425, 0.232, 0.000),
                (1.420, 0.440, 0.236, 0.000),
                (1.452, 0.400, 0.220, 0.004),  # shoulder slope
            ]
        ),
        "Jacket",
        jacket_weights,
        label="torso",
    )
    # collar (Chest)
    mb.add(
        *loft(
            [
                (1.432, 0.215, 0.205, 0.004),
                (1.470, 0.175, 0.175, 0.004),
                (1.492, 0.135, 0.140, 0.004),
            ]
        ),
        "Trim",
        "Chest",
        label="collar",
    )
    # chest plate + emissive core (Chest)
    mb.add(*box((0.0, -0.118, 1.325), (0.150, 0.030, 0.075)), "Accent", "Chest", label="chest_plate")
    mb.add(*box((0.0, -0.134, 1.325), (0.070, 0.010, 0.036)), "Visor", "Chest", label="chest_core")

    # ---------------- Neck (Neck) ----------------
    mb.add(*prism((0.0, 0.006, 1.430), (0.0, 0.008, 1.548), 0.054, 0.050), "Skin", "Neck", label="neck")

    # ---------------- Head + helmet (Head) ----------------
    mb.add(
        *loft(
            [
                (1.522, 0.168, 0.180, -0.004),  # jaw
                (1.575, 0.205, 0.222, -0.004),
                (1.650, 0.220, 0.236, 0.000),
                (1.720, 0.215, 0.232, 0.004),
                (1.770, 0.190, 0.205, 0.006),  # crown (hidden under helmet)
            ]
        ),
        "Skin",
        "Head",
        label="head",
    )
    mb.add(
        *loft(
            [
                (1.700, 0.238, 0.262, 0.006),
                (1.745, 0.236, 0.258, 0.008),
                (1.772, 0.215, 0.232, 0.010),
                (1.788, 0.160, 0.175, 0.010),
            ]
        ),
        "Helmet",
        "Head",
        label="helmet_shell",
    )
    mb.add(*loft([(1.540, 0.212, 0.056, 0.098), (1.700, 0.238, 0.086, 0.086)]), "Helmet", "Head", label="helmet_back")
    mb.add(*loft([(1.772, 0.040, 0.150, 0.006), (1.800, 0.026, 0.110, 0.004)]), "Accent", "Head", label="helmet_crest")
    for s in (1.0, -1.0):
        mb.add(*box((0.112 * s, 0.018, 1.635), (0.026, 0.115, 0.105)), "Helmet", "Head", label="helmet_ear")
        mb.add(*box((0.127 * s, 0.018, 1.635), (0.010, 0.048, 0.042)), "Accent", "Head", label="helmet_ear_dot")
    mb.add(*box((0.0, -0.114, 1.668), (0.186, 0.034, 0.078)), "Helmet", "Head", label="visor_frame")
    mb.add(*box((0.0, -0.134, 1.668), (0.160, 0.012, 0.050)), "Visor", "Head", label="visor_glass")
    mb.add(
        *loft(
            [
                (1.560, 0.110, 0.045, -0.100),
                (1.596, 0.126, 0.050, -0.102),
                (1.640, 0.120, 0.044, -0.104),
            ]
        ),
        "Trim",
        "Head",
        label="chin_guard",
    )

    # ---------------- Arms (UpperArm.* / LowerArm.*; hands ride on LowerArm.*) ----------------
    for tag, s in (("L", 1.0), ("R", -1.0)):
        ua, la = f"UpperArm.{tag}", f"LowerArm.{tag}"
        # shoulder ball + upper sleeve + sleeve band
        mb.add(*icosphere((0.235 * s, 0.0, 1.395), 0.082), "Trim", ua, label="shoulder_ball")
        a = Vector((0.233 * s, 0.0, 1.372))
        b = Vector((0.275 * s, 0.0, 1.115))
        mb.add(*prism(a, b, 0.068, 0.057), "Jacket", ua, label="upper_arm")
        mb.add(*prism(a.lerp(b, 0.30), a.lerp(b, 0.44), 0.0697, 0.0682), "Trim", ua, label="sleeve_band")
        # elbow ball + forearm sleeve + cuff
        mb.add(*icosphere((0.275 * s, 0.0, 1.115), 0.061), "Trim", la, label="elbow_ball")
        mb.add(*prism((0.2755 * s, 0.0, 1.108), (0.303 * s, 0.0, 0.893), 0.056, 0.049), "Jacket", la, label="forearm")
        mb.add(*prism((0.301 * s, 0.0, 0.918), (0.308 * s, 0.0, 0.862), 0.054, 0.052), "Trim", la, label="cuff")
        # gloved hand + thumb
        mb.add(
            *loft(
                [
                    (0.745, 0.050, 0.078, -0.006, 0.314),
                    (0.775, 0.062, 0.098, -0.004, 0.313),
                    (0.835, 0.060, 0.092, -0.002, 0.311),
                    (0.868, 0.050, 0.070, 0.000, 0.310),
                ],
                mirror_x=s,
            ),
            "Boots",
            la,
            label="hand",
        )
        mb.add(*box((0.277 * s, -0.024, 0.800), (0.032, 0.042, 0.062)), "Boots", la, label="thumb")

    # ---------------- Legs (UpperLeg.* / LowerLeg.* / Foot.*) ----------------
    for tag, s in (("L", 1.0), ("R", -1.0)):
        ul, ll, ft = f"UpperLeg.{tag}", f"LowerLeg.{tag}", f"Foot.{tag}"
        x = 0.100 * s
        mb.add(*prism((x, 0.0, 0.935), (x, 0.0, 0.505), 0.098, 0.077), "Pants", ul, label="thigh")
        mb.add(*icosphere((x, 0.0, 0.503), 0.080), "Trim", ll, label="knee_ball")
        mb.add(*prism((x, 0.0, 0.506), (x, 0.0, 0.140), 0.074, 0.058), "Pants", ll, label="shin")
        # boot cuff + cuff band + foot + sole + toe cap
        mb.add(
            *loft(
                [
                    (0.082, 0.132, 0.152, 0.000, x),
                    (0.128, 0.130, 0.146, 0.002, x),
                    (0.160, 0.128, 0.140, 0.004, x),
                ]
            ),
            "Boots",
            ft,
            label="boot_cuff",
        )
        mb.add(*loft([(0.140, 0.134, 0.148, 0.003, x), (0.168, 0.132, 0.146, 0.004, x)]), "Trim", ft, label="cuff_band")
        mb.add(
            *loft(
                [
                    (0.022, 0.118, 0.250, -0.050, x),
                    (0.060, 0.118, 0.250, -0.050, x),
                    (0.088, 0.114, 0.210, -0.032, x),
                ]
            ),
            "Boots",
            ft,
            label="foot",
        )
        mb.add(*loft([(0.000, 0.124, 0.262, -0.050, x), (0.024, 0.124, 0.262, -0.050, x)]), "Trim", ft, label="sole")
        mb.add(
            *loft([(0.024, 0.112, 0.060, -0.155, x), (0.072, 0.100, 0.052, -0.150, x)]),
            "Accent",
            ft,
            label="toe_cap",
        )


# ---------------------------------------------------------------------------
# Animation definition
#   Rotations are authored in ARMATURE space (degrees), then converted to each
#   bone's rest-local quaternion, so bone roll never matters:
#     rx: rotation about +X (left-right axis). For an up-pointing bone a positive
#         angle leans forward (-Y); for a down-pointing limb a positive angle
#         swings it backward, a negative angle swings it forward.
#     ry: rotation about +Y. For a down-pointing limb, positive ry tips the limb
#         toward -X (the character's right).
#     rz: rotation about +Z (yaw). Positive rz brings the right shoulder forward.
#   Composition order: Rz @ Rx @ Ry.
#   loc: world-space offset of the Hips bone head in metres (x, y, z).
# ---------------------------------------------------------------------------
IDLE_FRAMES = [0, 12, 24, 36, 48]  # 2.0 s @ 24 fps
IDLE_TRACKS = {
    "Hips": {
        "ry": [0.0, 1.6, 0.0, -1.6, 0.0],
        "rz": [0.0, 1.0, 0.0, -1.0, 0.0],
        "loc": [
            (0.0, 0.0, 0.0),
            (0.006, 0.0, 0.0),
            (0.0, 0.0, 0.0),
            (-0.006, 0.0, 0.0),
            (0.0, 0.0, 0.0),
        ],
    },
    "Spine": {"rx": [0.8, -0.4, -0.8, -0.4, 0.8], "ry": [0.0, -0.5, 0.0, 0.5, 0.0], "rz": [0.0, 1.2, 0.0, -1.2, 0.0]},
    "Chest": {"rx": [0.0, -1.4, -2.2, -1.4, 0.0], "ry": [0.0, -0.6, 0.0, 0.6, 0.0], "rz": [0.0, 1.2, 0.0, -1.2, 0.0]},
    "Neck": {"rx": [-0.4, 0.6, 1.0, 0.6, -0.4]},
    "Head": {"rx": [-0.4, 0.8, 1.4, 0.8, -0.4], "rz": [0.0, 4.0, 0.0, -4.0, 0.0]},
    "UpperArm.L": {"rx": [0.0, -1.0, -2.0, -1.0, 0.0], "ry": [-1.5, -2.5, -3.2, -2.5, -1.5]},
    "UpperArm.R": {"rx": [0.0, -1.0, -2.0, -1.0, 0.0], "ry": [1.5, 2.5, 3.2, 2.5, 1.5]},
    "LowerArm.L": {"rx": [-10.0, -12.0, -13.0, -12.0, -10.0]},
    "LowerArm.R": {"rx": [-10.0, -12.0, -13.0, -12.0, -10.0]},
    # counter-roll the pelvis roll so the legs stay vertical and the feet stay flat
    "UpperLeg.L": {"ry": [0.0, -1.6, 0.0, 1.6, 0.0]},
    "UpperLeg.R": {"ry": [0.0, -1.6, 0.0, 1.6, 0.0]},
}

# ---- Walk cycle -----------------------------------------------------------------
# 24 frames @ 24 fps (1.0 s), 9 keys every 3 frames. Frame 0: LEFT foot strikes in
# front / RIGHT arm swings forward. The legs are solved with a small analytic
# two-bone IK (in the sagittal plane) from foot targets that roll along the
# ground (heel strike -> flat -> heel lift -> toe off -> swing), so the planted
# foot really touches y = 0 in glTF space and the stride reads clearly.
WALK_FRAMES = [0, 3, 6, 9, 12, 15, 18, 21, 24]

# Leg geometry used by the IK (must match BONES / the boot sole in build_character).
THIGH_LEN = 0.430      # hip joint z=0.930 -> knee z=0.500
SHIN_LEN = 0.395       # knee z=0.500 -> ankle joint z=0.105
HIP_JOINT_Z = 0.930
ANKLE_REST_Z = 0.105   # ankle height with the sole flat on the ground (z=0)
SOLE_TOE_YZ = (-0.181, -0.105)  # (y, z) of the sole's front-bottom corner relative to the ankle
SOLE_HEEL_YZ = (0.081, -0.105)  # (y, z) of the sole's back-bottom corner relative to the ankle

# Gait tuning (metres / degrees)
WALK_GROUND_SPEED = 0.058     # in-place "treadmill" travel per frame (~1.4 m/s at 24 fps)
WALK_HEEL_STRIKE_Y = -0.26    # ground position of the heel contact at frame 0 (-Y = forward)
WALK_STRIKE_PITCH = -12.0     # foot pitch at heel strike (negative = toe up)
WALK_TOE_OFF_PITCH = 40.0     # foot pitch at toe-off (positive = heel up / toe down)
WALK_STRIKE_KNEE = 7.0        # knee flexion at heel strike (sets how far the hips drop)
WALK_PASS_KNEE = 5.0          # knee flexion of the support leg at mid-stance (hips highest)
WALK_SWING_TARGETS = [        # (frame, ankle_y, ankle_z, foot_pitch) for frames 15, 18, 21
    (15, 0.210, 0.255, 28.0),   # early swing: heel lifts, knee folds
    (18, -0.005, 0.165, 6.0),   # mid-swing passing under the body
    (21, -0.300, 0.170, -10.0), # late swing: leg reaches forward, heel leads
]


def _sole_point(pitch_deg: float, point_yz) -> tuple[float, float]:
    """Rotate a sole point (relative to the ankle) by the foot pitch about +X."""
    p = math.radians(pitch_deg)
    y, z = point_yz
    return (y * math.cos(p) - z * math.sin(p), y * math.sin(p) + z * math.cos(p))


def _ease_upsample(values5):
    """Cosine-ease 5 keys (frames 0,6,12,18,24) to 9 keys (every 3 frames)."""
    out = []
    for a, b in zip(values5[:-1], values5[1:]):
        out.extend([a, 0.5 * (a + b)])
    out.append(values5[-1])
    return out


def _hip_drop_for_knee(ankle_y: float, ankle_z: float, knee_deg: float) -> float:
    """Hips z offset that yields the requested knee flexion for an ankle target."""
    k = math.radians(knee_deg)
    reach = math.sqrt(THIGH_LEN ** 2 + SHIN_LEN ** 2 + 2.0 * THIGH_LEN * SHIN_LEN * math.cos(k))
    dx = min(abs(ankle_y), reach * 0.999)
    return ankle_z + math.sqrt(reach * reach - dx * dx) - HIP_JOINT_Z


def _solve_leg(ankle_y: float, ankle_z: float, foot_pitch: float, hip_z: float):
    """Planar 2-bone IK. Returns (UpperLeg rx, LowerLeg rx, Foot rx) in degrees."""
    down = hip_z - ankle_z
    d = math.hypot(ankle_y, down)
    d = min(d, THIGH_LEN + SHIN_LEN - 1e-4)
    phi = math.atan2(ankle_y, down)  # hip->ankle direction, positive = backward
    cos_alpha = (THIGH_LEN ** 2 + d * d - SHIN_LEN ** 2) / (2.0 * THIGH_LEN * d)
    alpha = math.acos(max(-1.0, min(1.0, cos_alpha)))
    cos_knee = (THIGH_LEN ** 2 + SHIN_LEN ** 2 - d * d) / (2.0 * THIGH_LEN * SHIN_LEN)
    knee_flex = math.pi - math.acos(max(-1.0, min(1.0, cos_knee)))
    thigh = phi - alpha          # knee bends forward (-Y)
    shin = thigh + knee_flex
    return (
        math.degrees(thigh),
        math.degrees(knee_flex),
        foot_pitch - math.degrees(shin),
    )


def build_walk_tracks():
    """Build the 9-key walk tracks for all animated bones (legs via IK)."""
    frames = WALK_FRAMES
    v = WALK_GROUND_SPEED
    c0 = WALK_HEEL_STRIKE_Y

    # Foot targets for the leg that strikes at frame 0 (stance 0..12, swing 12..24).
    targets = []
    heel_y, heel_z = _sole_point(WALK_STRIKE_PITCH, SOLE_HEEL_YZ)
    targets.append((0, c0 - heel_y, -heel_z, WALK_STRIKE_PITCH))
    flat3 = c0 + 3 * v - SOLE_HEEL_YZ[0]          # flat foot, heel corner carried by the ground
    flat6 = c0 + 6 * v - SOLE_HEEL_YZ[0]
    targets.append((3, flat3, ANKLE_REST_Z, 0.0))
    targets.append((6, flat6, ANKLE_REST_Z, 0.0))
    toe_pivot = flat6 + SOLE_TOE_YZ[0]             # toe contact point once the heel lifts
    toe_y, toe_z = _sole_point(20.0, SOLE_TOE_YZ)
    targets.append((9, toe_pivot + 3 * v - toe_y, -toe_z, 20.0))
    toe_y, toe_z = _sole_point(WALK_TOE_OFF_PITCH, SOLE_TOE_YZ)
    targets.append((12, toe_pivot + 6 * v - toe_y, -toe_z, WALK_TOE_OFF_PITCH))
    targets.extend(WALK_SWING_TARGETS)
    targets.append((24, c0 - heel_y, -heel_z, WALK_STRIKE_PITCH))
    targets.sort(key=lambda t: t[0])

    # Hips height: lowest at the double-support contacts, highest at mid-stance.
    dz_contact = _hip_drop_for_knee(targets[0][1], targets[0][2], WALK_STRIKE_KNEE)
    dz_pass = _hip_drop_for_knee(flat6, ANKLE_REST_Z, WALK_PASS_KNEE)
    hips_z = _ease_upsample([dz_contact, dz_pass, dz_contact, dz_pass, dz_contact])

    # Solve the striking leg at every key, then phase-shift it by half a cycle.
    solved = {}
    for i, f in enumerate(frames):
        t = next(t for t in targets if t[0] == f)
        solved[f] = _solve_leg(t[1], t[2], t[3], HIP_JOINT_Z + hips_z[i])
    leg_a = [solved[f] for f in frames]                       # left leg (strikes at frame 0)
    leg_b = [solved[frames[(i + 4) % 8]] for i in range(9)]   # right leg (half a cycle later)

    def col(rows, idx):
        return [r[idx] for r in rows]

    arm_r_fwd = _ease_upsample([30.0, 2.0, -26.0, 0.0, 30.0])   # right arm forward swing, leads at frame 0
    arm_l_fwd = [arm_r_fwd[(i + 4) % 8] for i in range(9)]      # left arm is in anti-phase
    elbow_r = _ease_upsample([40.0, 18.0, 12.0, 26.0, 40.0])    # elbow flexion (more when the arm is forward)
    elbow_l = [elbow_r[(i + 4) % 8] for i in range(9)]

    tracks = {
        "Hips": {
            "ry": _ease_upsample([0.0, -2.0, 0.0, 2.0, 0.0]),      # swing-side hip drops slightly
            "rz": _ease_upsample([-6.0, 0.0, 6.0, 0.0, -6.0]),     # pelvis rotates with the stride
            "loc": [
                (x, 0.0, z)
                for x, z in zip(_ease_upsample([0.0, 0.012, 0.0, -0.012, 0.0]), hips_z)
            ],
        },
        "Spine": {
            "rx": [4.0] * 9,
            "ry": _ease_upsample([0.0, 0.8, 0.0, -0.8, 0.0]),
            "rz": _ease_upsample([4.0, 0.0, -4.0, 0.0, 4.0]),
        },
        "Chest": {
            "rx": [2.5] * 9,
            "ry": _ease_upsample([0.0, 0.8, 0.0, -0.8, 0.0]),
            "rz": _ease_upsample([4.0, 0.0, -4.0, 0.0, 4.0]),
        },
        "Neck": {"rx": [-2.0] * 9},
        "Head": {"rx": [-4.0] * 9, "rz": _ease_upsample([-2.0, 0.0, 2.0, 0.0, -2.0])},
        "UpperLeg.L": {"rx": col(leg_a, 0)},
        "LowerLeg.L": {"rx": col(leg_a, 1)},
        "Foot.L": {"rx": col(leg_a, 2)},
        "UpperLeg.R": {"rx": col(leg_b, 0)},
        "LowerLeg.R": {"rx": col(leg_b, 1)},
        "Foot.R": {"rx": col(leg_b, 2)},
        "UpperArm.L": {"rx": [-v for v in arm_l_fwd], "ry": [-5.0] * 9},
        "UpperArm.R": {"rx": [-v for v in arm_r_fwd], "ry": [5.0] * 9},
        "LowerArm.L": {"rx": [-v for v in elbow_l]},
        "LowerArm.R": {"rx": [-v for v in elbow_r]},
    }
    return tracks


WALK_TRACKS = build_walk_tracks()


def expand_tracks(frames, tracks):
    """Turn per-channel arrays into a list of (frame, {bone: {rx, ry, rz, loc}})."""
    poses = []
    for i, frame in enumerate(frames):
        pose = {}
        for bone, channels in tracks.items():
            spec = {}
            for key, values in channels.items():
                spec[key] = values[i]
            pose[bone] = spec
        poses.append((frame, pose))
    return poses


# ---------------------------------------------------------------------------
# Blender scene construction
# ---------------------------------------------------------------------------
def reset_scene() -> None:
    bpy.ops.wm.read_factory_settings(use_empty=True)
    scene = bpy.context.scene
    scene.render.fps = FPS
    scene.render.fps_base = 1.0
    scene.frame_start = 0
    scene.frame_end = 48
    scene.unit_settings.system = "METRIC"
    scene.unit_settings.scale_length = 1.0


def make_materials() -> list[bpy.types.Material]:
    mats = []
    for name in MATERIAL_ORDER:
        spec = MATERIAL_SPECS[name]
        mat = bpy.data.materials.new(name)
        mat.use_nodes = True
        tree = mat.node_tree
        if tree is None:
            raise RuntimeError("material node tree was not created: " + name)
        bsdf = next((n for n in tree.nodes if n.type == "BSDF_PRINCIPLED"), None)
        if bsdf is None:
            bsdf = tree.nodes.new("ShaderNodeBsdfPrincipled")
            out = next((n for n in tree.nodes if n.type == "OUTPUT_MATERIAL"), None)
            if out is None:
                out = tree.nodes.new("ShaderNodeOutputMaterial")
            tree.links.new(bsdf.outputs["BSDF"], out.inputs["Surface"])
        bsdf.inputs["Base Color"].default_value = hex_to_linear_rgba(spec["hex"])
        bsdf.inputs["Metallic"].default_value = spec["metallic"]
        bsdf.inputs["Roughness"].default_value = spec["roughness"]
        if "emission" in spec:
            bsdf.inputs["Emission Color"].default_value = hex_to_linear_rgba(spec["emission"])
            bsdf.inputs["Emission Strength"].default_value = spec["emission_strength"]
        else:
            bsdf.inputs["Emission Strength"].default_value = 0.0
        mats.append(mat)
    return mats


def make_mesh_object(mb: MeshBuilder, materials) -> bpy.types.Object:
    mesh = bpy.data.meshes.new(MESH_NAME + "Mesh")
    mesh.from_pydata([tuple(v) for v in mb.verts], [], mb.faces)
    mesh.update()

    # Make every closed shell face outward (consistent CCW winding for glTF).
    bm = bmesh.new()
    bm.from_mesh(mesh)
    bmesh.ops.recalc_face_normals(bm, faces=bm.faces)
    bm.to_mesh(mesh)
    bm.free()
    mesh.update()

    if len(mesh.polygons) != len(mb.face_materials):
        raise RuntimeError("face count changed while fixing normals")

    for mat in materials:
        mesh.materials.append(mat)
    for poly, mi in zip(mesh.polygons, mb.face_materials):
        poly.material_index = mi
        poly.use_smooth = False  # flat shading: crisp low-poly facets

    # Simple box-projected UVs so TEXCOORD_0 exists (no textures are used).
    uv_layer = mesh.uv_layers.new(name="UVMap")
    for poly in mesh.polygons:
        n = poly.normal
        ax, ay, az = abs(n.x), abs(n.y), abs(n.z)
        for li in poly.loop_indices:
            co = mesh.vertices[mesh.loops[li].vertex_index].co
            if ax >= ay and ax >= az:
                u, v = co.y, co.z
            elif ay >= az:
                u, v = co.x, co.z
            else:
                u, v = co.x, co.y
            uv_layer.data[li].uv = (u * 0.5 + 0.5, v * 0.5 + 0.5)
    mesh.update()

    obj = bpy.data.objects.new(MESH_NAME, mesh)
    bpy.context.scene.collection.objects.link(obj)
    return obj


def make_armature() -> bpy.types.Object:
    arm_data = bpy.data.armatures.new(RIG_DATA_NAME)
    arm_obj = bpy.data.objects.new(ARMATURE_NAME, arm_data)
    bpy.context.scene.collection.objects.link(arm_obj)
    bpy.context.view_layer.objects.active = arm_obj
    arm_obj.select_set(True)

    bpy.ops.object.mode_set(mode="EDIT")
    edit_bones = arm_data.edit_bones
    for name, head, tail, parent, connected in BONES:
        eb = edit_bones.new(name)
        eb.head = head
        eb.tail = tail
        eb.roll = 0.0
        if parent is not None:
            eb.parent = edit_bones[parent]
            eb.use_connect = connected
    bpy.ops.object.mode_set(mode="OBJECT")
    arm_obj.select_set(False)

    arm_data.display_type = "OCTAHEDRAL"
    arm_obj.show_in_front = True
    return arm_obj


def bind_mesh(mesh_obj: bpy.types.Object, arm_obj: bpy.types.Object, mb: MeshBuilder) -> None:
    # Explicit vertex groups (normalised weights; every vertex has >= 1 influence).
    groups = {name: mesh_obj.vertex_groups.new(name=name) for name in BONE_NAMES}
    for vi, ws in enumerate(mb.weights):
        for bone, weight in ws:
            if bone not in groups:
                raise RuntimeError(f"unknown bone {bone!r} in weights")
            groups[bone].add([vi], weight, "REPLACE")

    mesh_obj.parent = arm_obj
    mod = mesh_obj.modifiers.new(name="Armature", type="ARMATURE")
    mod.object = arm_obj
    mod.use_vertex_groups = True
    mod.use_bone_envelopes = False


def verify_weights(mesh_obj: bpy.types.Object) -> tuple[int, int]:
    """Return (vertex_count, max_influences) after checking every vertex is skinned."""
    mesh = mesh_obj.data
    max_inf = 0
    for v in mesh.vertices:
        total = 0.0
        count = 0
        for g in v.groups:
            if g.weight > 0.0:
                total += g.weight
                count += 1
        if count == 0 or abs(total - 1.0) > 1e-4:
            raise RuntimeError(f"vertex {v.index} has invalid weights (count={count}, total={total})")
        max_inf = max(max_inf, count)
    return len(mesh.vertices), max_inf


# ---------------------------------------------------------------------------
# Animation authoring
# ---------------------------------------------------------------------------
def armature_rotation_to_local(arm_obj: bpy.types.Object, bone_name: str, rx: float, ry: float, rz: float) -> "Quaternion":
    """Convert an armature-space rotation (degrees, Rz @ Rx @ Ry) to rest-local bone quaternion."""
    rot_world = (
        Matrix.Rotation(math.radians(rz), 3, "Z")
        @ Matrix.Rotation(math.radians(rx), 3, "X")
        @ Matrix.Rotation(math.radians(ry), 3, "Y")
    )
    rest = arm_obj.data.bones[bone_name].matrix_local.to_3x3()
    return (rest.inverted() @ rot_world @ rest).to_quaternion()


def apply_pose(arm_obj: bpy.types.Object, pose: dict) -> None:
    for pb in arm_obj.pose.bones:
        pb.rotation_mode = "QUATERNION"
        spec = pose.get(pb.name, {})
        pb.rotation_quaternion = armature_rotation_to_local(
            arm_obj, pb.name, spec.get("rx", 0.0), spec.get("ry", 0.0), spec.get("rz", 0.0)
        )
        loc = Vector(spec.get("loc", (0.0, 0.0, 0.0)))
        rest = arm_obj.data.bones[pb.name].matrix_local.to_3x3()
        pb.location = rest.inverted() @ loc
        pb.scale = (1.0, 1.0, 1.0)


def action_fcurves(action) -> list:
    """Return every F-curve of an action (handles Blender 4.4+ layered actions)."""
    curves = []
    try:
        for layer in action.layers:
            for strip in layer.strips:
                for bag in strip.channelbags:
                    curves.extend(bag.fcurves)
    except AttributeError:
        pass
    if not curves:
        curves = list(action.fcurves)
    return curves


def make_action(arm_obj: bpy.types.Object, name: str, poses, frame_end: int):
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    arm_obj.animation_data.action = action
    if getattr(arm_obj.animation_data, "action_slot", None) is None:
        slot = action.slots.new(id_type="OBJECT", name=arm_obj.name)
        arm_obj.animation_data.action_slot = slot

    for frame, pose in poses:
        apply_pose(arm_obj, pose)
        for pb in arm_obj.pose.bones:
            pb.keyframe_insert("rotation_quaternion", frame=frame, group=pb.name)
        arm_obj.pose.bones["Hips"].keyframe_insert("location", frame=frame, group="Hips")

    for fc in action_fcurves(action):
        for kp in fc.keyframe_points:
            kp.interpolation = "BEZIER"
            kp.handle_left_type = "AUTO_CLAMPED"
            kp.handle_right_type = "AUTO_CLAMPED"
        fc.update()

    action.use_frame_range = True
    action.frame_start = 0.0
    action.frame_end = float(frame_end)
    action.use_cyclic = True
    return action


def build_actions(arm_obj: bpy.types.Object) -> None:
    arm_obj.animation_data_create()
    make_action(arm_obj, "Idle", expand_tracks(IDLE_FRAMES, IDLE_TRACKS), IDLE_FRAMES[-1])
    make_action(arm_obj, "Walk", expand_tracks(WALK_FRAMES, WALK_TRACKS), WALK_FRAMES[-1])


# ---------------------------------------------------------------------------
# Diagnostics (printed to the console; nothing is written to disk)
# ---------------------------------------------------------------------------
def report_pose_bounds(mesh_obj: bpy.types.Object, arm_obj: bpy.types.Object) -> None:
    """Print the evaluated (skinned) mesh bounds per frame of each action."""
    depsgraph = bpy.context.evaluated_depsgraph_get()
    for action_name, frames in (("Idle", [0, 12, 24, 36, 48]), ("Walk", list(range(0, 25)))):
        arm_obj.animation_data.action = bpy.data.actions[action_name]
        if arm_obj.animation_data.action_slot is None:
            arm_obj.animation_data.action_slot = arm_obj.animation_data.action.slots[0]
        rows = []
        for f in frames:
            bpy.context.scene.frame_set(f)
            depsgraph.update()
            eval_obj = mesh_obj.evaluated_get(depsgraph)
            tmp = eval_obj.to_mesh()
            mat = eval_obj.matrix_world
            xs = [(mat @ v.co).x for v in tmp.vertices]
            ys = [(mat @ v.co).y for v in tmp.vertices]
            zs = [(mat @ v.co).z for v in tmp.vertices]
            rows.append(f"f{f:02d}: z[{min(zs):+.3f},{max(zs):+.3f}] y[{min(ys):+.3f},{max(ys):+.3f}]")
            eval_obj.to_mesh_clear()
        print(f"[humanoid] {action_name} pose bounds: " + " | ".join(rows))


# ---------------------------------------------------------------------------
# glTF export
# ---------------------------------------------------------------------------
def export_glb(arm_obj: bpy.types.Object, out_path: Path) -> None:
    # Leave the rig on the Idle action at frame 0 for a deterministic export pose.
    arm_obj.animation_data.action = bpy.data.actions["Idle"]
    arm_obj.animation_data.action_slot = arm_obj.animation_data.action.slots[0]
    bpy.context.scene.frame_set(0)

    out_path.parent.mkdir(parents=True, exist_ok=True)
    bpy.ops.export_scene.gltf(
        filepath=str(out_path),
        check_existing=False,
        export_format="GLB",
        export_yup=True,
        export_apply=False,
        export_texcoords=True,
        export_normals=True,
        export_tangents=False,
        export_materials="EXPORT",
        export_vertex_color="NONE",
        export_attributes=False,
        export_cameras=False,
        export_lights=False,
        export_extras=False,
        use_selection=False,
        export_skins=True,
        export_influence_nb=4,
        export_all_influences=False,
        export_def_bones=False,
        export_try_sparse_sk=False,
        export_rest_position_armature=True,
        export_animations=True,
        export_animation_mode="ACTIONS",
        export_force_sampling=True,
        export_frame_range=False,
        export_frame_step=1,
        export_anim_single_armature=True,
        export_reset_pose_bones=True,
        export_optimize_animation_size=False,
        export_morph=False,
        export_draco_mesh_compression_enable=False,
        export_use_gltfpack=False,
    )


# ---------------------------------------------------------------------------
# Optional preview render (only with `-- --preview ...`; Cycles on CPU)
# ---------------------------------------------------------------------------
def render_preview(out_path: Path, action_name: str, frame: int) -> None:
    scene = bpy.context.scene
    arm_obj = bpy.data.objects[ARMATURE_NAME]
    if action_name not in bpy.data.actions:
        raise SystemExit(f"unknown action {action_name!r}; expected Idle or Walk")
    arm_obj.animation_data.action = bpy.data.actions[action_name]
    arm_obj.animation_data.action_slot = arm_obj.animation_data.action.slots[0]
    scene.frame_set(frame)

    target = Vector((0.0, 0.0, 0.92))

    cam_data = bpy.data.cameras.new("PreviewCamera")
    cam_data.lens = 50.0
    cam = bpy.data.objects.new("PreviewCamera", cam_data)
    scene.collection.objects.link(cam)
    cam.location = Vector((2.15, -3.55, 1.45))
    cam.rotation_euler = (target - cam.location).to_track_quat("-Z", "Y").to_euler()
    scene.camera = cam

    world = bpy.data.worlds.new("PreviewWorld")
    world.use_nodes = True
    bg = next(n for n in world.node_tree.nodes if n.type == "BACKGROUND")
    bg.inputs["Color"].default_value = (0.50, 0.58, 0.72, 1.0)
    bg.inputs["Strength"].default_value = 0.35
    scene.world = world

    ground_mesh = bpy.data.meshes.new("PreviewGround")
    s = 8.0
    ground_mesh.from_pydata([(-s, -s, 0.0), (s, -s, 0.0), (s, s, 0.0), (-s, s, 0.0)], [], [(0, 1, 2, 3)])
    ground_mesh.update()
    ground_mat = bpy.data.materials.new("PreviewGroundMat")
    ground_mat.use_nodes = True
    ground_bsdf = next(n for n in ground_mat.node_tree.nodes if n.type == "BSDF_PRINCIPLED")
    ground_bsdf.inputs["Base Color"].default_value = (0.28, 0.30, 0.34, 1.0)
    ground_bsdf.inputs["Roughness"].default_value = 0.9
    ground_mesh.materials.append(ground_mat)
    ground = bpy.data.objects.new("PreviewGround", ground_mesh)
    scene.collection.objects.link(ground)

    def add_area_light(name, location, energy, size, color):
        data = bpy.data.lights.new(name, "AREA")
        data.energy = energy
        data.size = size
        data.color = color
        obj = bpy.data.objects.new(name, data)
        scene.collection.objects.link(obj)
        obj.location = Vector(location)
        obj.rotation_euler = (target - obj.location).to_track_quat("-Z", "Y").to_euler()
        return obj

    add_area_light("KeyLight", (2.4, -3.2, 3.1), 260.0, 3.0, (1.0, 0.96, 0.90))
    add_area_light("FillLight", (-3.2, -2.4, 1.9), 80.0, 3.5, (0.80, 0.88, 1.0))
    add_area_light("RimLight", (-1.0, 3.0, 2.9), 170.0, 2.5, (0.85, 0.94, 1.0))

    scene.render.engine = "CYCLES"
    scene.cycles.device = "CPU"
    scene.cycles.samples = PREVIEW_SAMPLES
    scene.cycles.use_denoising = True
    scene.render.resolution_x = PREVIEW_RESOLUTION[0]
    scene.render.resolution_y = PREVIEW_RESOLUTION[1]
    scene.render.resolution_percentage = 100
    scene.render.film_transparent = False
    scene.render.image_settings.file_format = "PNG"
    scene.render.image_settings.color_mode = "RGB"
    scene.view_settings.view_transform = "Standard"
    scene.view_settings.look = "None"

    out_path.parent.mkdir(parents=True, exist_ok=True)
    scene.render.filepath = str(out_path)
    bpy.ops.render.render(write_still=True)
    print(f"[humanoid] preview rendered: {out_path} ({action_name}, frame {frame})")


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------
def parse_cli_args():
    argv = sys.argv
    argv = argv[argv.index("--") + 1 :] if "--" in argv else []
    preview = None
    if argv and argv[0] == "--preview":
        path = Path(argv[1]).expanduser().resolve() if len(argv) > 1 and not argv[1].lstrip("-").isdigit() else DEFAULT_PREVIEW_PNG
        rest = argv[2:] if len(argv) > 1 and not argv[1].lstrip("-").isdigit() else argv[1:]
        action = rest[0] if len(rest) > 0 else "Walk"
        frame = int(rest[1]) if len(rest) > 1 else 0
        preview = (path, action, frame)
    return preview


def main() -> None:
    preview = parse_cli_args()
    reset_scene()
    materials = make_materials()

    builder = MeshBuilder()
    build_character(builder)

    mesh_obj = make_mesh_object(builder, materials)
    arm_obj = make_armature()
    bind_mesh(mesh_obj, arm_obj, builder)
    build_actions(arm_obj)

    n_verts, max_inf = verify_weights(mesh_obj)
    mesh = mesh_obj.data
    tri_count = sum(len(p.vertices) - 2 for p in mesh.polygons)
    xs = [v.co.x for v in mesh.vertices]
    ys = [v.co.y for v in mesh.vertices]
    zs = [v.co.z for v in mesh.vertices]
    bm_chk = bmesh.new()
    bm_chk.from_mesh(mesh)
    volume = bm_chk.calc_volume(signed=True)
    bm_chk.free()
    print(
        f"[humanoid] rest mesh: verts={n_verts} faces={len(mesh.polygons)} tris={tri_count} "
        f"materials={len(mesh.materials)} bones={len(arm_obj.data.bones)} max_influences={max_inf}"
    )
    print(
        f"[humanoid] rest bounds (Blender Z-up): X[{min(xs):+.3f},{max(xs):+.3f}] "
        f"Y[{min(ys):+.3f},{max(ys):+.3f}] Z[{min(zs):+.3f},{max(zs):+.3f}] signed_volume={volume:.4f}"
    )
    if volume <= 0.0:
        raise RuntimeError("mesh normals are not outward (signed volume <= 0)")

    report_pose_bounds(mesh_obj, arm_obj)

    export_glb(arm_obj, OUTPUT_GLB)
    print(f"[humanoid] exported: {OUTPUT_GLB} ({OUTPUT_GLB.stat().st_size} bytes)")

    if preview is not None:
        render_preview(*preview)


if __name__ == "__main__":
    main()
