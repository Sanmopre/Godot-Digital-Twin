#!/usr/bin/env python
"""
Links ../godot_digital_twin/addons/cesium_godot into this project as
addons/cesium_godot, so the test project always uses the freshly built
extension (scons writes the binaries into godot_digital_twin/addons/cesium_godot/lib).

Windows: creates a directory junction (no admin rights needed).
Linux/macOS: creates a symlink.
"""
import os
import subprocess
import sys

here = os.path.dirname(os.path.abspath(__file__))
target = os.path.normpath(os.path.join(here, "..", "godot_digital_twin", "addons", "cesium_godot"))
link = os.path.join(here, "addons", "cesium_godot")

os.makedirs(os.path.dirname(link), exist_ok=True)
if os.path.lexists(link):
    print(f"Already linked: {link}")
    sys.exit(0)

if os.name == "nt":
    subprocess.check_call(["cmd", "/c", "mklink", "/J", link, target])
else:
    os.symlink(target, link, target_is_directory=True)
print(f"Linked {link} -> {target}")
