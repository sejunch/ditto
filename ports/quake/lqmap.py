#!/usr/bin/env python3
"""lqmap: compiles one LibreQuake map the way lq1/maps/compile_maps.py
does (its per-map qbsp, vis and light flags), so that data.sh can run many
at once; compile_maps.py itself does them one after another.

    python3 lqmap.py LQ1_MAPS_DIR MAP_FILE LOG_DIR

Writes the .bsp (and .lit) next to the .map; data.sh moves them.

SPDX-License-Identifier: MIT
"""
import importlib.util
import os
import subprocess
import sys


def main():
    maps_dir, mapfile, logdir = sys.argv[1:4]
    os.chdir(maps_dir)
    spec = importlib.util.spec_from_file_location("compile_maps", "compile_maps.py")
    cm = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(cm)
    bsp_flags, vis_flags, light_flags = cm.get_compile_flags(mapfile)
    where = os.path.dirname(mapfile)
    name = os.path.splitext(os.path.basename(mapfile))[0]
    with open(os.path.join(logdir, name + ".log"), "w") as log:
        def run(cmd):
            log.write("$ " + " ".join(cmd) + "\n")
            log.flush()
            return subprocess.run(cmd, cwd=where, stdout=log, stderr=subprocess.STDOUT).returncode
        if run(["qbsp"] + bsp_flags.split() + [name + ".map"]) != 0:
            sys.exit("lqmap: qbsp failed on " + name)
        # A map that leaks has no portal file and vis gives up on it; it is
        # still playable, only drawn without visibility data (slower).
        if "LQ_SKIP" not in vis_flags and run(["vis"] + vis_flags.split() + [name + ".bsp"]) != 0:
            print("  MAP      %s: vis failed (the map leaks?), going on without it" % name)
        if "LQ_SKIP" not in light_flags and run(["light"] + light_flags.split() + [name + ".bsp"]) != 0:
            sys.exit("lqmap: light failed on " + name)
    print("  MAP      " + name)


if __name__ == "__main__":
    main()
