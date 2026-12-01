#!/usr/bin/env python
"""
Generates a tiny local 3D Tiles 1.1 tileset (tileset.json + one .glb tile) for
testing local loading: a 1.2 km ground plate with a ring of coloured towers.

The tileset is georeferenced with a standard East-North-Up root `transform`
(the way most exported tilesets are), so it also exercises tile rotation.

Usage: python make_sample_tileset.py [output_dir] [--lat 39.7392] [--lon -104.9903] [--height 1600]
No third-party dependencies.
"""
import argparse
import json
import math
import os
import struct

# WGS84
A = 6378137.0
E2 = 6.69437999014e-3


def enu_to_ecef_matrix(lat_deg, lon_deg, h):
    lat, lon = math.radians(lat_deg), math.radians(lon_deg)
    sl, cl, so, co = math.sin(lat), math.cos(lat), math.sin(lon), math.cos(lon)
    n = A / math.sqrt(1 - E2 * sl * sl)
    x = (n + h) * cl * co
    y = (n + h) * cl * so
    z = (n * (1 - E2) + h) * sl
    east = (-so, co, 0.0)
    north = (-sl * co, -sl * so, cl)
    up = (cl * co, cl * so, sl)
    # Column-major 4x4, as 3D Tiles expects
    return [*east, 0.0, *north, 0.0, *up, 0.0, x, y, z, 1.0]


def box(cx, cz, half_x, half_z, y0, y1):
    """Axis-aligned box in glTF space (x = east, y = up, z = south). Returns (positions, normals, indices)."""
    x0, x1, z0, z1 = cx - half_x, cx + half_x, cz - half_z, cz + half_z
    faces = [
        ((0, 1, 0), [(x0, y1, z0), (x0, y1, z1), (x1, y1, z1), (x1, y1, z0)]),  # top
        ((0, -1, 0), [(x0, y0, z0), (x1, y0, z0), (x1, y0, z1), (x0, y0, z1)]),  # bottom
        ((1, 0, 0), [(x1, y0, z0), (x1, y1, z0), (x1, y1, z1), (x1, y0, z1)]),  # +x
        ((-1, 0, 0), [(x0, y0, z0), (x0, y0, z1), (x0, y1, z1), (x0, y1, z0)]),  # -x
        ((0, 0, 1), [(x0, y0, z1), (x1, y0, z1), (x1, y1, z1), (x0, y1, z1)]),  # +z
        ((0, 0, -1), [(x0, y0, z0), (x0, y1, z0), (x1, y1, z0), (x1, y0, z0)]),  # -z
    ]
    pos, nrm, idx = [], [], []
    for normal, quad in faces:
        base = len(pos)
        pos += quad
        nrm += [normal] * 4
        idx += [base, base + 1, base + 2, base, base + 2, base + 3]  # CCW seen from outside
    return pos, nrm, idx


def build_glb(primitives):
    """primitives: list of (positions, normals, indices, rgba)."""
    bin_chunk = bytearray()
    buffer_views, accessors, materials, gltf_prims = [], [], [], []

    def add_view(data, target):
        while len(bin_chunk) % 4:
            bin_chunk.append(0)
        buffer_views.append({"buffer": 0, "byteOffset": len(bin_chunk), "byteLength": len(data), "target": target})
        bin_chunk.extend(data)
        return len(buffer_views) - 1

    for pos, nrm, idx, rgba in primitives:
        pos_bytes = b"".join(struct.pack("<3f", *p) for p in pos)
        nrm_bytes = b"".join(struct.pack("<3f", *n) for n in nrm)
        idx_bytes = b"".join(struct.pack("<I", i) for i in idx)
        mins = [min(p[i] for p in pos) for i in range(3)]
        maxs = [max(p[i] for p in pos) for i in range(3)]
        pa = len(accessors)
        accessors.append({"bufferView": add_view(pos_bytes, 34962), "componentType": 5126, "count": len(pos),
                          "type": "VEC3", "min": mins, "max": maxs})
        accessors.append({"bufferView": add_view(nrm_bytes, 34962), "componentType": 5126, "count": len(nrm),
                          "type": "VEC3"})
        accessors.append({"bufferView": add_view(idx_bytes, 34963), "componentType": 5125, "count": len(idx),
                          "type": "SCALAR"})
        materials.append({"pbrMetallicRoughness": {"baseColorFactor": rgba, "metallicFactor": 0.0,
                                                   "roughnessFactor": 0.9}})
        gltf_prims.append({"attributes": {"POSITION": pa, "NORMAL": pa + 1}, "indices": pa + 2,
                           "material": len(materials) - 1, "mode": 4})

    while len(bin_chunk) % 4:
        bin_chunk.append(0)
    gltf = {
        "asset": {"version": "2.0", "generator": "3D-Tiles-For-Godot make_sample_tileset.py"},
        "scene": 0,
        "scenes": [{"nodes": [0]}],
        "nodes": [{"mesh": 0, "name": "sample"}],
        "meshes": [{"primitives": gltf_prims}],
        "materials": materials,
        "accessors": accessors,
        "bufferViews": buffer_views,
        "buffers": [{"byteLength": len(bin_chunk)}],
    }
    json_bytes = json.dumps(gltf, separators=(",", ":")).encode("utf-8")
    json_bytes += b" " * ((4 - len(json_bytes) % 4) % 4)
    total = 12 + 8 + len(json_bytes) + 8 + len(bin_chunk)
    return (struct.pack("<III", 0x46546C67, 2, total)
            + struct.pack("<II", len(json_bytes), 0x4E4F534A) + json_bytes
            + struct.pack("<II", len(bin_chunk), 0x004E4942) + bytes(bin_chunk))


def main():
    here = os.path.dirname(os.path.abspath(__file__))
    parser = argparse.ArgumentParser()
    parser.add_argument("output", nargs="?", default=os.path.join(here, "..", "tilesets", "sample_city"))
    parser.add_argument("--lat", type=float, default=39.7392)
    parser.add_argument("--lon", type=float, default=-104.9903)
    parser.add_argument("--height", type=float, default=1600.0)
    args = parser.parse_args()
    os.makedirs(args.output, exist_ok=True)

    prims = [(*box(0, 0, 600, 600, -2, 0), [0.35, 0.45, 0.35, 1.0])]  # ground plate
    colours = [[0.9, 0.2, 0.2, 1], [0.95, 0.6, 0.1, 1], [0.95, 0.9, 0.2, 1], [0.3, 0.8, 0.3, 1],
               [0.2, 0.7, 0.9, 1], [0.25, 0.35, 0.95, 1], [0.6, 0.3, 0.9, 1], [0.9, 0.4, 0.7, 1]]
    for i, rgba in enumerate(colours):
        angle = 2 * math.pi * i / len(colours)  # i = 0 is due east, counter-clockwise seen from above
        cx, cz = 250 * math.cos(angle), -250 * math.sin(angle)
        prims.append((*box(cx, cz, 20, 20, 0, 40 + 15 * i), rgba))
    prims.append((*box(0, -120, 5, 5, 0, 80), [1, 1, 1, 1]))  # white mast 120 m north of the centre

    with open(os.path.join(args.output, "sample_city.glb"), "wb") as f:
        f.write(build_glb(prims))

    tileset = {
        "asset": {"version": "1.1"},
        "geometricError": 500,
        "root": {
            "transform": enu_to_ecef_matrix(args.lat, args.lon, args.height),
            # Local ENU frame (z up): centre (0, 0, 70), half axes 600 / 600 / 75
            "boundingVolume": {"box": [0, 0, 70, 600, 0, 0, 0, 600, 0, 0, 0, 75]},
            "geometricError": 0,
            "refine": "REPLACE",
            "content": {"uri": "sample_city.glb"},
        },
    }
    with open(os.path.join(args.output, "tileset.json"), "w") as f:
        json.dump(tileset, f, indent=2)
    print(f"Wrote sample tileset to {os.path.abspath(args.output)} at lat={args.lat} lon={args.lon} h={args.height}")


if __name__ == "__main__":
    main()
