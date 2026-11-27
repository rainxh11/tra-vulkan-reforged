"""Verify bidirectional Vulkan GPU transport and, optionally, the FidelityFX SDF build."""

import argparse
import json
from pathlib import Path
from queue import Queue
import re
import subprocess
from threading import Thread


def verify_transport(producer_path, worker_path):
    producer = subprocess.Popen(
        [producer_path], text=True, stdout=subprocess.PIPE, stderr=subprocess.PIPE
    )
    ready = Queue()
    reader = Thread(target=lambda: ready.put(producer.stdout.readline()), daemon=True)
    reader.start()
    try:
        handshake = ready.get(timeout=15).strip().split()
        if len(handshake) != 7 or handshake[0] != "ready":
            _, errors = producer.communicate(timeout=5)
            raise RuntimeError(f"Transport handshake failed: {errors.strip()}")
        worker = subprocess.run(
            [worker_path, *handshake[1:]], text=True, capture_output=True, timeout=15
        )
        if worker.returncode:
            raise RuntimeError(f"Vulkan worker failed: {worker.stderr.strip()}")
        output, errors = producer.communicate(timeout=15)
        if producer.returncode or "Vulkan transfer verified (32-bit)" not in output:
            raise RuntimeError(f"Vulkan producer failed: {errors.strip()}")
        if "Vulkan transfer verified (64-bit)" not in worker.stdout:
            raise RuntimeError("Expected a 64-bit worker")
        return {
            "payload_bytes_each_direction": 2560 * 1440 * 4,
            "producer_bits": 32,
            "worker_bits": 64,
            "adapter_luid": handshake[1],
        }
    finally:
        if producer.poll() is None:
            producer.kill()
            producer.wait(timeout=5)
        reader.join(timeout=5)
        producer.stdout.close()
        producer.stderr.close()


def verify_brixelizer(worker_path, scene, frame=None):
    command = [worker_path, "--scene", scene]
    if frame:
        command.extend(["--frame", frame])
    result = subprocess.run(
        command, text=True, capture_output=True, timeout=45, check=True
    )
    summary = re.search(
        r"([0-9]+) triangles, ([0-9]+) occupied cells / ([0-9]+), scene source ([0-9]+)x([0-9]+), "
        r"GI context initialized at half resolution",
        result.stdout,
    )
    if not summary:
        raise RuntimeError("Brixelizer did not report GPU brick-map verification")
    triangles, occupied, cascade_cells, width, height = map(int, summary.groups())
    report = {
        "triangles": triangles,
        "occupied_cells": occupied,
        "cascade_cells": cascade_cells,
        "scene_resolution": [width, height],
        "gi_context_initialized": True,
    }
    if frame:
        reports = re.findall(
            r"GI (diffuse|specular): ([0-9]+) illuminated pixels / ([0-9]+), checksum ([0-9a-f]+)",
            result.stdout,
        )
        replay = re.search(r"GI replay: ([0-9]+) dispatches, ([0-9]+) captured depth samples", result.stdout)
        if not replay or {entry[0] for entry in reports} != {"diffuse", "specular"}:
            raise RuntimeError("Brixelizer GI did not verify both replay outputs")
        report["replay_dispatches"], report["captured_depth_samples"] = map(int, replay.groups())
        report["gi_outputs"] = {
            key: {"illuminated_pixels": int(lit), "total_pixels": int(count), "checksum": checksum}
            for key, lit, count, checksum in reports
        }
    return report


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("producer", type=Path)
    parser.add_argument("worker", type=Path)
    parser.add_argument("--scene", type=Path)
    parser.add_argument("--frame", type=Path)
    args = parser.parse_args()
    if args.frame and not args.scene:
        parser.error("--frame requires --scene")
    result = {"transport": verify_transport(args.producer.resolve(), args.worker.resolve())}
    if args.scene:
        result["brixelizer"] = verify_brixelizer(
            args.worker.resolve(), args.scene.resolve(), args.frame.resolve() if args.frame else None
        )
    print(json.dumps(result, indent=2))


if __name__ == "__main__":
    main()
