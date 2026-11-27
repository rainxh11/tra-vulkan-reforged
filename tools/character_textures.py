"""Build a separate high-fidelity texture cache for Anniversary characters."""

import argparse
from collections import Counter
from concurrent.futures import ThreadPoolExecutor
from contextlib import ExitStack
import json
from pathlib import Path
import re

from PIL import Image, ImageChops, ImageMath

from bigfile import read_bigfile
from repack_upscaled import encode_texture, texture_headers
from upscale_textures import upscale


CHARACTER = re.compile(
    r"(?:(?:c_|g_|cine_|frontend_)?lara(?:_[a-z]+)?|"
    r"bat(?:_flesh_creature|_ragdoll)?|bear|cat_mummy(?:_flesh)?|catfish|crocodile|"
    r"demon_natla|doppelganger|gorilla|kid|kold|larson(?:_dead)?|lion|"
    r"mummy_centaur(?:_boss)?|pz_pu_cagedmummy|natla|panther|pierre|princess_natla|qualopec(?:_small)?|"
    r"raptor|rat|sherpa|tihocan|torso_boss|trex|winston|wolf(?:_black)?)\.drm"
)


def neutralize_skin(source, target):
    with Image.open(source) as image:
        red, green, blue, alpha = image.convert("RGBA").split()
        # Select warm midtones with a soft mask. Keep deep shadows, eye whites,
        # hair, alpha, and the lip hue outside the orange range.
        warmth = ImageChops.subtract(red, green).point(lambda x: min(255, max(0, (x - 10) * 10)))
        yellow = ImageChops.subtract(green, blue).point(lambda x: min(255, max(0, (x - 8) * 10)))
        midtones = green.point(lambda x: min(255, max(0, (x - 47) * 7)))
        mask = ImageChops.multiply(ImageChops.multiply(warmth, yellow), midtones)
        channels = [
            ImageMath.lambda_eval(lambda p: (
                p["channel"] + ((p["other"] - p["channel"]) * p["mask"] * strength) / 25500
            ), channel=channel, other=other, mask=mask).convert("L")
            for channel, other, strength in ((red, green, 22), (green, red, 8), (blue, red, 13))
        ]
        Image.merge("RGBA", (*channels, alpha)).save(target)


def main(args):
    source_manifest = args.base / "manifest.json"
    report = json.loads(source_manifest.read_bytes())
    names = json.loads((args.base / "bigfile-names.json").read_bytes())
    def name(row):
        return names.get(row["entry"].split("-")[1], "").rsplit(chr(92), 1)[-1]

    selected = {row["image"] for row in report["references"] if CHARACTER.fullmatch(name(row))}
    corrections = set(json.loads(args.skin_atlases.read_bytes())) if args.skin_atlases else set()
    if not selected or corrections - selected:
        raise ValueError("Character image selection is empty or the skin list is invalid")
    for folder in ("inputs", "upscaled", "encoded"):
        (args.work / folder).mkdir(parents=True, exist_ok=True)
    manifest = args.work / "manifest.json"
    if not manifest.exists():
        manifest.hardlink_to(source_manifest)
    elif manifest.read_bytes() != source_manifest.read_bytes():
        raise ValueError("Texture manifest changed during this run")
    for image in selected:
        png = args.work / "inputs" / f"{image}.png"
        if not png.exists():
            png.hardlink_to(args.base / "inputs" / png.name)
    print(f"Starting high-fidelity-4x for {len(selected)} distinct character-package images", flush=True)
    upscale(args.work, args.upscayl, args.tile, 32, "high-fidelity-4x", selected)
    if args.upscale_only:
        return

    recipe = args.work / "encoding-inputs.json"
    expected_recipe = json.dumps(dict(model="high-fidelity-4x", images=sorted(selected),
                                      warm_skin_atlases=sorted(corrections)), indent=2) + "\n"
    if recipe.exists() and recipe.read_text(encoding="utf-8") != expected_recipe:
        raise ValueError("Use a fresh cache for a different texture selection or color correction")
    recipe.write_text(expected_recipe, encoding="utf-8")
    corrected = args.work / "corrected"
    corrected.mkdir(exist_ok=True)
    for image in corrections:
        png = f"{image}.png"
        neutralize_skin(args.work / "upscaled" / png, corrected / png)
    entries, volumes = read_bigfile(args.source)
    with ExitStack() as stack:
        files = {i: stack.enter_context(path.open("rb")) for i, path in volumes.items()}
        headers = texture_headers(entries, files, args.work)
    jobs = [(digest, value) for digest, value in headers.items() if value[1]["image"] in selected]
    with ThreadPoolExecutor(max_workers=args.workers) as pool:
        for i, _ in enumerate(pool.map(lambda job: encode_texture(job, args.work, args.texconv, corrected),
                                       jobs, buffersize=args.workers * 2), 1):
            if i % 50 == 0:
                print(f"Encoded {i}/{len(jobs)} high-fidelity texture payloads", flush=True)
    for digest, (_, row) in headers.items():
        if row["image"] not in selected:
            target = args.work / "encoded" / digest
            if not target.exists():
                target.hardlink_to(args.base / "encoded" / digest)
    references = [row for row in report["references"] if row["image"] in selected]
    result = dict(model="high-fidelity-4x", image_count=len(selected), texture_payloads=len(jobs),
                  texture_references=len(references), by_package=Counter(map(name, references)),
                  color_corrected_images=sorted(corrections))
    (args.work / "character-report.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "base", "work", "upscayl", "texconv"):
        parser.add_argument(name, type=Path)
    parser.add_argument("--skin-atlases", type=Path)
    parser.add_argument("--tile", type=int, default=512)
    parser.add_argument("--workers", type=int, default=4)
    parser.add_argument("--upscale-only", action="store_true")
    main(parser.parse_args())
