"""Compare standalone AMD Vulkan triangle queries with a CPU reference."""

import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile

import numpy as np


def read_scene(path):
    data = path.read_bytes()
    if len(data) < 88 or data[:8] != b"TRASCNE1":
        raise ValueError("Expected a TRASCNE1 scene")
    vertices, indices, width, height = struct.unpack_from("<4I", data, 8)
    if not vertices or not indices or indices % 3 or len(data) != 88 + vertices * 12 + indices * 4:
        raise ValueError("Invalid scene counts")
    positions = np.frombuffer(data, dtype="<f4", count=vertices * 3, offset=88).reshape(-1, 3)
    faces = np.frombuffer(data, dtype="<u4", count=indices, offset=88 + vertices * 12).reshape(-1, 3)
    clip_from_scene = np.frombuffer(data, dtype="<f4", count=16, offset=24).reshape(4, 4).T
    return positions[faces].astype(np.float64), np.linalg.inv(clip_from_scene), (width, height)


def camera_rays(scene_from_clip):
    def unproject(x, y, z):
        point = scene_from_clip @ [x, y, z, 1.0]
        return point[:3] / point[3]

    rays = []
    for y in np.linspace(-0.4, 0.4, 5):
        for x in np.linspace(-0.4, 0.4, 5):
            origin = unproject(x, y, 0)
            direction = unproject(x, y, 0.999) - origin
            rays.append([*origin, 0.1, *(direction / np.linalg.norm(direction)), 100000])
    # The control ray ends just past the camera near plane.
    rays.append([*unproject(0, 0, 0), 0.01, 0, 0, 1, 0.02])
    return np.array(rays, dtype="<f4")


MISS = 2**32 - 1


def cpu_intersections(triangles, rays):
    a, b, c = triangles.transpose(1, 0, 2)
    ab, ac = b - a, c - a
    hits = []
    for ray in rays:
        direction = ray[4:7]
        relative = ray[:3] - a
        p = np.cross(direction, ac)
        q = np.cross(relative, ab)
        det = np.einsum("ij,ij->i", ab, p)
        valid = np.abs(det) > 1e-7
        inverse = np.divide(1, det, out=np.zeros_like(det), where=valid)
        u = np.einsum("ij,ij->i", relative, p) * inverse
        v = (q @ direction) * inverse
        distance = np.einsum("ij,ij->i", ac, q) * inverse
        hit = valid & (u >= 0) & (v >= 0) & (u + v <= 1)
        candidate = np.where(hit & (distance >= ray[3]) & (distance <= ray[7]), distance, np.inf)
        hits.append(int(candidate.argmin()) if np.isfinite(candidate).any() else MISS)
    return hits


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("probe", type=Path)
    parser.add_argument("scene", type=Path)
    args = parser.parse_args()
    triangles, transform, resolution = read_scene(args.scene)
    rays = camera_rays(transform)
    cpu = cpu_intersections(triangles, rays)

    with tempfile.TemporaryDirectory(prefix="tra-rr-") as scratch:
        ray_file = Path(scratch) / "rays.bin"
        rays.tofile(ray_file)
        output = subprocess.check_output([args.probe.resolve(), args.scene.resolve(), ray_file], text=True)
    gpu = [int(line) for line in output.splitlines()]
    print(json.dumps({
        "scene_resolution": resolution,
        "triangles": len(triangles),
        "rays": len(rays),
        "cpu_hits": cpu,
        "gpu_hits": gpu,
        "all_primitive_ids_match": cpu == gpu,
    }, indent=2))
    return 0 if cpu == gpu and any(hit != MISS for hit in cpu) else 1


if __name__ == "__main__":
    raise SystemExit(main())
