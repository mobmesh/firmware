# PlatformIO pre-script: MobMesh's own sources build at -Os in place of the nRF52 framework's -Ofast; upstream's keep the framework flags.
import os

Import("env")  # noqa: F821

# Upstream-root paths from custom_mobmesh_sources; a trailing "/" names a whole folder.
PROJECT = os.path.normpath(env.subst("$PROJECT_DIR"))  # noqa: F821
LISTED = env.GetProjectOption("custom_mobmesh_sources", "").split()  # noqa: F821
FILES = {os.path.normpath(p) for p in LISTED if not p.endswith("/")}
INLINE = "max-inline-insns-single="
FOLDERS = tuple(os.path.normpath(p) + os.sep for p in LISTED if p.endswith("/"))

for path in sorted(FILES) + list(FOLDERS):
    if not os.path.exists(os.path.join(PROJECT, path)):
        raise SystemExit(f"pio_mobmesh_os: {path} is listed in custom_mobmesh_sources but missing from {PROJECT}")


def size_flags(flags):
    """-Ofast becomes -Os and the framework's inline limit goes; "--param" and its value arrive as two items."""
    out = []
    i = 0
    while i < len(flags):
        text = str(flags[i])
        if text == "--param" and i + 1 < len(flags) and str(flags[i + 1]).startswith(INLINE):
            i += 2
            continue
        if not text.startswith("--param=" + INLINE):
            out.append("-Os" if text == "-Ofast" else flags[i])
        i += 1
    return out


def mobmesh_source(node):
    rel = os.path.relpath(os.path.normpath(node.srcnode().get_abspath()), PROJECT)
    return rel in FILES or rel.startswith(FOLDERS)


def middleware(benv, node):
    if not hasattr(node, "srcnode") or not mobmesh_source(node):
        return node
    return benv.Object(node, CCFLAGS=size_flags(benv["CCFLAGS"]))


env.AddBuildMiddleware(middleware)  # noqa: F821
