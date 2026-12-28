#!/usr/bin/env python3
"""kit/licenses.py <out> [target]: the licenses of what the kit's window is built from, in one file to ship beside it.
Pocket Native's third_party.py, for this window."""
import json, os, pathlib, subprocess, sys

root = pathlib.Path(__file__).resolve().parent
data = json.loads(subprocess.run(["cargo", "metadata", "--format-version", "1", "--locked", "--filter-platform", (sys.argv + ["x86_64-unknown-linux-gnu"])[2]]
                                 + (["--offline"] if os.environ.get("OFFLINE") else []), check=True, stdout=subprocess.PIPE, cwd=root).stdout)
packages = {package["id"]: package for package in data["packages"]}
nodes = {node["id"]: node for node in data["resolve"]["nodes"]}
# what ends up in the program: normal dependencies, all the way down
built, waiting = set(), list(data["workspace_members"])
while waiting:
    for dependency in nodes[waiting.pop()]["deps"]:
        if any(kind["kind"] is None for kind in dependency["dep_kinds"]) and dependency["pkg"] not in built:
            built.add(dependency["pkg"]); waiting.append(dependency["pkg"])
out = ["MK8 Redux is under the licenses in LICENSE. These are the licenses of what the kit's window is built from.\n",
       "== Pocket Native (MIT) ==\nhttps://github.com/whovian64/pocket-native\n\n" + (root / "../driver/licenses/pocket-native-MIT.txt").read_text(),
       "== The AppImage's opening program (MIT) ==\nhttps://github.com/AppImage/type2-runtime\n"]
if len(sys.argv) > 2: out.pop()
for package in sorted((packages[id] for id in built), key=lambda package: (package["name"], package["version"])):
    folder = pathlib.Path(package["manifest_path"]).parent
    texts = "\n\n".join(path.read_text(encoding="utf-8", errors="replace").strip() for path in sorted(folder.iterdir())
                        if path.is_file() and path.name.lower().startswith(("license", "licence", "copying", "notice", "copyright")))
    texts = texts or f"No license file in the package, its license is {package.get('license')}"
    out.append(f"== {package['name']} {package['version']} ({package.get('license') or 'see below'}) ==\n{package.get('repository') or ''}\n\n{texts}\n")
fonts = next(pathlib.Path(package["manifest_path"]).parent / "fonts" for package in packages.values() if package["name"] == "epaint_default_fonts")
for text in sorted(fonts.glob("*.txt")): out.append(f"== Font license {text.name} ==\n\n{text.read_text(encoding='utf-8')}\n")
pathlib.Path(sys.argv[1]).write_text("\n".join(out), encoding="utf-8")
print(len(built), "packages")
