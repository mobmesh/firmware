#!/usr/bin/env python3
"""Build the MobMesh tether: upstream kiss_modem plus tether/files and tether/patches.

The same steps run locally and in .github/workflows/build-tether.yml:
  1. check out the pinned upstream tag
  2. copy shared pieces read from mods/ (targets.yaml `shared`), applying only the listed shim hunks
  3. copy tether/files/ and apply tether/patches/ in filename order
  4. write platformio.local.ini with one <board>_tether env per target
  5. pio run, then collect <board>_tether_mobmesh.* into the output folder
"""
import argparse
import glob
import hashlib
import os
import shutil
import subprocess
import sys
import time
import urllib.request
import zipfile

import yaml

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(HERE)


def run(cmd, cwd=None, check=True):
    print("+", " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=cwd, check=check)


def load_targets():
    with open(os.path.join(HERE, "targets.yaml")) as f:
        return yaml.safe_load(f)


def fetch_framework(cfg, work):
    """The pinned ESP32 framework (BLE modem sleep build), downloaded once, checked against its SHA-256 and unpacked."""
    fw = cfg.get("esp32_framework")
    if not fw:
        return None
    cache = os.path.join(work, "framework")
    os.makedirs(cache, exist_ok=True)
    zpath = os.path.join(cache, os.path.basename(fw["url"]))
    if not os.path.exists(zpath):
        # TETHER_ESP32_FRAMEWORK_ZIP: a local copy of the same zip (checked against the same hash).
        src = os.environ.get("TETHER_ESP32_FRAMEWORK_ZIP")
        if src:
            shutil.copyfile(src, zpath + ".part")
        else:
            print(f"+ download {fw['url']}", flush=True)
            urllib.request.urlretrieve(fw["url"], zpath + ".part")
        os.replace(zpath + ".part", zpath)
    h = hashlib.sha256()
    with open(zpath, "rb") as f:
        for block in iter(lambda: f.read(1 << 20), b""):
            h.update(block)
    if h.hexdigest() != fw["sha256"]:
        sys.exit(f"framework {zpath}: sha256 {h.hexdigest()} does not match targets.yaml {fw['sha256']}")
    stage = os.path.join(cache, h.hexdigest()[:12])
    if not os.path.isdir(stage):
        print(f"+ unpack {os.path.basename(zpath)}", flush=True)
        with zipfile.ZipFile(zpath) as z:
            z.extractall(stage + ".part")
        os.replace(stage + ".part", stage)
    dirs = [d for d in glob.glob(os.path.join(stage, "*")) if os.path.isfile(os.path.join(d, "package.json"))]
    if len(dirs) != 1:
        sys.exit(f"framework {zpath}: expected one top folder with package.json")
    return dirs[0]


def isolated_core(work):
    """A PlatformIO home that shares the user's platforms and tools but not their ESP32 framework, so a file:// framework
    package never replaces the global one. CI starts from a fresh home and needs none."""
    home = os.environ.get("PLATFORMIO_CORE_DIR", os.path.expanduser("~/.platformio"))
    core = os.path.join(work, "pio-core")
    pk = os.path.join(core, "packages")
    os.makedirs(pk, exist_ok=True)
    if not os.path.exists(os.path.join(core, "platforms")):
        os.symlink(os.path.join(home, "platforms"), os.path.join(core, "platforms"))
    for name in os.listdir(os.path.join(home, "packages")):
        if name.startswith("framework-arduinoespressif32") or os.path.exists(os.path.join(pk, name)):
            continue
        os.symlink(os.path.join(home, "packages", name), os.path.join(pk, name))
    return core


def checkout(cfg, work, reference):
    up = os.path.join(work, "upstream")
    ref = cfg["upstream_ref"]
    if not os.path.isdir(os.path.join(up, ".git")):
        clone = ["git", "clone", "--no-checkout"]
        if reference and os.path.isdir(reference):
            clone += ["--reference-if-able", reference]
        run(clone + [cfg["upstream_repo"], up])
    if subprocess.run(["git", "rev-parse", "-q", "--verify", f"refs/tags/{ref}"], cwd=up,
                      capture_output=True).returncode != 0:
        run(["git", "fetch", "--tags", "origin"], cwd=up)
    run(["git", "checkout", "-q", "--force", "--detach", ref], cwd=up)
    run(["git", "clean", "-q", "-fdx", "-e", ".pio"], cwd=up)
    return up


def copy_tree(src, dst):
    for root, _dirs, files in os.walk(src):
        rel = os.path.relpath(root, src)
        os.makedirs(os.path.join(dst, rel), exist_ok=True)
        for name in files:
            shutil.copy2(os.path.join(root, name), os.path.join(dst, rel, name))


def apply_shared(cfg, up):
    shared = cfg.get("shared") or {}
    mods = shared.get("mods") or []
    if not mods:
        return
    gen = os.path.join(REPO, "scripts", "generate-board-config.py")
    run([sys.executable, gen, "copy-src", "--upstream", up, "--mods", ",".join(mods)])
    shim_patch = os.path.join(REPO, "mods", "shim", "patches", "0001_mod-hook-points.patch")
    run(["git", "apply"] + [f"--include={g}" for g in shared.get("shim_patch_include", [])] + [shim_patch], cwd=up)
    run([sys.executable, gen, "compose-mods", "--upstream", up, "--mods", ",".join(mods)])


def apply_tether(up):
    copy_tree(os.path.join(HERE, "files"), up)
    for patch in sorted(glob.glob(os.path.join(HERE, "patches", "*.patch"))):
        run(["git", "apply", patch], cwd=up)


def env_name(t):
    return f"{t['board']}_tether"


def write_envs(cfg, up, extra_flags, framework=None):
    lines = ["; Generated by tether/build.py; not part of upstream."]
    shared = cfg.get("shared") or {}
    sha = subprocess.run(["git", "rev-parse", "--short=7", "HEAD"], cwd=REPO, capture_output=True, text=True).stdout.strip() or "local"
    stamp = [f"-D TETHER_VERSION=\\\"{cfg['version']}\\\"", f"-D OTA_MOD_BUILD_DATE=\\\"{time.strftime('%Y-%m-%d')}\\\"",
             f"-D OTA_MOD_SHORT_SHA=\\\"{sha}\\\"", f"-D MOBMESH_BUILD_EPOCH={int(time.time())}"]
    common = list(cfg.get("build_flags", [])) + list(shared.get("build_flags", [])) + stamp + extra_flags
    shared_src = [f"  {f}" for f in shared.get("build_src_filter", [])]
    for t in cfg["targets"]:
        flags = common + list(t.get("build_flags", []))
        if t.get("base_section"):
            # Board section directly: upstream's kiss env for this board is broken.
            base = t["base_section"]
            src = ["  +<../examples/kiss_modem/KissModem.cpp>", "  +<../examples/tether/>"]
        else:
            base = f"env:{t['base_env']}"
            src = ["  -<../examples/kiss_modem/main.cpp>", "  +<../examples/tether/>"]
        lines += [
            "",
            f"[env:{env_name(t)}]",
            f"extends = {base}",
            # Ours first: a base env ending in "-U NAME" swallows the next flag as the name.
            "build_flags =",
        ] + [f"  {fl}" for fl in flags] + ["  ${" + base + ".build_flags}",
            "build_src_filter = ${" + base + ".build_src_filter}"] + src + shared_src
        # ESP32 targets take the pinned framework; TETHER_PLATFORM_PACKAGES overrides it for local trials.
        if os.environ.get("TETHER_PLATFORM_PACKAGES"):
            lines.append("platform_packages = " + os.environ["TETHER_PLATFORM_PACKAGES"])
        elif framework and t.get("esp32_framework"):
            lines.append(f"platform_packages = framework-arduinoespressif32 @ file://{framework}")
    with open(os.path.join(up, "platformio.local.ini"), "w") as f:
        f.write("\n".join(lines) + "\n")


def collect(cfg, up, out, boards):
    os.makedirs(out, exist_ok=True)
    for t in cfg["targets"]:
        if boards and t["board"] not in boards:
            continue
        build = os.path.join(up, ".pio", "build", env_name(t))
        stem = f"{t['board']}_tether_mobmesh"
        for src_name, ext in (("firmware.bin", ".bin"), ("firmware.zip", ".zip"), ("firmware.uf2", ".uf2"),
                              ("firmware.hex", ".hex")):
            src = os.path.join(build, src_name)
            if os.path.exists(src):
                shutil.copy2(src, os.path.join(out, stem + ext))
                print(f"  {stem}{ext}")


def pio_bin():
    if os.environ.get("PIO"):
        return os.environ["PIO"]
    bench = os.path.expanduser("~/git/mobmesh/bench/tools/.venv/bin/pio")
    return bench if os.path.exists(bench) else "pio"


def host_tests():
    tests = os.path.join(HERE, "tests")
    core = os.path.join(HERE, "files", "examples", "tether", "core")
    out = os.path.join(os.environ.get("TMPDIR", "/tmp"), "tether-host-tests")
    srcs = sorted(glob.glob(os.path.join(tests, "*.cpp"))) + [
        os.path.join(core, "ReplyRouter.cpp"), os.path.join(core, "TetherProtocol.cpp"),
        os.path.join(core, "KissCore.cpp"), os.path.join(core, "RollingBuffer.cpp"), os.path.join(core, "TxQueue.cpp")]
    run(["g++", "-std=c++17", "-O1", "-Wall", "-Wextra", "-I", core, "-I", tests, "-o", out] + srcs)
    run([out])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("command", choices=["prepare", "build", "test"])
    ap.add_argument("boards", nargs="*", help="board names from targets.yaml (default: all)")
    ap.add_argument("--work", default=os.environ.get("TETHER_WORK", os.path.expanduser("~/.cache/mobmesh/tether-build")))
    ap.add_argument("--out", default=None, help="output folder (default: <work>/out)")
    ap.add_argument("--reference", default=os.path.expanduser("~/git/mobmesh/upstream-repeater-v1.17.1"),
                    help="local upstream clone to borrow objects from")
    ap.add_argument("--default-freq", type=float, default=None,
                    help="MHz used until a host sets the radio (bench builds use a test frequency)")
    args = ap.parse_args()

    if args.command == "test":
        host_tests()
        return
    cfg = load_targets()
    names = [t["board"] for t in cfg["targets"]]
    unknown = [b for b in args.boards if b not in names]
    if unknown:
        sys.exit(f"unknown board(s): {', '.join(unknown)}; known: {', '.join(names)}")
    os.makedirs(args.work, exist_ok=True)
    up = checkout(cfg, args.work, args.reference)
    apply_shared(cfg, up)
    apply_tether(up)
    extra = [f"-D TETHER_DEFAULT_FREQ={args.default_freq}"] if args.default_freq else []
    targets = [t for t in cfg["targets"] if not args.boards or t["board"] in args.boards]
    framework = fetch_framework(cfg, args.work) if any(t.get("esp32_framework") for t in targets) else None
    write_envs(cfg, up, extra, framework)
    if args.command == "prepare":
        print(f"prepared {up}")
        return
    envs = [env_name(t) for t in cfg["targets"] if not args.boards or t["board"] in args.boards]
    cmd = [pio_bin(), "run"]
    for e in envs:
        cmd += ["-e", e]
    if framework and not os.environ.get("GITHUB_ACTIONS"):
        os.environ["PLATFORMIO_CORE_DIR"] = isolated_core(args.work)
    run(cmd, cwd=up)
    collect(cfg, up, args.out or os.path.join(args.work, "out"), args.boards)


if __name__ == "__main__":
    main()
