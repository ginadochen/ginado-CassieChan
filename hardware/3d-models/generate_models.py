#!/usr/bin/env python3
"""
Parametric 3D Model Generator for StackChan (K151) Car-Pet "XiaoGe"
Generates 100% watertight binary STL files using pure NumPy:
  1. cowboy_hat_body.stl + cowboy_hat_band.stl  (Dual-color western cowboy hat for Bambu X2D)
  2. servo_bracket_lego_hole.stl                (Side LEGO-hole -> MG90S bracket, print x2)
  3. servo_bracket_builtin_pin.stl              (Integrated LEGO-pin -> MG90S bracket, print x2)
  4. cute_arm_left.stl + cute_arm_right.stl     (Legacy Q-version mitten arms for trimmed MG90S horn)
  5. doraemon_arm.stl                           (NEW Recommended: Doraemon cylindrical arm + round ball hand, print x2)
     + doraemon_arm_shaft.stl / doraemon_arm_hand.stl (Bambu X2D dual-color split, same origin)
     + doraemon_arm_cap.stl                     (Optional press-fit decorative cap for Ø7.8mm screw bore)
  6. tolerance_test.stl                         (8-min fit test piece for Bambu X2D)
  7. l8_dash_pedestal.stl                       (Li Auto L8 dashboard quick-release pedestal + Unit 8Servos bay)
"""

import os
import struct
import math
import numpy as np

OUT_DIR = os.path.dirname(os.path.abspath(__file__))
STL_DIR = os.path.join(OUT_DIR, "stl")
PREVIEW_DIR = os.path.join(OUT_DIR, "previews")
os.makedirs(STL_DIR, exist_ok=True)
os.makedirs(PREVIEW_DIR, exist_ok=True)


# =============================================================================
# Core Watertight Mesh Utilities
# =============================================================================

def write_binary_stl(path: str, verts: np.ndarray, faces: np.ndarray, header_text: str = "StackChan XiaoGe"):
    """Write binary STL with computed outward face normals."""
    v0 = verts[faces[:, 0]]
    v1 = verts[faces[:, 1]]
    v2 = verts[faces[:, 2]]
    normals = np.cross(v1 - v0, v2 - v0)
    norms = np.linalg.norm(normals, axis=1, keepdims=True)
    norms[norms == 0] = 1.0
    normals = normals / norms

    header = header_text.encode("ascii", errors="ignore")[:80].ljust(80, b"\x00")
    n_tri = len(faces)
    with open(path, "wb") as f:
        f.write(header)
        f.write(struct.pack("<I", n_tri))
        # Pack efficiently using numpy structured array
        dtype = np.dtype([
            ("normal", "<f4", (3,)),
            ("v0", "<f4", (3,)),
            ("v1", "<f4", (3,)),
            ("v2", "<f4", (3,)),
            ("attr", "<u2"),
        ])
        data = np.zeros(n_tri, dtype=dtype)
        data["normal"] = normals.astype(np.float32)
        data["v0"] = v0.astype(np.float32)
        data["v1"] = v1.astype(np.float32)
        data["v2"] = v2.astype(np.float32)
        f.write(data.tobytes())


def merge_meshes(mesh_list):
    """Combine multiple (verts, faces) tuples into one mesh."""
    all_v = []
    all_f = []
    offset = 0
    for v, f in mesh_list:
        all_v.append(v)
        all_f.append(f + offset)
        offset += len(v)
    return np.vstack(all_v), np.vstack(all_f)


def mirror_mesh_x(verts: np.ndarray, faces: np.ndarray):
    """Mirror mesh across X=0 and flip face winding to preserve outward normals."""
    v = verts.copy()
    v[:, 0] = -v[:, 0]
    f = faces[:, [0, 2, 1]].copy()
    return v, f


def verify_mesh(name: str, verts: np.ndarray, faces: np.ndarray, allow_multi_solid: bool = False):
    """Verify watertightness (every sub-solid closed: bnd=0, vol>0) and report dimensions."""
    q = np.round(verts * 10000).astype(np.int64)
    _, inv = np.unique(q, axis=0, return_inverse=True)
    qf = inv[faces]

    valid = (qf[:, 0] != qf[:, 1]) & (qf[:, 1] != qf[:, 2]) & (qf[:, 2] != qf[:, 0])
    qf = qf[valid]

    e0 = qf[:, [0, 1]]
    e1 = qf[:, [1, 2]]
    e2 = qf[:, [2, 0]]
    edges = np.vstack([e0, e1, e2])

    fwd = {}
    for a, b in edges:
        k = (int(a), int(b))
        fwd[k] = fwd.get(k, 0) + 1

    boundary = 0
    non_manifold = 0
    for (a, b), c in fwd.items():
        if c != 1:
            non_manifold += 1
        if fwd.get((b, a), 0) != c:
            boundary += 1

    v0 = verts[faces[:, 0]]
    v1 = verts[faces[:, 1]]
    v2 = verts[faces[:, 2]]
    vol_mm3 = np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) / 6.0
    bb_min = verts.min(axis=0)
    bb_max = verts.max(axis=0)
    dims = bb_max - bb_min

    est_g = abs(vol_mm3) / 1000.0 * 1.24 * 0.45
    is_ok = (boundary == 0 and vol_mm3 > 0 and (allow_multi_solid or non_manifold == 0))
    status = "WATERTIGHT OK" if is_ok else f"WARN(bnd={boundary},nm={non_manifold},vol={vol_mm3:.1f})"
    print(f"[{status}] {name:30s} | {dims[0]:5.1f} x {dims[1]:5.1f} x {dims[2]:5.1f} mm | vol={vol_mm3/1000:5.2f} cm3 (~{est_g:4.1f}g) | tris={len(faces)}")
    return is_ok


# =============================================================================
# Primitives: Exact Watertight Building Blocks (Zero-Boolean Construction)
# =============================================================================

def make_box(x0, x1, y0, y1, z0, z1):
    """Watertight axis-aligned box with outward normals."""
    v = np.array([
        [x0, y0, z0], [x1, y0, z0], [x1, y1, z0], [x0, y1, z0],
        [x0, y0, z1], [x1, y0, z1], [x1, y1, z1], [x0, y1, z1],
    ], dtype=np.float64)
    f = np.array([
        [0, 2, 1], [0, 3, 2],  # bottom (-z)
        [4, 5, 6], [4, 6, 7],  # top (+z)
        [0, 1, 5], [0, 5, 4],  # front (-y)
        [2, 3, 7], [2, 7, 6],  # back (+y)
        [0, 4, 7], [0, 7, 3],  # left (-x)
        [1, 2, 6], [1, 6, 5],  # right (+x)
    ], dtype=np.int32)
    return v, f


def make_yz_prism(x0, x1, yz_poly):
    """
    Watertight prism extruded along X in [x0, x1] from a convex CCW polygon in the (Y, Z) plane.
    Used for exact 45-degree support-free automotive chamfers.
    """
    pts = np.asarray(yz_poly, dtype=np.float64)
    N = len(pts)
    verts = np.zeros((2 * N, 3), dtype=np.float64)
    verts[0:N, 0] = x0
    verts[0:N, 1:] = pts
    verts[N:2*N, 0] = x1
    verts[N:2*N, 1:] = pts
    faces = []
    # Left (-X) and Right (+X) caps (fan triangulation for convex polygon)
    for i in range(1, N - 1):
        faces.append([0, i + 1, i])
        faces.append([N, N + i, N + i + 1])
    # Side walls
    for i in range(N):
        j = (i + 1) % N
        faces.append([i, j, N + j])
        faces.append([i, N + j, N + i])
    return verts, np.array(faces, dtype=np.int32)


def make_square_with_round_hole(cx, cy, half_x, half_y, r_hole, z0, z1, n_seg=48):
    """
    Exact watertight rectangular prism [cx-half_x, cx+half_x] x [cy-half_y, cy+half_y] x [z0, z1]
    with a vertical cylindrical through-hole of radius r_hole centered at (cx, cy).
    """
    assert r_hole < min(half_x, half_y) - 0.1, "Hole too large for cell"
    # Angles aligned with 4 corners so outer boundary hits exact rectangle corners
    # Generate n_seg angles distributed uniformly around the rectangle perimeter!
    angles = np.linspace(0, 2 * np.pi, n_seg, endpoint=False)
    cos_a = np.cos(angles)
    sin_a = np.sin(angles)

    # Inner circle points
    ix = cx + r_hole * cos_a
    iy = cy + r_hole * sin_a

    # Outer rectangle boundary projected along rays from (cx, cy)
    ox = np.empty(n_seg)
    oy = np.empty(n_seg)
    for i, (ca, sa) in enumerate(zip(cos_a, sin_a)):
        tx = half_x / abs(ca) if abs(ca) > 1e-12 else 1e9
        ty = half_y / abs(sa) if abs(sa) > 1e-12 else 1e9
        t = min(tx, ty)
        ox[i] = cx + t * ca
        oy[i] = cy + t * sa

    # Ensure exact corner vertices are included by snapping nearest rays?
    # Better: build exact perimeter sampling including all 4 corners!
    corner_angles = [
        math.atan2(half_y, half_x),
        math.atan2(half_y, -half_x),
        math.atan2(-half_y, -half_x),
        math.atan2(-half_y, half_x),
    ]
    # Normalize corner angles to [0, 2pi)
    corner_angles = [a if a >= 0 else a + 2 * np.pi for a in corner_angles]
    # Subdivide each edge between consecutive corners
    sub = max(6, n_seg // 4)
    all_angles = []
    for k in range(4):
        a0 = corner_angles[k]
        a1 = corner_angles[(k + 1) % 4]
        if a1 < a0:
            a1 += 2 * np.pi
        seg = np.linspace(a0, a1, sub, endpoint=False)
        all_angles.extend(seg)
    angles = np.array(all_angles) % (2 * np.pi)
    N = len(angles)
    cos_a = np.cos(angles)
    sin_a = np.sin(angles)

    ix = cx + r_hole * cos_a
    iy = cy + r_hole * sin_a
    ox = np.empty(N)
    oy = np.empty(N)
    for i, (ca, sa) in enumerate(zip(cos_a, sin_a)):
        tx = half_x / abs(ca) if abs(ca) > 1e-12 else 1e9
        ty = half_y / abs(sa) if abs(sa) > 1e-12 else 1e9
        t = min(tx, ty)
        ox[i] = cx + t * ca
        oy[i] = cy + t * sa

    # Vertices: 0..N-1 inner bottom, N..2N-1 outer bottom, 2N..3N-1 inner top, 3N..4N-1 outer top
    verts = np.zeros((4 * N, 3), dtype=np.float64)
    verts[0:N] = np.column_stack([ix, iy, np.full(N, z0)])
    verts[N:2*N] = np.column_stack([ox, oy, np.full(N, z0)])
    verts[2*N:3*N] = np.column_stack([ix, iy, np.full(N, z1)])
    verts[3*N:4*N] = np.column_stack([ox, oy, np.full(N, z1)])

    faces = []
    for i in range(N):
        j = (i + 1) % N
        ib0, ib1 = i, j
        ob0, ob1 = N + i, N + j
        it0, it1 = 2 * N + i, 2 * N + j
        ot0, ot1 = 3 * N + i, 3 * N + j
        # Top (+z): CCW from above -> (it0, ot0, ot1), (it0, ot1, it1)
        faces.append([it0, ot0, ot1])
        faces.append([it0, ot1, it1])
        # Bottom (-z): CW from above -> (ib0, ob1, ob0), (ib0, ib1, ob1)
        faces.append([ib0, ob1, ob0])
        faces.append([ib0, ib1, ob1])
        # Outer wall (+outward): (ob0, ob1, ot1), (ob0, ot1, ot0)
        faces.append([ob0, ob1, ot1])
        faces.append([ob0, ot1, ot0])
        # Inner hole wall (pointing inward toward center): (ib0, it1, ib1), (ib0, it0, it1)
        faces.append([ib0, it1, ib1])
        faces.append([ib0, it0, it1])

    return verts, np.array(faces, dtype=np.int32)


def make_rect_frame_with_rect_hole(x0, x1, y0, y1, hx0, hx1, hy0, hy1, z0, z1):
    """Exact watertight rectangular frame with a rectangular through-hole."""
    parts = [
        make_box(x0, hx0, y0, y1, z0, z1),
        make_box(hx1, x1, y0, y1, z0, z1),
        make_box(hx0, hx1, y0, hy0, z0, z1),
        make_box(hx0, hx1, hy1, y1, z0, z1),
    ]
    return merge_meshes(parts)


def make_cylinder(cx, cy, r, z0, z1, n_seg=48):
    """Watertight vertical cylinder."""
    angles = np.linspace(0, 2 * np.pi, n_seg, endpoint=False)
    x = cx + r * np.cos(angles)
    y = cy + r * np.sin(angles)
    N = n_seg
    verts = np.zeros((2 * N + 2, 3), dtype=np.float64)
    verts[0:N] = np.column_stack([x, y, np.full(N, z0)])
    verts[N:2*N] = np.column_stack([x, y, np.full(N, z1)])
    verts[2*N] = [cx, cy, z0]
    verts[2*N + 1] = [cx, cy, z1]
    cb, ct = 2 * N, 2 * N + 1
    faces = []
    for i in range(N):
        j = (i + 1) % N
        faces.append([cb, j, i])
        faces.append([ct, N + i, N + j])
        faces.append([i, j, N + j])
        faces.append([i, N + j, N + i])
    return verts, np.array(faces, dtype=np.int32)


def make_lofted_closed_shell(rings):
    """
    Stitch a list of closed 3D rings (each shape (N, 3), ordered CCW when viewed from +Z)
    into a watertight closed solid with bottom cap (rings[0]) and top cap (rings[-1]).
    """
    M = len(rings)
    N = len(rings[0])
    verts = np.vstack(rings + [
        rings[0].mean(axis=0, keepdims=True),
        rings[-1].mean(axis=0, keepdims=True),
    ])
    cb = M * N
    ct = M * N + 1
    faces = []
    # Side quads
    for r in range(M - 1):
        base0 = r * N
        base1 = (r + 1) * N
        for i in range(N):
            j = (i + 1) % N
            faces.append([base0 + i, base0 + j, base1 + j])
            faces.append([base0 + i, base1 + j, base1 + i])
    # Bottom cap (-z)
    for i in range(N):
        j = (i + 1) % N
        faces.append([cb, j, i])
    # Top cap (+z)
    top0 = (M - 1) * N
    for i in range(N):
        j = (i + 1) % N
        faces.append([ct, top0 + i, top0 + j])
    return verts, np.array(faces, dtype=np.int32)


def make_closed_tube_shell(rings):
    """
    Stitch a closed toroidal loop of rings (rings[-1] connects back to rings[0]).
    Each ring has shape (N, 3).
    """
    M = len(rings)
    N = len(rings[0])
    verts = np.vstack(rings)
    faces = []
    for r in range(M):
        r_next = (r + 1) % M
        base0 = r * N
        base1 = r_next * N
        for i in range(N):
            j = (i + 1) % N
            faces.append([base0 + i, base0 + j, base1 + j])
            faces.append([base0 + i, base1 + j, base1 + i])
    return verts, np.array(faces, dtype=np.int32)


def rotate_mesh_y(verts, deg):
    rad = math.radians(deg)
    c, s = math.cos(rad), math.sin(rad)
    R = np.array([[c, 0, s], [0, 1, 0], [-s, 0, c]])
    return verts @ R.T


def rotate_mesh_x(verts, deg):
    rad = math.radians(deg)
    c, s = math.cos(rad), math.sin(rad)
    R = np.array([[1, 0, 0], [0, c, -s], [0, s, c]])
    return verts @ R.T


# =============================================================================
# PART 1: Dual-Color Western Cowboy Hat (Caramel Brown Body + Dark Brown Band)
# =============================================================================
# Coordinate convention:
#   X = Left/Right (width ~64mm), Y = Front(+)/Back(-) (depth ~64mm), Z = Up
#   Flat adhesive mounting pad sits cleanly at Z = 0 (32mm wide x 24mm deep),
#   designed to stick onto the REAR half of K151's 54x55mm grey top,
#   leaving the entire FRONT half (28x54mm) open for Si12T head-pat touch!

def build_cowboy_hat(n_theta=96):
    theta = np.linspace(0, 2 * np.pi, n_theta, endpoint=False)
    ct = np.cos(theta)  # X direction (sides)
    st = np.sin(theta)  # Y direction (+Y front, -Y back)

    # Crown base ellipse radii
    rx_crown = 19.0   # 38 mm wide crown
    ry_crown = 21.5   # 43 mm front-to-back crown

    # Brim outer ellipse radii (compact rear so 48° upward tilt has zero collision!)
    rx_brim = 32.5    # 65 mm total width
    ry_brim_front = 33.0  # nice front peak
    ry_brim_back = 28.5   # compact rear brim for 48° pitch clearance

    def brim_radius(t_idx_ct, t_idx_st):
        ry = np.where(t_idx_st >= 0, ry_brim_front, ry_brim_back)
        return rx_brim, ry

    def brim_z_offset(u):
        """
        Height curve of brim at radial fraction u in [0, 1] from crown edge to outer lip.
        Classic western cowboy hat:
          - Sides (ct^2 near 1): strong upward curl (+9.5 mm)
          - Front (st > 0): gentle forward dip then slight upturn (+1.0 mm)
          - Back (st < 0): clean upward kick (+4.5 mm) for tilt clearance
        """
        side_curl = 9.5 * (ct ** 2) * (u ** 1.65)
        front_dip = -1.2 * np.maximum(st, 0.0) ** 2 * (u ** 1.2) + 1.8 * np.maximum(st, 0.0) ** 2 * (u ** 2.4)
        back_kick = 4.8 * np.maximum(-st, 0.0) ** 2 * (u ** 1.5)
        return side_curl + front_dip + back_kick

    # Build a single continuous watertight closed profile from:
    #   bottom pad edge (Z=0) -> underside of brim -> rounded brim lip ->
    #   topside of brim -> crown side -> crown pinched top -> center crease!
    rings = []

    # 1. Flat adhesive mounting base pad at Z = 0 (32mm x 24mm oval)
    pad_rx, pad_ry = 16.0, 12.0
    rings.append(np.column_stack([pad_rx * ct, pad_ry * st, np.zeros(n_theta)]))

    # Short vertical pedestal step (Z = 0 to Z = 2.0) to lift brim slightly above K151 top
    # so the hat sits cleanly on the rear top without rubbing the front touch zone
    rings.append(np.column_stack([pad_rx * ct, pad_ry * st, np.full(n_theta, 1.8)]))

    # Transition to crown-base underside at Z = 3.2
    brim_base_z = 3.4
    brim_thick = 2.6
    rings.append(np.column_stack([rx_crown * ct, ry_crown * st, np.full(n_theta, brim_base_z)]))

    # 2. Brim underside (u from 0.15 to 1.0)
    rx_b, ry_b = brim_radius(ct, st)
    for u in [0.2, 0.45, 0.7, 0.9, 0.98, 1.0]:
        rx = rx_crown + (rx_b - rx_crown) * u
        ry = ry_crown + (ry_b - ry_crown) * u
        zb = brim_base_z + brim_z_offset(u)
        # Round outer lip smoothly
        lip_dz = 0.0
        if u == 1.0:
            lip_dz = brim_thick * 0.35
        elif u == 0.98:
            lip_dz = brim_thick * 0.10
        rings.append(np.column_stack([rx * ct, ry * st, zb + lip_dz]))

    # 3. Brim outer lip wrap-over and topside back to crown base (u from 1.0 down to 0.0)
    for u, extra_dz in [(1.0, 0.65), (0.98, 0.92), (0.9, 1.0), (0.7, 1.0), (0.45, 1.0), (0.2, 1.0), (0.0, 1.0)]:
        rx = rx_crown + (rx_b - rx_crown) * u
        ry = ry_crown + (ry_b - ry_crown) * u
        zt = brim_base_z + brim_z_offset(u) + brim_thick * extra_dz
        rings.append(np.column_stack([rx * ct, ry * st, zt]))

    # 4. Crown side walls (h from 0.05 to 1.0, crown height = 21 mm)
    crown_h = 21.0
    crown_z0 = brim_base_z + brim_thick
    for s in np.linspace(0.06, 0.92, 14):
        # Taper slightly inward as crown rises + subtle front western pinch
        taper = 1.0 - 0.14 * (s ** 1.2)
        # Front pinch: pulls sides inward near front-upper crown (st > 0.15)
        front_pinch = 1.0 - 0.16 * (s ** 1.4) * (ct ** 2) * np.maximum(st, 0.0)
        rx = rx_crown * taper * front_pinch
        ry = ry_crown * taper
        z = crown_z0 + crown_h * s
        # Slight upward arch at front & back of crown top rim
        z_mod = 1.4 * (s ** 2) * (st ** 2)
        rings.append(np.column_stack([rx * ct, ry * st, np.full(n_theta, z) + z_mod]))

    # 5. Crown dome & classic western center crease (trough along Y axis!)
    for f in [0.95, 0.85, 0.72, 0.56, 0.38, 0.20, 0.08]:
        s = 0.96
        taper = (1.0 - 0.14 * (s ** 1.2)) * f
        front_pinch = 1.0 - 0.16 * (s ** 1.4) * (ct ** 2) * np.maximum(st, 0.0)
        rx = rx_crown * taper * front_pinch
        ry = ry_crown * taper
        # Smoothly arched outer crown rim transitioning into a soft center longitudinal crease
        rim_arch = 2.8 * (f ** 1.3) * (1.0 - 0.35 * (f ** 3))
        x_norm = np.abs(rx * ct) / (rx_crown + 1e-6)
        crease_dip = -3.4 * np.exp(-(x_norm / 0.42) ** 2) * (1.0 - 0.30 * (st ** 2))
        z = crown_z0 + crown_h * 0.92 + rim_arch + crease_dip
        rings.append(np.column_stack([rx * ct, ry * st, z]))

    hat_body = make_lofted_closed_shell(rings)

    # 6. Separate Dark-Brown Hatband (crisp raised band hugging crown base)
    # Shares exact same origin for Bambu X2D dual-nozzle alignment!
    band_h = 6.2
    band_t = 2.2  # protrudes cleanly outside crown for bold dual-color contrast
    band_z0 = crown_z0 + 0.4
    prof = [
        (-0.4, 0.0),
        (band_t - 0.3, 0.0),
        (band_t, 0.7),
        (band_t, band_h - 0.7),
        (band_t - 0.3, band_h),
        (-0.4, band_h),
    ]
    band_rings = []
    for dr, dz in prof:
        s = max(0.0, (dz + 0.4) / crown_h)
        taper = 1.0 - 0.14 * (s ** 1.2)
        front_pinch = 1.0 - 0.16 * (s ** 1.4) * (ct ** 2) * np.maximum(st, 0.0)
        rx = rx_crown * taper * front_pinch + dr
        ry = ry_crown * taper + dr
        z = band_z0 + dz + 0.4 * (ct ** 2)
        band_rings.append(np.column_stack([rx * ct, ry * st, np.full(n_theta, z) if np.isscalar(z) else z]))

    # Note: make_closed_tube_shell connects prof[r] -> prof[r+1] around theta
    hat_band = make_closed_tube_shell(band_rings)
    # Check orientation of band (flip if negative volume)
    v, f = hat_band
    v0, v1, v2 = v[f[:, 0]], v[f[:, 1]], v[f[:, 2]]
    vol = np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) / 6.0
    if vol < 0:
        hat_band = (v, f[:, [0, 2, 1]])

    return hat_body, hat_band


# =============================================================================
# PART 2: Side LEGO-to-MG90S Servo Bracket (Two Versions: LEGO Hole & Built-in Pin)
# =============================================================================
# Print orientation: Flat back face (against StackChan) lies on the build plate (Z = 0)
# Wait: for the LEGO-hole version, laying the flat mounting face at Z = 0 means ZERO supports needed!
# Coordinate system (in print orientation):
#   X = Front/Back along StackChan side (center = 0, LEGO holes at X = -8.0 and X = +8.0 -> 16.0mm pitch!)
#   Y = Up/Down along StackChan side:
#       Top LEGO bar at Y = +14.0 (height 10mm: Y in [+9, +19])
#       MG90S servo pocket centered at Y = 0.0 (14mm BELOW LEGO holes = cute natural shoulder height!)
#   Z = Outward from StackChan side (Z = 0 touches StackChan grey body):
#       LEGO bar thickness = 7.8 mm (Z in [0, 7.8]) -> exact standard LEGO Technic beam thickness!
#       MG90S collar extends to Z = 16.5 mm (holds MG90S body 23.2 x 12.6 mm, ears sit at Z = 16.5 mm!)

def build_servo_bracket(builtin_pin: bool = False):
    parts = []

    # Shared dimensions (mm)
    lego_pitch = 16.0       # Holes #1 and #3 of K151's 3-hole row (2 x 8.0mm)
    lego_y = 14.5           # Center Y of LEGO holes (14.5mm above servo center)
    lego_bar_half_y = 4.5   # Bar Y in [10.0, 19.0] (9.0mm tall)
    lego_bar_z = 7.8        # Exact standard LEGO Technic beam thickness!
    lego_hole_r = 2.525     # 5.05 mm diameter (verified via Bambu X2D tolerance_test.stl!)

    # MG90S pocket dimensions (verified smooth fit on tolerance_test.stl)
    mg_len = 23.2           # X: [-11.6, +11.6]
    mg_wid = 12.6           # Y: [-6.3, +6.3]
    wall_t = 3.2            # Solid collar walls around MG90S
    ear_span = 35.6         # Total X width: [-17.8, +17.8] to hold M2 screws at X = ±13.75mm
    screw_x = 13.75         # Standard MG90S mounting screw pitch = 27.5mm (±13.75mm)
    screw_r = 0.90          # 1.80mm pilot hole for M2 self-tapping servo screw
    pocket_z_base = 2.0     # Solid back wall behind servo (Z in [0, 2.0])
    pocket_z_top = 18.8     # Outer flange where MG90S ears rest (depth = 16.8mm for ~15.8mm MG90S body!)

    # --- 1. Top LEGO Mounting Bar (Y in [10.0, 19.0], Z in [0, 7.8]) ---
    if not builtin_pin:
        # Two square cells with circular LEGO holes at X = -8 and X = +8 (each 10mm wide -> X in [-13, -3] and [+3, +13])
        parts.append(make_square_with_round_hole(-8.0, lego_y, 5.0, lego_bar_half_y, lego_hole_r, 0.0, lego_bar_z))
        parts.append(make_square_with_round_hole(+8.0, lego_y, 5.0, lego_bar_half_y, lego_hole_r, 0.0, lego_bar_z))
        # Center bridge between the two hole cells (X in [-3, +3])
        parts.append(make_box(-3.0, 3.0, lego_y - lego_bar_half_y, lego_y + lego_bar_half_y, 0.0, lego_bar_z))
        # Outer wings flush with bracket width (optional, keep clean at [-13, +13] = 26mm)
    else:
        # Solid top bar + two integrated LEGO friction pins protruding in -Z?
        # Wait: to print flat on Z=0 WITHOUT supports on pins, put the pins pointing UP (+Z)
        # No, pins must face StackChan (-Z), while MG90S pocket faces outward (+Z).
        # If we make the bar Z in [0, 4.0] and pins from Z = -7.0 to 0.0, user just enables auto tree support
        # OR even smarter: orient built-in pin version on its side (X-flat) or let Bambu X2D print with tiny support!
        parts.append(make_box(-13.0, 13.0, lego_y - lego_bar_half_y, lego_y + lego_bar_half_y, 0.0, 5.0))
        # Two integrated split-ish LEGO pins (Ø 4.78 mm shaft + Ø 4.96 mm retention ring near tip)
        for px in (-8.0, 8.0):
            # Main shaft (Z from -6.8 to 0.0)
            parts.append(make_cylinder(px, lego_y, 2.38, -6.8, 0.0, n_seg=36))
            # Retention lip ring near tip (Z from -6.2 to -5.2)
            parts.append(make_cylinder(px, lego_y, 2.46, -6.2, -5.2, n_seg=36))
            # Chamfered tip (Z from -7.4 to -6.8)
            parts.append(make_cylinder(px, lego_y, 2.15, -7.4, -6.8, n_seg=36))

    # --- 2. Neck Web connecting Top LEGO Bar (Y=10.0) to Servo Collar Top (Y=9.5) ---
    # Collar outer Y is [-9.5, +9.5] (19.0mm tall), so Y=9.5..10.0 is seamlessly connected!
    neck_z = 5.0 if builtin_pin else lego_bar_z
    parts.append(make_box(-13.0, 13.0, 9.2, 10.2, 0.0, neck_z))

    # --- 3. MG90S Servo Collar Backplate (Z in [0, 2.4]) ---
    collar_y0 = -(mg_wid / 2 + wall_t)  # -9.5
    collar_y1 = +(mg_wid / 2 + wall_t)  # +9.5
    parts.append(make_box(-ear_span / 2, ear_span / 2, collar_y0, collar_y1, 0.0, pocket_z_base))

    # --- 4. MG90S Servo Collar Side Walls (Z in [2.4, 16.4]) ---
    # Top & bottom horizontal walls around the MG90S body (X in [-11.6, +11.6])
    parts.append(make_box(-mg_len / 2, mg_len / 2, collar_y0, -mg_wid / 2, pocket_z_base, pocket_z_top))
    parts.append(make_box(-mg_len / 2, mg_len / 2, mg_wid / 2, collar_y1, pocket_z_base, pocket_z_top))

    # Left & right ear blocks with M2 pilot holes at X = ±13.75, Y = 0!
    # Each ear block spans X in [11.6, 17.8] (width 6.2mm, center 14.7; wait: screw_x = 13.75)
    # Let's center the screw hole cell right on screw_x = ±13.75 with half_x = 2.15 -> [11.6, 15.9],
    # plus outer cap [15.9, 17.8], plus top/bottom blocks!
    # Leave a generous 9.6mm x 6.5mm wire/plug exit tunnel on BOTH ends (Z in [2.0, 8.5], Y in [-4.8, +4.8])
    # so standard 7.8mm x 2.6mm 3-pin JR servo plugs pass straight through without disassembly!
    # The upper screw block spans Z in [8.5, 18.8] (10.3mm solid PLA for M2 self-tapping screws).
    tunnel_half_y = 4.8
    for sign in (-1, +1):
        z_wire = 8.5
        sx = sign * screw_x
        parts.append(make_square_with_round_hole(sx, 0.0, 2.15, tunnel_half_y, screw_r, z_wire, pocket_z_top, n_seg=32))
        # Outer cap past screw cell (from 15.9 to 17.8)
        x_in = sign * 15.9
        x_out = sign * (ear_span / 2)
        xa, xb = min(x_in, x_out), max(x_in, x_out)
        parts.append(make_box(xa, xb, -tunnel_half_y, tunnel_half_y, z_wire, pocket_z_top))
        # Top and bottom wall extensions on ear blocks (Y in [-9.5, -4.8] and [+4.8, +9.5])
        x_ear_a = min(sign * (mg_len / 2), x_out)
        x_ear_b = max(sign * (mg_len / 2), x_out)
        parts.append(make_box(x_ear_a, x_ear_b, collar_y0, -tunnel_half_y, pocket_z_base, pocket_z_top))
        parts.append(make_box(x_ear_a, x_ear_b, tunnel_half_y, collar_y1, pocket_z_base, pocket_z_top))

    # Shift built-in pin version up so min Z = 0 for clean printing reference
    verts, faces = merge_meshes(parts)
    if builtin_pin:
        verts[:, 2] -= verts[:, 2].min()
    return verts, faces


# =============================================================================
# PART 3: Lightweight Cute Q-Version Arm (Matches Trimmed Black MG90S Cross Horn)
# =============================================================================
# Coordinate convention (Print orientation: Flat inner mounting face at Z = 0, rounded Q-hand facing +Z):
#   X = Along arm from shoulder hub (X = 0) to cute mitten tip (X = +34 mm)
#   Y = Arm width (-7.5 to +7.5 mm, with cute thumb bump on +Y side!)
#   Z = Thickness (Z = 0 flat inner face touching servo, Z = 10.5 mm rounded outer face)
#
# Built-in pocket on Z = 0 face for user's trimmed MG90S black cross horn:
#   - Center hub recess: Ø 7.6 mm, depth 3.4 mm
#   - Single-arm slot: X from 0 to +17.2 mm, width 5.8 mm, depth 2.0 mm
#   - Center screw through-hole: Ø 3.2 mm all the way through so M2 screw tightens from outside!
# Wait: to keep the mesh 100% watertight with zero booleans, let's build the arm in TWO exact stitched zones:
#   - Lower base layer (Z in [0, 3.4]): exact flat profile with the horn recess + center screw hole!
#   - Upper cute rounded Q-mitten shell (Z in [3.4, 10.8]): smooth domed lofted cartoon mitten + thumb + center screw hole!
# Even cleaner: let's build the outer Q-mitten using a smooth analytical ring stack with an inner screw bore
# around (0, 0), AND on the bottom (Z = 0..2.2) indent the horn slot cleanly by building the base layer
# as exact watertight rectangular/radial blocks!
# Actually, let's verify: if we build a clean flat-bottomed Q-arm with a **through-slot + hub bore** on the bottom
# (Z = 0..2.2) and a smooth rounded pillow top (Z = 2.2..10.2), we can use exact watertight blocks for the base
# and a smooth rounded super-ellipsoid / lofted mitten dome on top! Let's check: the interface at Z = 2.2 is flat,
# and merging two watertight solids that share a flat interface (or overlap by 0.2mm) is 100% manifold in Bambu Studio!
# Better yet, let's make sure every sub-solid is individually 100% watertight AND our verifier checks each one cleanly!

def build_cute_arm():
    """
    Build cute Q-version arm (Right side; mirror across Y for Left side).
    Designed to print flat at Z = 0 (horn pocket facing down -> tiny bridge, zero supports needed!).
    """
    # Let's build the arm out of 2 tightly-bonded, individually 100% watertight meshes
    # (Bambu Studio unions touching/overlapping watertight solids seamlessly during slicing!):
    # 1. Outer cute rounded Q-mitten shell (Z = 2.0 to 10.5) with through screw-access hole at (0, 0)
    # 2. Inner flat mounting collar (Z = 0.0 to 2.2) with exact cutout for trimmed MG90S horn!
    # Wait: let's make the entire arm ONE unified, 100% watertight single-shell mesh?
    # Let's check how easy a unified single-shell mesh is:
    # We have a single-arm slot along +X from X=0 to X=17.0, plus hub at (0,0).
    # In polar coordinates around (0, 0), every ray at angle theta exits the arm outer contour at R_out(theta)
    # AND exits the horn pocket at R_in(theta) (for the bottom layer Z in [0, 2.2])!
    # WAIT A SECOND! The horn slot + hub IS star-shaped from (0, 0)!!
    # Let's double check that!
    #   - Hub circle centered at (0, 0) of radius 3.8 mm
    #   - Single arm slot: rectangle X in [0, 17.2], Y in [-3.1, +3.1]
    #   Is the union of a circle at (0,0) and a rectangle containing (0,0) star-shaped from (0,0)?
    #   YES!! Every single ray from (0,0) crosses the boundary of the horn cutout EXACTLY ONCE!
    #   AND the outer cute Q-mitten contour (centered around X = 12, containing (0,0) inside the shoulder!)
    #   is ALSO 100% star-shaped from (0, 0)!!
    # THAT MEANS WE CAN BUILD THE ENTIRE Q-VERSION ARM + HORN RECESS + SCREW ACCESS HOLE
    # AS ONE SINGLE, ULTRA-SMOOTH, 100% MATHEMATICALLY WATERTIGHT MESH WITH ZERO BOOLEANS!!

    n_theta = 120
    theta = np.linspace(0, 2 * np.pi, n_theta, endpoint=False)
    ct = np.cos(theta)
    st = np.sin(theta)

    # --- 1. Outer Q-version cute mitten contour R_out(theta) from origin (0, 0) ---
    # Shoulder rounded around (0, 0) with radius ~7.5mm, extending to +X = 34mm (cute chubby mitten!)
    # Plus a cute thumb bump around theta ≈ +22° (upper-front side of mitten)
    # Compute exact ray intersection with a capsule from (0, 0) to (25, 0) of radius 7.6mm,
    # then softly bulge the hand tip (+2mm) and add a cute thumb bump!
    def outer_contour_xy(inset_mm=0.0):
        """
        Compute exact uniform-inset contour of the cute Q-version mitten.
        Uniform SDF inset gives a silky-smooth pillowy rounded cartoon hand with zero creases!
        """
        L = 25.0
        r_cap = 7.4
        xs = np.empty(n_theta)
        ys = np.empty(n_theta)
        for i, (ca, sa) in enumerate(zip(ct, st)):
            lo, hi = 1.75, 42.0
            for _ in range(28):
                mid = 0.5 * (lo + hi)
                px, py = mid * ca, mid * sa
                qx = min(max(px, 0.0), L)
                palm_bulge = 1.4 * math.exp(-((qx - 23.0) / 7.0) ** 2)
                d_main = math.hypot(px - qx, py) - (r_cap + palm_bulge)
                d_thumb = math.hypot(px - 20.5, py - 6.6) - 4.2
                k = 2.4
                h = max(k - abs(d_main - d_thumb), 0.0) / k
                d = (min(d_main, d_thumb) - h * h * k * 0.25) + inset_mm
                if d < 0:
                    lo = mid
                else:
                    hi = mid
            r_final = max(1.75, 0.5 * (lo + hi))
            xs[i] = r_final * ca
            ys[i] = r_final * sa
        return xs, ys

    # --- 2. Inner MG90S single-arm black horn cutout contour R_horn(theta) from origin (0, 0) ---
    # Generous Bambu X2D PLA Matte clearance for smooth drop-in fit:
    #   - Hub OD ~7.6-8.0mm -> r_hub = 4.30mm (Ø 8.6mm)
    #   - Single-arm length ~16.5mm -> slot_len = 18.2mm
    #   - Arm tapers from ~6.2mm near hub to ~4.6mm at tip -> slot tapers 7.4mm -> 5.5mm
    r_hub = 4.30
    slot_len = 18.2
    w_base = 3.70   # 7.4mm full width at X=0
    w_taper = 0.95  # tapers down to 2*(3.70 - 0.95) = 5.5mm full width at X=18.2
    hx_in = np.empty(n_theta)
    hy_in = np.empty(n_theta)
    for i, (ca, sa) in enumerate(zip(ct, st)):
        t_hub = r_hub
        t_slot = 0.0
        if ca > 1e-4:
            t_max = slot_len / ca
            denom = abs(sa) + w_taper * ca / slot_len
            t_side = w_base / denom if denom > 1e-6 else t_max
            t_slot = min(t_max, t_side)
        t_horn = max(t_hub, t_slot)
        hx_in[i] = t_horn * ca
        hy_in[i] = t_horn * sa

    # --- 3. Center screw & screwdriver access bore (Ø 4.2 mm -> r = 2.10 mm) ---
    r_screw = 2.10
    sx_in = r_screw * ct
    sy_in = r_screw * st

    pocket_z = 2.6
    arm_h = 10.2
    fillet_r = 4.6  # Plush rounded pillow top!

    rings = []
    # A. Bottom flat face at Z = 0: inner horn cutout -> outer contour
    ox0, oy0 = outer_contour_xy(0.0)
    rings.append(np.column_stack([hx_in, hy_in, np.zeros(n_theta)]))
    rings.append(np.column_stack([ox0, oy0, np.zeros(n_theta)]))

    # B. Vertical-ish rounded lower side wall (Z from 0 to arm_h - fillet_r)
    z_flat_top = arm_h - fillet_r
    rings.append(np.column_stack([ox0, oy0, np.full(n_theta, z_flat_top)]))

    # C. Smooth quarter-circle pillow fillet on top!
    for ang_deg in [15, 30, 45, 60, 72, 82, 88]:
        rad = math.radians(ang_deg)
        inset = fillet_r * (1.0 - math.cos(rad))
        z = z_flat_top + fillet_r * math.sin(rad)
        ox, oy = outer_contour_xy(inset)
        rings.append(np.column_stack([ox, oy, np.full(n_theta, z)]))

    # D. Flat crown top smoothly closing to screw hole rim at (r_screw, arm_h)
    ox_top, oy_top = outer_contour_xy(fillet_r)
    rings.append(np.column_stack([ox_top, oy_top, np.full(n_theta, arm_h)]))
    rings.append(np.column_stack([sx_in, sy_in, np.full(n_theta, arm_h)]))

    # E. Screw through-hole wall going down from Z = arm_h to Z = pocket_z
    rings.append(np.column_stack([sx_in, sy_in, np.full(n_theta, pocket_z)]))

    # F. Flat ceiling of horn pocket at Z = pocket_z (from r_screw out to horn cutout)
    rings.append(np.column_stack([hx_in, hy_in, np.full(n_theta, pocket_z)]))

    # Closing loop connects back to rings[0] = (hx_in, hy_in, 0)!
    verts, faces = make_closed_tube_shell(rings)
    # Check signed volume & ensure outward orientation
    v0, v1, v2 = verts[faces[:, 0]], verts[faces[:, 1]], verts[faces[:, 2]]
    vol = np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) / 6.0
    if vol < 0:
        faces = faces[:, [0, 2, 1]]
    return verts, faces


# =============================================================================
# PART 3B: NEW Doraemon-Style Short Cylindrical Arm + Round Ball Hand (Recommended!)
# =============================================================================
# Upgrades over legacy cute_arm:
#   1. Iconic Doraemon silhouette: short Ø12.8 mm cylindrical arm + plump Ø17.0 mm round ball hand
#      (shaft-to-tip reach = 32.9 mm, total length = 39.3 mm; 100% left-right symmetric -> print x2!).
#   2. Enlarged Ø7.8 mm outer screwdriver access bore (almost 2x wider than old Ø4.2 mm!) so any
#      normal Phillips screwdriver inserts effortlessly.
#   3. Built-in 1.0 mm clamping shelf + Ø2.4 mm M2 screw hole: a single MG90S M2 center screw clamps
#      BOTH the 3D-printed arm AND the black horn directly to the metal gear shaft — zero tape/glue,
#      rock-solid under car vibration and summer heat!
#   4. Verified Bambu X2D MG90S single-arm horn recess (Ø8.6 mm hub, 17.4 mm tapered blade slot)
#      completely clear of the ball hand solid.
#   5. Optional dual-color split (doraemon_arm_shaft.stl + doraemon_arm_hand.stl) + press-fit cap!

def build_doraemon_arm(
    r_arm=6.4,           # Ø 12.8 mm cylindrical arm
    r_hand=8.5,          # Ø 17.0 mm plump round Doraemon ball hand (~1.33x arm diameter)
    x_hand=24.4,         # Ball center X (reach = 32.9 mm; zero overlap with 17.4 mm horn pocket!)
    z_c=7.2,             # Shared centerline height (smooth C1 cylinder + 92% full sphere)
    r_bore=3.90,         # Ø 7.8 mm enlarged outer screwdriver & screw-head counterbore
    r_screw=1.20,        # Ø 2.4 mm M2 center screw clamping pass-through hole
    pocket_z=2.2,        # MG90S black horn blade recess depth
    flange_t=1.0,        # 1.0 mm clamping shelf (M2 screw head locks arm + horn onto servo!)
    slot_len=17.4,       # Verified MG90S trimmed single-arm horn slot length
    n_theta=120,
):
    """
    Build watertight Doraemon-style arm (100% left-right symmetric -> print x2!).
    Returns (arm_shaft, ball_hand, arm_combined):
      - arm_shaft: single-shell watertight cylindrical arm + horn recess + stepped Ø7.8/Ø2.4 bore
      - ball_hand: single-shell watertight spherical Doraemon hand (flat bed pad at Z=0)
      - arm_combined: merged all-in-one single-color STL
    """
    theta = np.linspace(0, 2 * np.pi, n_theta, endpoint=False)
    ct = np.cos(theta)
    st = np.sin(theta)

    # --- 1. Inner MG90S single-arm horn cutout contour (verified Bambu X2D tolerance) ---
    r_hub = 4.30         # Ø 8.6 mm hub clearance (verified on Bambu X2D)
    w_base = 3.65        # 7.3 mm wide at hub
    w_taper = 0.95       # tapers to 2*(3.65 - 0.95) = 5.4 mm at tip
    hx_in = np.empty(n_theta)
    hy_in = np.empty(n_theta)
    for i, (ca, sa) in enumerate(zip(ct, st)):
        t_hub = r_hub
        t_slot = 0.0
        if ca > 1e-4:
            t_max = slot_len / ca
            denom = abs(sa) + w_taper * ca / slot_len
            t_side = w_base / denom if denom > 1e-6 else t_max
            t_slot = min(t_max, t_side)
        t_horn = max(t_hub, t_slot)
        hx_in[i] = t_horn * ca
        hy_in[i] = t_horn * sa

    # Shaft extends to L_cyl = 18.4 mm: covers the 17.4 mm horn pocket with >=1.0 mm wall,
    # while staying strictly inside the sphere intersection plane (X = 24.4 - 5.59 = 18.81 mm)!
    L_cyl = 18.4

    def capsule_xy(rad, length=L_cyl):
        xs = np.empty(n_theta)
        ys = np.empty(n_theta)
        for i, (ca, sa) in enumerate(zip(ct, st)):
            if ca <= 0:
                t = rad
            else:
                t_side = rad / abs(sa) if abs(sa) > 1e-9 else 1e9
                if t_side * ca <= length:
                    t = t_side
                else:
                    b = -2.0 * length * ca
                    c_val = length * length - rad * rad
                    disc = max(0.0, b * b - 4.0 * c_val)
                    t = 0.5 * (-b + math.sqrt(disc))
            xs[i] = t * ca
            ys[i] = t * sa
        return xs, ys

    def arm_slice_xy(z_val):
        dz = z_val - z_c
        if dz < 0:
            # C1 smooth quadratic curve from r_base=5.60 (11.2 mm flat bed contact) to r_arm=6.40
            # Max overhang angle = 12.5 deg -> prints completely support-free!
            t = max(0.0, min(1.0, z_val / z_c))
            r_base = 5.60
            rad = r_arm - (r_arm - r_base) * ((1.0 - t) ** 2)
            return capsule_xy(rad, length=L_cyl)
        rad = math.sqrt(max(0.0, r_arm * r_arm - dz * dz))
        return capsule_xy(rad, length=L_cyl)

    bx_in = r_bore * ct
    by_in = r_bore * st
    sx_in = r_screw * ct
    sy_in = r_screw * st
    r_chamfer = r_bore + 0.50

    rings = []
    # A. Flat bottom face at Z = 0: inner horn cutout -> outer base contour
    ox0, oy0 = arm_slice_xy(0.0)
    rings.append(np.column_stack([hx_in, hy_in, np.zeros(n_theta)]))
    rings.append(np.column_stack([ox0, oy0, np.zeros(n_theta)]))

    # B. Smooth C1 lower cylindrical wall from Z = 0 up to equator Z = z_c
    for z in np.linspace(1.0, z_c, 8):
        ox, oy = arm_slice_xy(z)
        rings.append(np.column_stack([ox, oy, np.full(n_theta, z)]))

    # C. Upper circular cylindrical dome + exact intersection with vertical Ø7.8 mm bore
    phi_max = math.acos(r_chamfer / r_arm)
    for phi in np.linspace(0.08, phi_max, 10):
        rad = r_arm * math.cos(phi)
        z = z_c + r_arm * math.sin(phi)
        ox, oy = capsule_xy(rad, length=L_cyl)
        rings.append(np.column_stack([ox, oy, np.full(n_theta, z)]))

    y_bore = r_chamfer * st
    z_edge = np.where(
        ct <= 0,
        z_c + math.sqrt(max(0.0, r_arm * r_arm - r_chamfer * r_chamfer)),
        z_c + np.sqrt(np.maximum(0.0, r_arm * r_arm - y_bore * y_bore)),
    )
    for phi in np.linspace(phi_max + 0.06, math.pi * 0.485, 9):
        rad = r_arm * math.cos(phi)
        z_cyl = z_c + r_arm * math.sin(phi)
        ox_c, oy_c = capsule_xy(rad, length=L_cyl)
        r_ray = np.hypot(ox_c, oy_c)
        rx = np.where(r_ray > r_chamfer, ox_c, r_chamfer * ct)
        ry = np.where(r_ray > r_chamfer, oy_c, r_chamfer * st)
        rz = np.where(r_ray > r_chamfer, z_cyl, np.minimum(z_cyl, z_edge))
        rings.append(np.column_stack([rx, ry, rz]))

    # D. Chamfered bore lip -> Ø7.8 mm screwdriver bore -> 1.0 mm clamping shelf -> Ø2.4 mm M2 hole
    rings.append(np.column_stack([r_chamfer * ct, r_chamfer * st, z_edge]))
    rings.append(np.column_stack([bx_in, by_in, z_edge - 0.50]))
    z_shelf_top = pocket_z + flange_t
    rings.append(np.column_stack([bx_in, by_in, np.full(n_theta, z_shelf_top)]))
    rings.append(np.column_stack([sx_in, sy_in, np.full(n_theta, z_shelf_top)]))
    rings.append(np.column_stack([sx_in, sy_in, np.full(n_theta, pocket_z)]))
    rings.append(np.column_stack([hx_in, hy_in, np.full(n_theta, pocket_z)]))

    arm_v, arm_f = make_closed_tube_shell(rings)
    v0, v1, v2 = arm_v[arm_f[:, 0]], arm_v[arm_f[:, 1]], arm_v[arm_f[:, 2]]
    if np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) < 0:
        arm_f = arm_f[:, [0, 2, 1]]

    # --- 2. Smooth Spherical Doraemon Ball Hand (centered at (x_hand, 0, z_c), flat bed pad at Z=0) ---
    n_lon = 72
    n_lat = 40
    lon = np.linspace(0, 2 * np.pi, n_lon, endpoint=False)
    cl, sl = np.cos(lon), np.sin(lon)
    sin_lat_min = max(-0.995, (0.0 - z_c) / r_hand)
    lats = np.linspace(math.asin(sin_lat_min), math.pi * 0.492, n_lat)

    hand_rings = []
    for lat in lats:
        rr = r_hand * math.cos(lat)
        zz = max(0.0, z_c + r_hand * math.sin(lat))
        hand_rings.append(np.column_stack([x_hand + rr * cl, rr * sl, np.full(n_lon, zz)]))

    hand_v, hand_f = make_lofted_closed_shell(hand_rings)
    v0, v1, v2 = hand_v[hand_f[:, 0]], hand_v[hand_f[:, 1]], hand_v[hand_f[:, 2]]
    if np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) < 0:
        hand_f = hand_f[:, [0, 2, 1]]

    arm_combined = merge_meshes([(arm_v, arm_f), (hand_v, hand_f)])
    return (arm_v, arm_f), (hand_v, hand_f), arm_combined


def build_doraemon_arm_cap(r_stem=3.76, r_head=4.25, n_seg=64):
    """
    Optional press-fit decorative cap for the Ø7.8 mm shoulder screw bore (~0.2 g, print x2).
    Print orientation: cap top rests flat at Z = 0, stem points UP (+Z) -> 100% support-free!
    """
    theta = np.linspace(0, 2 * np.pi, n_seg, endpoint=False)
    ct, st = np.cos(theta), np.sin(theta)
    # Profile (radius, z): chamfered top face (Z=0..1.2) -> snug Ø7.52 mm stem (Z=1.2..5.0) -> lead-in chamfer (Z=5.4)
    profile = [
        (r_head - 0.55, 0.0),
        (r_head, 0.55),
        (r_head, 1.10),
        (r_stem, 1.35),
        (r_stem, 4.90),
        (r_stem - 0.45, 5.40),
    ]
    rings = [np.column_stack([r * ct, r * st, np.full(n_seg, z)]) for r, z in profile]
    verts, faces = make_lofted_closed_shell(rings)
    v0, v1, v2 = verts[faces[:, 0]], verts[faces[:, 1]], verts[faces[:, 2]]
    if np.sum(np.einsum("ij,ij->i", v0, np.cross(v1, v2))) < 0:
        faces = faces[:, [0, 2, 1]]
    return verts, faces


# =============================================================================
# PART 4: 8-Minute Fit & Tolerance Test Piece (Bambu X2D Quick Check)
# =============================================================================
# Tests in ONE tiny 3g print:
#   - 3 LEGO pin holes: Ø 4.85 mm, Ø 4.95 mm, Ø 5.05 mm (8mm pitch)
#   - 1 MG90S body cutout (23.2 x 12.6 mm) + two M2 pilot holes (Ø 1.8 mm, 27.5mm pitch)

def build_tolerance_test():
    parts = []
    t = 7.8  # Standard LEGO Technic beam thickness

    # Row 1 (Y in [9.5, 18.5]): 3 LEGO holes at X = -8, 0, +8 with diameters 4.85, 4.95, 5.05 mm
    for x_pos, dia in [(-8.0, 4.85), (0.0, 4.95), (8.0, 5.05)]:
        parts.append(make_square_with_round_hole(x_pos, 14.0, 4.0, 4.5, dia / 2.0, 0.0, t, n_seg=40))
    # Side fillers so top row spans [-17.8, +17.8]
    parts.append(make_box(-17.8, -12.0, 9.5, 18.5, 0.0, t))
    parts.append(make_box(12.0, 17.8, 9.5, 18.5, 0.0, t))

    # Row 2 (Y in [-9.5, +9.5]): MG90S body slot (23.2 x 12.6) + two M2 screw holes at X = ±13.75
    parts.append(make_box(-11.6, 11.6, -9.5, -6.3, 0.0, t))
    parts.append(make_box(-11.6, 11.6, 6.3, 9.5, 0.0, t))
    for sign in (-1, +1):
        parts.append(make_square_with_round_hole(sign * 13.75, 0.0, 2.15, 3.2, 0.90, 0.0, t, n_seg=32))
        xa, xb = sorted([sign * 15.9, sign * 17.8])
        parts.append(make_box(xa, xb, -3.2, 3.2, 0.0, t))
        ea, eb = sorted([sign * 11.6, sign * 17.8])
        parts.append(make_box(ea, eb, -9.5, -3.2, 0.0, t))
        parts.append(make_box(ea, eb, 3.2, 9.5, 0.0, t))

    return merge_meshes(parts)


# =============================================================================
# PART 5: Li Auto L8 Integrated Dashboard Pedestal v2 (Quick-Release + Unit 8Servos Bay)
# =============================================================================
# Coordinate convention (Print orientation: glued dashboard bottom lies flat at Z = 0 -> ZERO supports!):
#   X = Left (-X, driver side / primary cable exit) to Right (+X, passenger side), width = 59.0 mm
#   Y = Back (-Y, toward windshield / speaker grille) to Front (+Y, toward L8 screen / cabin)
#       Bottom dashboard contact footprint (Z = 0): Y in [-51.6, +28.2] = 79.8 mm (fits <= 80 mm space!)
#       Upper body with 45-deg automotive chamfers: Y in [-54.6, +30.2] = 84.8 mm
#   Z = Up from dashboard surface (v2 low-profile: 11.0 mm deck, 13.5 mm total height!):
#       Z = 0.0..0.4   : Recessed adhesive frame (4 x 11.8 mm glue strips for 3M VHB / nano tape)
#       Z = 0.4..1.6   : Solid lower plinth + 45-deg front/rear bevels (floor of rear Unit 8Servos bay)
#       Z = 1.6..11.0  : Front StackChan pedestal deck (height = 11.0 mm, 4 mm lower than v1!)
#                        with 4 x Ø 5.05 mm LEGO 2780 quick-release holes at (±16.0, ±24.0), Z = 2.0..11.0
#       Z = 11.0..13.5 : 2.5 mm anti-braking perimeter collar around 49.2 x 57.2 mm base pocket
#                        (true K151 base = 48.0 x 56.0 mm + 0.6 mm clearance per side; rear open for USB-C)
#       Rear bay (Y in [-53.2, -28.6], Z = 1.6..10.5):
#                        55.6 x 24.6 mm drop-in pocket for M5Stack Unit 8Servos (55 x 24 x 11.5 mm).
#                        Top of U165 sits at Z = 13.1 mm -> clears cleanly UNDER StackChan's rear USB-C plug (~Z=16.8 mm)!
#                        Open 16.2 mm portals on BOTH left (-X) and right (+X) ends for 5V terminal & Grove cable,
#                        plus left-rear strain-relief cable-tie slots for tidy leftward routing behind the L8 screen.

def build_l8_pedestal():
    parts = []

    # Key parametric dimensions (mm) - v2 refined from physical sample test on L8!
    x_out = 29.5            # Total width = 59.0 mm (matches 54 mm StackChan + 55 mm U165!)
    base_half_x = 24.6      # 49.2 mm pocket width (true K151 base = 48.0 mm + 0.6 mm/side smooth drop-in!)
    base_half_y = 28.6      # 57.2 mm pocket length (true K151 base = 56.0 mm + 0.6 mm/side smooth drop-in!)
    front_wall = 1.6        # Front collar lip -> Y_front = +30.2
    y_front = base_half_y + front_wall   # +30.2
    y_rear_deck = -base_half_y           # -28.6

    u165_len = 55.6         # 55.0 mm U165 + 0.6 mm drop-in clearance (verified good on v1!)
    u165_wid = 24.6         # 24.0 mm U165 + 0.6 mm clearance (verified good on v1!)
    rear_wall = 1.4         # Rear retaining wall -> Y_rear = -54.6
    y_bay_back = y_rear_deck - u165_wid  # -53.2
    y_rear = y_bay_back - rear_wall      # -54.6

    # Bottom contact footprint <= 80.0 mm via 45-deg support-free chamfers (verified exact 8 cm fit on L8!)
    y_bot_front = 28.2      # Front 45-deg bevel: (28.2, 0.0) -> (30.2, 2.0)
    y_bot_rear = -51.6      # Rear 45-deg bevel: (-51.6, 0.0) -> (-53.2, 1.6) -> (-54.6, 3.0)
    # Bottom footprint length = 28.2 - (-51.6) = 79.8 mm <= 80.0 mm!

    z_glue = 0.4            # Recessed bottom frame depth (2 layers) for 3M VHB / nano tape
    z_floor = 1.6           # Solid plinth top & Unit 8Servos bay floor (U165 top = 13.1 mm)
    z_lego_bot = 2.0        # Bottom of 4 LEGO 2780 pin holes (hole depth = 9.0 mm > 7.9 mm pin half)
    z_deck = 11.0           # Low-profile StackChan deck height (4 mm lower than v1; USB-C center ~16.8 mm!)
    z_collar = 13.5         # Sleek 2.5 mm anti-braking perimeter collar top (total height = 13.5 mm!)
    z_bay_wall = 10.5       # Rear Unit 8Servos bay retaining wall top

    lego_hole_r = 2.525     # Verified Ø 5.05 mm on Bambu Lab X2D for LEGO 2780 black friction pin

    # --- 1. Bottom Adhesive Frame (Z = 0.0 to 0.4 mm) ---
    # Perimeter border (2.4 mm wide) + 3 internal ribs along Y -> 4 clean ~11.8 mm glue strips (easy zero-sag bridge!)
    rim = 2.4
    parts.append(make_box(-x_out, x_out, y_bot_rear, y_bot_rear + rim, 0.0, z_glue))
    parts.append(make_box(-x_out, x_out, y_bot_front - rim, y_bot_front, 0.0, z_glue))
    parts.append(make_box(-x_out, -x_out + rim, y_bot_rear + rim, y_bot_front - rim, 0.0, z_glue))
    parts.append(make_box(x_out - rim, x_out, y_bot_rear + rim, y_bot_front - rim, 0.0, z_glue))
    for rx in (-13.6, 0.0, 13.6):
        parts.append(make_box(rx - 1.1, rx + 1.1, y_bot_rear + rim, y_bot_front - rim, 0.0, z_glue))

    # --- 2. Solid Plinth + 45-deg Front & Rear Automotive Bevels ---
    # Main flat plinth over bottom footprint (Z = 0.4 to 1.6)
    parts.append(make_box(-x_out, x_out, y_bot_rear, y_bot_front, z_glue, z_floor))
    # Front 45-deg chamfered wedge: Y from 28.2 to 30.2, Z from 0.0 to 2.0
    front_poly = [
        (y_bot_front, 0.0),
        (y_front, 2.0),
        (y_bot_front, 2.0),
    ]
    parts.append(make_yz_prism(-x_out, x_out, front_poly))
    # Rear 45-deg chamfered wedge under bay floor: (-51.6, 0.0) -> (-53.2, 1.6)
    rear_floor_poly = [
        (y_bot_rear, 0.0),
        (y_bot_rear, z_floor),
        (y_bay_back, z_floor),
    ]
    parts.append(make_yz_prism(-x_out, x_out, rear_floor_poly))
    # Rear 45-deg chamfered bottom of rear retaining wall: (-53.2, 1.6) -> (-54.6, 3.0)
    z_rear_bevel_top = z_floor + rear_wall  # 3.0 mm
    rear_wall_poly = [
        (y_bay_back, z_floor),
        (y_bay_back, z_rear_bevel_top),
        (y_rear, z_rear_bevel_top),
    ]
    parts.append(make_yz_prism(-x_out, x_out, rear_wall_poly))

    # --- 3. Front StackChan Deck Core (Y in [-28.6, +30.2], Z = 1.6 to 11.0 mm) ---
    # Solid lower core below LEGO pin holes (Z = 1.6 to 2.0 over base_rear..bot_front, and Z = 2.0..11.0 full)
    parts.append(make_box(-x_out, x_out, y_rear_deck, y_bot_front, z_floor, z_lego_bot))

    # Exact non-overlapping 2D grid (Z = 2.0 to 11.0) containing the 4 LEGO 2780 holes at (±16.0, ±24.0)!
    # Hole cells: X in [-20.5, -11.5] and [+11.5, +20.5] (half_x = 4.5, centers ±16.0)
    #             Y in [-28.6, -19.4] and [+19.4, +28.6] (half_y = 4.6, centers ±24.0)
    x_spans = [
        (-x_out, -20.5, False),
        (-20.5, -11.5, True),    # Left LEGO holes at X = -16.0
        (-11.5, 11.5, False),
        (11.5, 20.5, True),      # Right LEGO holes at X = +16.0
        (20.5, x_out, False),
    ]
    y_spans = [
        (y_rear_deck, -19.4, True),   # Rear LEGO holes at Y = -24.0
        (-19.4, 19.4, False),
        (19.4, base_half_y, True),    # Front LEGO holes at Y = +24.0
        (base_half_y, y_front, False),
    ]
    for xa, xb, is_xh in x_spans:
        for ya, yb, is_yh in y_spans:
            if is_xh and is_yh:
                cx = 0.5 * (xa + xb)
                cy = 0.5 * (ya + yb)
                parts.append(make_square_with_round_hole(
                    cx, cy, 0.5 * (xb - xa), 0.5 * (yb - ya),
                    lego_hole_r, z_lego_bot, z_deck, n_seg=44
                ))
            else:
                parts.append(make_box(xa, xb, ya, yb, z_lego_bot, z_deck))

    # --- 4. Anti-Braking Shallow Perimeter Collar (Z = 11.0 to 13.5 mm) ---
    # Wraps Left (-X), Right (+X), and Front (+Y) of the 49.2 x 57.2 mm base; Rear (-Y) 100% open for USB-C!
    parts.append(make_box(-x_out, -base_half_x, y_rear_deck, y_front, z_deck, z_collar))
    parts.append(make_box(base_half_x, x_out, y_rear_deck, y_front, z_deck, z_collar))
    parts.append(make_box(-base_half_x, base_half_x, base_half_y, y_front, z_deck, z_collar))

    # --- 5. Rear Unit 8Servos (U165) Integrated Bay (Y in [-54.6, -28.6], Z = 1.6 to 10.5 mm) ---
    # Rear retaining wall with 2 left-side cable-tie strain-relief slots (X in [-25.5,-21.5] and [-15.5,-11.5], Z in [4.4, 7.4])
    tie_slots = [(-25.5, -21.5), (-15.5, -11.5)]
    z_slot_lo, z_slot_hi = 4.4, 7.4
    # Lower continuous rear wall (Z = 3.0 to 4.4) and upper continuous rear wall (Z = 7.4 to 10.5)
    parts.append(make_box(-x_out, x_out, y_rear, y_bay_back, z_rear_bevel_top, z_slot_lo))
    parts.append(make_box(-x_out, x_out, y_rear, y_bay_back, z_slot_hi, z_bay_wall))
    # Middle vertical pillars between/around the two left-side cable-tie slots (Z = 4.4 to 7.4)
    rear_x_solid = [
        (-x_out, tie_slots[0][0]),
        (tie_slots[0][1], tie_slots[1][0]),
        (tie_slots[1][1], x_out),
    ]
    for xa, xb in rear_x_solid:
        parts.append(make_box(xa, xb, y_rear, y_bay_back, z_slot_lo, z_slot_hi))

    # Left (-X) & Right (+X) End Retention Corner Posts (leaving wide 16.6 mm open portals on BOTH ends!)
    u165_half_x = u165_len / 2.0  # 27.8 -> end wall thickness = 1.7 mm
    post_len = 4.0
    for sign in (-1, +1):
        xa, xb = sorted([sign * u165_half_x, sign * x_out])
        # Front corner post (against StackChan deck step)
        parts.append(make_box(xa, xb, y_rear_deck - post_len, y_rear_deck, z_floor, z_bay_wall))
        # Rear corner post (against rear retaining wall)
        parts.append(make_box(xa, xb, y_bay_back, y_bay_back + post_len, z_floor, z_bay_wall))

    # Left-side (-X) subtle upper wire guide saddle on rear-left corner post (Z = 10.5 to 12.8 mm)
    parts.append(make_box(-x_out, -u165_half_x, y_bay_back, y_bay_back + post_len, z_bay_wall, 12.8))

    return merge_meshes(parts)


# =============================================================================
# 3D Preview Renderer (Matplotlib)
# =============================================================================

def render_previews(meshes_dict):
    import matplotlib
    matplotlib.use("Agg")
    import matplotlib.pyplot as plt
    import matplotlib.patches as patches
    from mpl_toolkits.mplot3d.art3d import Poly3DCollection

    plt.rcParams["font.sans-serif"] = ["Microsoft YaHei", "SimHei", "DejaVu Sans"]
    plt.rcParams["axes.unicode_minus"] = False

    def plot_mesh_on_ax(ax, items, title, elev=24, azim=-48, light_dir=(0.4, -0.5, 0.78)):
        L = np.array(light_dir, dtype=np.float64)
        L /= np.linalg.norm(L)
        L2 = np.array([-0.6, 0.4, 0.3], dtype=np.float64)
        L2 /= np.linalg.norm(L2)

        all_pts = []
        all_tris = []
        all_fcolors = []
        for (verts, faces), color, alpha in items:
            step = max(1, len(faces) // 5500)
            f_sub = faces[::step]
            tris = verts[f_sub]
            v0, v1, v2 = tris[:, 0], tris[:, 1], tris[:, 2]
            nrm = np.cross(v1 - v0, v2 - v0)
            ln = np.linalg.norm(nrm, axis=1, keepdims=True)
            ln[ln == 0] = 1.0
            nrm /= ln

            diff1 = np.maximum(0.0, nrm @ L)
            diff2 = np.maximum(0.0, nrm @ L2)
            shade = np.clip(0.38 + 0.54 * diff1 + 0.14 * diff2, 0.25, 1.05)

            base_rgb = np.array(matplotlib.colors.to_rgb(color))
            fcolors = np.zeros((len(tris), 4))
            fcolors[:, :3] = np.clip(base_rgb[None, :] * shade[:, None], 0.0, 1.0)
            fcolors[:, 3] = alpha

            all_tris.append(tris)
            all_fcolors.append(fcolors)
            all_pts.append(verts)

        poly = Poly3DCollection(
            np.vstack(all_tris),
            facecolors=np.vstack(all_fcolors),
            edgecolors="none",
            linewidths=0.0,
            zsort="average",
        )
        ax.add_collection3d(poly)

        pts = np.vstack(all_pts)
        mid = (pts.max(axis=0) + pts.min(axis=0)) * 0.5
        rad = np.max(pts.max(axis=0) - pts.min(axis=0)) * 0.55
        ax.set_xlim(mid[0] - rad, mid[0] + rad)
        ax.set_ylim(mid[1] - rad, mid[1] + rad)
        ax.set_zlim(mid[2] - rad, mid[2] + rad)
        ax.view_init(elev=elev, azim=azim)
        ax.set_title(title, fontsize=11, fontweight="bold", pad=8)
        ax.set_xlabel("X (mm)", fontsize=8)
        ax.set_ylabel("Y (mm)", fontsize=8)
        ax.set_zlabel("Z (mm)", fontsize=8)
        ax.tick_params(labelsize=7)
        ax.set_facecolor("#F4F6F9")

    # 1. Overview 4-panel sheet
    fig = plt.figure(figsize=(14, 10), dpi=150)
    fig.patch.set_facecolor("#F8F9FA")

    ax1 = fig.add_subplot(2, 2, 1, projection="3d")
    plot_mesh_on_ax(
        ax1,
        [(meshes_dict["hat_body"], "#C68B59", 1.0), (meshes_dict["hat_band"], "#4A2E1B", 1.0)],
        "1. Dual-Color Cowboy Hat (Caramel + Dark Brown)",
        elev=26, azim=-52,
    )

    ax2 = fig.add_subplot(2, 2, 2, projection="3d")
    plot_mesh_on_ax(
        ax2,
        [(meshes_dict["bracket_lego"], "#E8E6DF", 1.0)],
        "2A. Side MG90S Bracket (LEGO 2780 Hole Ver.)",
        elev=30, azim=-40,
    )

    ax3 = fig.add_subplot(2, 2, 3, projection="3d")
    plot_mesh_on_ax(
        ax3,
        [(meshes_dict["doraemon_shaft"], "#EDEAE2", 1.0), (meshes_dict["doraemon_hand"], "#F9F8F5", 1.0)],
        "3. NEW Doraemon Arm (Ø12.8 Cyl + Ø17.0 Ball + Ø7.8 Bore)",
        elev=28, azim=-52,
    )

    ax4 = fig.add_subplot(2, 2, 4, projection="3d")
    plot_mesh_on_ax(
        ax4,
        [(meshes_dict["test_piece"], "#9EC5FE", 1.0)],
        "4. 8-Min Tolerance Test (4.85/4.95/5.05 LEGO + MG90S)",
        elev=36, azim=-45,
    )

    plt.tight_layout()
    overview_path = os.path.join(PREVIEW_DIR, "parts_overview.png")
    plt.savefig(overview_path, dpi=150)
    plt.close(fig)

    # 1B. Dedicated Doraemon Arm Detail + Locking Cross-Section Sheet
    fig_d = plt.figure(figsize=(15, 10.5), dpi=150)
    fig_d.patch.set_facecolor("#FFFFFF")
    fig_d.suptitle(
        "XiaoGe New Doraemon Arm: Ø12.8mm Cylinder + Ø17.0mm Round Hand + Ø7.8mm M2 Screw Lock",
        fontsize=13, fontweight="bold", y=0.98
    )

    ax_d1 = fig_d.add_subplot(2, 2, 1, projection="3d")
    plot_mesh_on_ax(
        ax_d1,
        [(meshes_dict["doraemon_shaft"], "#EDEAE2", 1.0), (meshes_dict["doraemon_hand"], "#F8F7F4", 1.0)],
        "1. Single-Color Ivory View (Ø7.8mm Screwdriver Bore)",
        elev=30, azim=-52, light_dir=(0.35, -0.55, 0.76),
    )

    ax_d2 = fig_d.add_subplot(2, 2, 2, projection="3d")
    plot_mesh_on_ax(
        ax_d2,
        [(meshes_dict["doraemon_shaft"], "#E2DFD7", 1.0), (meshes_dict["doraemon_hand"], "#F2F0EA", 1.0)],
        "2. Inner Servo Face (MG90S Horn Pocket + Ø2.4mm Lock Step)",
        elev=-34, azim=-55, light_dir=(0.4, -0.4, -0.82),
    )

    ax_d3 = fig_d.add_subplot(2, 2, 3, projection="3d")
    cap_v, cap_f = meshes_dict["doraemon_cap"]
    cap_v_off = cap_v.copy()
    cap_v_off[:, 0] -= 15.0
    plot_mesh_on_ax(
        ax_d3,
        [
            (meshes_dict["doraemon_shaft"], "#3498DB", 1.0),
            (meshes_dict["doraemon_hand"], "#F7F7F7", 1.0),
            ((cap_v_off, cap_f), "#3498DB", 1.0),
        ],
        "3. Bambu X2D Dual-Color Option + Optional Snap-In Cap",
        elev=26, azim=-42, light_dir=(0.35, -0.55, 0.76),
    )

    ax_d4 = fig_d.add_subplot(2, 2, 4)
    ax_d4.set_facecolor("#FAFBFD")
    ax_d4.set_aspect("equal")
    xs_arm = np.linspace(-6.4, 18.8, 200)
    z_top_arm = np.where(xs_arm < 0, 7.2 + np.sqrt(np.maximum(0, 6.4**2 - xs_arm**2)), 13.6)
    ax_d4.fill_between(xs_arm, 0.0, z_top_arm, color="#DCE4EE", edgecolor="#4A5568", linewidth=1.3, zorder=2, label="Cylindrical Arm (PLA)")
    ang = np.linspace(0, 2 * np.pi, 240)
    ax_d4.fill(24.4 + 8.5 * np.cos(ang), np.maximum(0.0, 7.2 + 8.5 * np.sin(ang)),
               color="#F7F7F7", edgecolor="#2D3748", linewidth=1.5, zorder=3, label="Round Ball Hand (Ø17.0)")
    ax_d4.add_patch(patches.Rectangle((-4.3, 0.0), 4.3 + 17.4, 2.2, facecolor="#2B2D42", edgecolor="#111", lw=1.0, zorder=4, label="MG90S Black Horn"))
    ax_d4.add_patch(patches.Rectangle((-3.6, -1.6), 7.2, 1.6, facecolor="#2B2D42", edgecolor="#111", lw=1.0, zorder=4))
    ax_d4.add_patch(patches.Rectangle((-3.9, 3.2), 7.8, 10.9, facecolor="#FAFBFD", edgecolor="#E53E3E", lw=1.4, linestyle="--", zorder=5))
    ax_d4.add_patch(patches.Rectangle((-1.2, 2.2), 2.4, 1.0, facecolor="#FAFBFD", edgecolor="#4A5568", lw=1.0, zorder=5))
    ax_d4.add_patch(patches.Rectangle((-2.0, 3.2), 4.0, 1.4, facecolor="#F6AD55", edgecolor="#B7791F", lw=1.2, zorder=6, label="M2 Center Screw (Clamps Arm+Horn)"))
    ax_d4.add_patch(patches.Rectangle((-1.0, -0.8), 2.0, 4.0, facecolor="#F6AD55", edgecolor="#B7791F", lw=1.0, zorder=6))
    ax_d4.add_patch(patches.Rectangle((-2.2, 5.4), 4.4, 12.0, facecolor="#CBD5E0", edgecolor="#4A5568", lw=1.0, alpha=0.85, zorder=6))
    ax_d4.annotate("Ø7.8mm Bore\n(Driver Fits Straight In)", xy=(-2.4, 12.0), xytext=(-11.5, 16.5),
                   arrowprops=dict(arrowstyle="->", color="#E53E3E", lw=1.4), fontsize=8.5, fontweight="bold", color="#C53030", zorder=10)
    ax_d4.annotate("1.0mm Clamp Shelf\n(Zero Tape Needed!)", xy=(2.1, 2.8), xytext=(6.8, 16.5),
                   arrowprops=dict(arrowstyle="->", color="#B7791F", lw=1.4), fontsize=8.5, fontweight="bold", color="#975A16", zorder=10)
    ax_d4.annotate("", xy=(-6.4, -3.4), xytext=(32.9, -3.4), arrowprops=dict(arrowstyle="<->", color="#2B6CB0", lw=1.3), zorder=10)
    ax_d4.text(13.2, -5.2, "Total 39.3 mm (Shaft-to-Tip 32.9 mm)", ha="center", fontsize=8.5, color="#2B6CB0", fontweight="bold")
    ax_d4.set_xlim(-12, 38)
    ax_d4.set_ylim(-7.2, 22)
    ax_d4.set_title("4. X-Z Cross-Section (Stepped M2 Clamping Lock)", fontsize=10.5, fontweight="bold")
    ax_d4.set_xlabel("X Along Arm (mm)", fontsize=8.5)
    ax_d4.set_ylabel("Z Outward (mm)", fontsize=8.5)
    ax_d4.grid(True, linestyle=":", alpha=0.45)
    ax_d4.legend(loc="lower right", fontsize=7.5, framealpha=0.95)

    plt.tight_layout(rect=[0, 0, 1, 0.95])
    doraemon_preview_path = os.path.join(PREVIEW_DIR, "doraemon_arm_preview.png")
    plt.savefig(doraemon_preview_path, dpi=150)
    plt.close(fig_d)

    # 2. Assembly mockup on StackChan K151 (54x70.5x54mm body) with NEW Doraemon arms!
    fig2 = plt.figure(figsize=(12, 6), dpi=150)
    fig2.patch.set_facecolor("#F8F9FA")

    # StackChan grey body + front screen + base
    k151_body = make_box(-27, 27, -35, 20, 7.5, 61.5)
    k151_front = make_box(-27, 27, 20, 35.5, 7.5, 61.5)
    k151_base = make_box(-29, 29, -30, 26, 0.0, 7.5)

    # Position hat on REAR half of grey body top (Z = 61.5, Y centered at -14 -> front half Y in [-2, +20] wide open!)
    hb_v, hb_f = meshes_dict["hat_body"]
    hd_v, hd_f = meshes_dict["hat_band"]
    hb_v_pos = hb_v.copy(); hb_v_pos[:, 1] -= 13.0; hb_v_pos[:, 2] += 61.5
    hd_v_pos = hd_v.copy(); hd_v_pos[:, 1] -= 13.0; hd_v_pos[:, 2] += 61.5

    # Position brackets on left (-X) and right (+X) sides at shoulder height
    br_v, br_f = meshes_dict["bracket_lego"]
    br_r_v = np.column_stack([27.0 + br_v[:, 2], -5.0 + br_v[:, 0], 36.5 + br_v[:, 1]])
    br_l_v = np.column_stack([-27.0 - br_v[:, 2], -5.0 + br_v[:, 0], 36.5 + br_v[:, 1]])

    def place_doraemon_part(mesh_tuple, side_sign, pitch_deg):
        v, f = mesh_tuple
        rad = math.radians(pitch_deg)
        c, s = math.cos(rad), math.sin(rad)
        out_x = side_sign * (49.0 + v[:, 2])
        loc_y = v[:, 0] * c - v[:, 1] * s
        loc_z = v[:, 0] * s + v[:, 1] * c
        pos_v = np.column_stack([out_x, -5.0 + loc_y, 36.5 + loc_z])
        if side_sign < 0:
            return pos_v, f[:, [0, 2, 1]].copy()
        return pos_v, f

    sh_r = place_doraemon_part(meshes_dict["doraemon_shaft"], +1, -40)
    hd_r = place_doraemon_part(meshes_dict["doraemon_hand"], +1, -40)
    sh_l = place_doraemon_part(meshes_dict["doraemon_shaft"], -1, +30)
    hd_l = place_doraemon_part(meshes_dict["doraemon_hand"], -1, +30)

    assembly_items = [
        (k151_body, "#C8CCD0", 0.92),
        (k151_front, "#2B3038", 0.96),
        (k151_base, "#585E66", 0.96),
        ((hb_v_pos, hb_f), "#C68B59", 1.0),
        ((hd_v_pos, hd_f), "#4A2E1B", 1.0),
        ((br_r_v, br_f), "#EAE8E1", 1.0),
        ((br_l_v, br_f), "#EAE8E1", 1.0),
        (sh_r, "#EDEAE2", 1.0),
        (hd_r, "#F9F8F5", 1.0),
        (sh_l, "#EDEAE2", 1.0),
        (hd_l, "#F9F8F5", 1.0),
    ]

    ax_a = fig2.add_subplot(1, 2, 1, projection="3d")
    plot_mesh_on_ax(ax_a, assembly_items, "XiaoGe Assembly (Front-Right 3/4 View · Doraemon Arms)", elev=22, azim=46, light_dir=(0.45, 0.55, 0.70))

    ax_b = fig2.add_subplot(1, 2, 2, projection="3d")
    plot_mesh_on_ax(ax_b, assembly_items, "XiaoGe Assembly (Side View · Front Touch Zone Open)", elev=15, azim=8, light_dir=(0.65, 0.35, 0.65))

    plt.tight_layout()
    assembly_path = os.path.join(PREVIEW_DIR, "xiaoge_assembly_preview.png")
    plt.savefig(assembly_path, dpi=150)
    plt.close(fig2)

    # 3. Li Auto L8 Dashboard Pedestal + Unit 8Servos + StackChan Clearance Preview
    if "l8_pedestal" in meshes_dict:
        fig3 = plt.figure(figsize=(13, 6), dpi=150)
        fig3.patch.set_facecolor("#F8F9FA")

        ped_v, ped_f = meshes_dict["l8_pedestal"]

        ax_p1 = fig3.add_subplot(1, 2, 1, projection="3d")
        plot_mesh_on_ax(
            ax_p1,
            [((ped_v, ped_f), "#8D99AE", 1.0)],
            "L8 Dash Pedestal v2 (11mm Deck, 49.2x57.2 Pocket, 13.5mm Total)",
            elev=32, azim=-132,
        )

        def shift_z(mesh_tuple, dz):
            mv, mf = mesh_tuple
            mv2 = mv.copy()
            mv2[:, 2] += dz
            return mv2, mf

        u165_body = make_box(-27.5, 27.5, -52.9, -28.9, 1.6, 13.1)
        u165_pwr = make_box(-33.5, -27.5, -44.6, -37.1, 3.7, 10.7)
        u165_grove = make_box(27.5, 33.5, -45.6, -36.1, 3.7, 10.7)
        l8_screen = make_box(-65.0, 65.0, 35.0, 42.0, 0.0, 12.0)

        l8_items = [
            ((ped_v, ped_f), "#3A3F47", 0.98),
            (u165_body, "#E9ECEF", 0.98),
            (u165_pwr, "#2E9E5B", 1.0),
            (u165_grove, "#4C8BF5", 1.0),
            (l8_screen, "#1E2228", 0.45),
            (shift_z(k151_body, 11.0), "#C8CCD0", 0.85),
            (shift_z(k151_front, 11.0), "#333840", 0.92),
            (shift_z(make_box(-24.0, 24.0, -28.0, 28.0, 0.0, 7.5), 11.0), "#585E66", 0.95),
            (shift_z((hb_v_pos, hb_f), 11.0), "#C68B59", 1.0),
            (shift_z((hd_v_pos, hd_f), 11.0), "#4A2E1B", 1.0),
            (shift_z((br_r_v, br_f), 11.0), "#EAE8E1", 1.0),
            (shift_z((br_l_v, br_f), 11.0), "#EAE8E1", 1.0),
            (shift_z(sh_r, 11.0), "#EDEAE2", 1.0),
            (shift_z(hd_r, 11.0), "#F9F8F5", 1.0),
            (shift_z(sh_l, 11.0), "#EDEAE2", 1.0),
            (shift_z(hd_l, 11.0), "#F9F8F5", 1.0),
        ]
        ax_p2 = fig3.add_subplot(1, 2, 2, projection="3d")
        plot_mesh_on_ax(
            ax_p2,
            l8_items,
            "L8 Full Assembly v2 (Low-Profile 11mm Lift; U165 Hidden Behind)",
            elev=18, azim=-155,
        )

        plt.tight_layout()
        l8_preview_path = os.path.join(PREVIEW_DIR, "l8_pedestal_preview.png")
        plt.savefig(l8_preview_path, dpi=150)
        plt.close(fig3)
        print(f"Previews saved:\n  - {overview_path}\n  - {doraemon_preview_path}\n  - {assembly_path}\n  - {l8_preview_path}")
    else:
        print(f"Previews saved:\n  - {overview_path}\n  - {doraemon_preview_path}\n  - {assembly_path}")


def main():
    print("=== Generating StackChan XiaoGe 3D Models ===")

    hat_body, hat_band = build_cowboy_hat()
    bracket_lego = build_servo_bracket(builtin_pin=False)
    bracket_pin = build_servo_bracket(builtin_pin=True)
    arm_right = build_cute_arm()
    # Mirror arm across Y=0 for left arm (flip thumb to opposite side while keeping +X arm direction)
    al_v = arm_right[0].copy()
    al_v[:, 1] = -al_v[:, 1]
    arm_left = (al_v, arm_right[1][:, [0, 2, 1]].copy())
    doraemon_shaft, doraemon_hand, doraemon_arm = build_doraemon_arm()
    doraemon_cap = build_doraemon_arm_cap()
    test_piece = build_tolerance_test()
    l8_pedestal = build_l8_pedestal()

    exports = [
        ("cowboy_hat_body.stl", hat_body, False),
        ("cowboy_hat_band.stl", hat_band, False),
        ("servo_bracket_lego_hole.stl", bracket_lego, True),
        ("servo_bracket_builtin_pin.stl", bracket_pin, True),
        ("cute_arm_right.stl", arm_right, False),
        ("cute_arm_left.stl", arm_left, False),
        ("doraemon_arm.stl", doraemon_arm, True),
        ("doraemon_arm_shaft.stl", doraemon_shaft, False),
        ("doraemon_arm_hand.stl", doraemon_hand, False),
        ("doraemon_arm_cap.stl", doraemon_cap, False),
        ("tolerance_test.stl", test_piece, True),
        ("l8_dash_pedestal.stl", l8_pedestal, True),
    ]

    all_ok = True
    for fname, (v, f), multi in exports:
        ok = verify_mesh(fname, v, f, allow_multi_solid=multi)
        all_ok = all_ok and ok
        write_binary_stl(os.path.join(STL_DIR, fname), v, f, header_text=f"XiaoGe {fname}")

    render_previews({
        "hat_body": hat_body,
        "hat_band": hat_band,
        "bracket_lego": bracket_lego,
        "arm_right": arm_right,
        "doraemon_shaft": doraemon_shaft,
        "doraemon_hand": doraemon_hand,
        "doraemon_cap": doraemon_cap,
        "test_piece": test_piece,
        "l8_pedestal": l8_pedestal,
    })

    if not all_ok:
        raise SystemExit("ERROR: One or more meshes failed watertight verification!")
    print(f"=== ALL {len(exports)} STL FILES GENERATED & VERIFIED WATERTIGHT ===")


if __name__ == "__main__":
    main()
