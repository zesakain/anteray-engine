#!/usr/bin/env python3
"""
tools/setup_benchmark_scenes.py

One-step benchmark setup for ANTERAY ENGINE:
1. Downloads required glTF/GLB benchmark assets into <root>/test-assets/.
2. Runs `generate_benchmark_scenes` to synthesize ready-to-open `.hikari` scenes
   in <root>/assets/benchmark-scenes/.

Usage:
  python3 tools/setup_benchmark_scenes.py [--root <dir>] [--scene <all|sponza|damaged_helmet|flight_helmet|bistro|material_lab>] [--generator <path>]
"""

import argparse
import os
import shutil
import subprocess
import sys

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
if SCRIPT_DIR not in sys.path:
    sys.path.insert(0, SCRIPT_DIR)

import download_benchmark_assets as dl  # noqa: E402


VALID_SCENES = ("all", "sponza", "damaged_helmet", "flight_helmet", "bistro", "material_lab")


def find_generator(root_dir: str, explicit_path: str | None) -> str | None:
    if explicit_path and os.path.isfile(explicit_path):
        return explicit_path

    exe_name = "generate_benchmark_scenes.exe" if os.name == "nt" else "generate_benchmark_scenes"
    candidates = [
        os.path.join(root_dir, exe_name),
        os.path.join(root_dir, "bin", exe_name),
        os.path.join(os.path.dirname(SCRIPT_DIR), exe_name),
        os.path.join(root_dir, "build", "editor", "bin", exe_name),
        os.path.join(root_dir, "build", "release", "bin", exe_name),
        os.path.join(root_dir, "build", "debug", "bin", exe_name),
        os.path.join(root_dir, "build", "profile", "bin", exe_name),
    ]
    for cand in candidates:
        if os.path.isfile(cand):
            return cand
    return shutil.which(exe_name)


def download_for_scene(root_dir: str, scene: str) -> bool:
    test_assets = os.path.join(root_dir, "test-assets")
    bench_dir = os.path.join(test_assets, "benchmark")
    want = lambda s: scene == "all" or scene == s

    if want("damaged_helmet"):
        os.makedirs(test_assets, exist_ok=True)
        dest = os.path.join(test_assets, "DamagedHelmet.glb")
        if not os.path.isfile(dest) or os.path.getsize(dest) == 0:
            print("Downloading DamagedHelmet.glb...")
            if not dl.download_file(dl.DAMAGED_HELMET_URL, dest):
                print("[ERROR] Failed to download DamagedHelmet.glb", file=sys.stderr)
                return False

    if want("sponza"):
        sponza_dir = os.path.join(bench_dir, "sponza")
        os.makedirs(sponza_dir, exist_ok=True)
        print(f"Downloading Sponza ({len(dl.SPONZA_FILES)} files)...")
        for idx, fname in enumerate(dl.SPONZA_FILES, 1):
            dest = os.path.join(sponza_dir, fname)
            if not os.path.isfile(dest) or os.path.getsize(dest) == 0:
                print(f"  [{idx}/{len(dl.SPONZA_FILES)}] {fname}")
                if not dl.download_file(dl.SPONZA_BASE_URL + fname, dest):
                    print(f"[ERROR] Failed to download {fname}", file=sys.stderr)
                    return False

    if want("flight_helmet"):
        fh_dir = os.path.join(bench_dir, "flight_helmet")
        os.makedirs(fh_dir, exist_ok=True)
        print(f"Downloading FlightHelmet ({len(dl.FLIGHT_HELMET_FILES)} files)...")
        for idx, fname in enumerate(dl.FLIGHT_HELMET_FILES, 1):
            dest = os.path.join(fh_dir, fname)
            if not os.path.isfile(dest) or os.path.getsize(dest) == 0:
                print(f"  [{idx}/{len(dl.FLIGHT_HELMET_FILES)}] {fname}")
                if not dl.download_file(dl.FLIGHT_HELMET_BASE_URL + fname, dest):
                    print(f"[ERROR] Failed to download {fname}", file=sys.stderr)
                    return False

    if want("bistro"):
        bistro_dir = os.path.join(bench_dir, "bistro")
        os.makedirs(bistro_dir, exist_ok=True)
        print(f"Downloading Amazon Lumberyard Bistro ({len(dl.BISTRO_FILES)} files)...")
        for idx, (src_name, dest_name) in enumerate(dl.BISTRO_FILES, 1):
            dest = os.path.join(bistro_dir, dest_name)
            if not os.path.isfile(dest) or os.path.getsize(dest) == 0:
                print(f"  [{idx}/{len(dl.BISTRO_FILES)}] {dest_name}")
                if not dl.download_file(dl.BISTRO_BASE_URL + src_name, dest):
                    print(f"[ERROR] Failed to download {dest_name}", file=sys.stderr)
                    return False

    return True


def main() -> int:
    parser = argparse.ArgumentParser(description="Download and generate ANTERAY benchmark scenes.")
    parser.add_argument(
        "--root",
        default=os.path.dirname(SCRIPT_DIR),
        help="Target ANTERAY root directory containing assets/ (defaults to repo/package root).",
    )
    parser.add_argument(
        "--scene",
        choices=VALID_SCENES,
        default="all",
        help="Benchmark scene to download and generate (default: all).",
    )
    parser.add_argument(
        "--generator",
        default=None,
        help="Optional explicit path to generate_benchmark_scenes executable.",
    )
    parser.add_argument(
        "--skip-download",
        action="store_true",
        help="Skip downloading glTF/GLB assets and only run scene generation.",
    )
    args = parser.parse_args()

    root_dir = os.path.abspath(args.root)
    if not args.skip_download:
        if not download_for_scene(root_dir, args.scene):
            return 1

    gen_exe = find_generator(root_dir, args.generator)
    if not gen_exe:
        print(
            "[ERROR] Could not locate 'generate_benchmark_scenes' executable. "
            "Build the project first or pass --generator <path>.",
            file=sys.stderr,
        )
        return 1

    cmd = [gen_exe, "--root", root_dir, "--scene", args.scene]
    print(f"Running: {' '.join(cmd)}")
    proc = subprocess.run(cmd, cwd=root_dir)
    return proc.returncode


if __name__ == "__main__":
    sys.exit(main())
