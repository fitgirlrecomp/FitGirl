#!/usr/bin/env python3
"""Static import-gap map: which imports of a PE application a Wine build cannot resolve.

For the main executable and every DLL it pulls in from the application directory, each
imported module is resolved the way the loader would, and each imported symbol (by name or
by ordinal) is looked up in the provider's export table, following forwarders:

  1. API set names (api-ms-win-*, ext-ms-win-*) map to a host DLL through the API set
     schema in Wine's apisetschema.dll (.apiset section, namespace version 6).
  2. A DLL present in the application directory is used first (native).
  3. Otherwise a DLL in a Wine directory (--wine-dir, repeatable) is used (builtin).

All PE parsing goes through executable-inspector (cross-checked against llvm-readobj).

Static resolution only. An export that exists can still be a Wine stub that fails when
called, and code can also load modules at run time (LoadLibrary/GetProcAddress, COM). Those
need runtime tracing.
"""

import argparse
import hashlib
import json
import struct
import subprocess
import sys
from pathlib import Path

SCHEMA = "phase1.import-gap.v1"
MAX_FORWARD_DEPTH = 8


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


class Inspector:
    def __init__(self, binary):
        self.binary = binary
        self.cache = {}

    def inventory(self, path):
        key = str(path)
        if key not in self.cache:
            r = subprocess.run([self.binary, key], capture_output=True, text=True, check=False)
            if r.returncode not in (0, 3):
                raise RuntimeError(f"executable-inspector {key}: exit {r.returncode}: "
                                   f"{r.stderr.strip()}")
            self.cache[key] = json.loads(r.stdout)
        return self.cache[key]


def read_apiset_schema(inspector, dll):
    """{contract name truncated at its last '-': [host dll, ...]} from a v6 namespace."""
    inv = inspector.inventory(dll)
    sec = next((s for s in inv["sections"] if s["name"] == ".apiset"), None)
    if sec is None:
        raise RuntimeError(f"{dll}: no .apiset section")
    with open(dll, "rb") as f:
        f.seek(sec["pointer_to_raw_data"])
        data = f.read(min(sec["size_of_raw_data"], sec["virtual_size"]))
    version, _size, _flags, count, entry_off, _hash_off, _factor = struct.unpack_from("<7I",
                                                                                     data, 0)
    if version != 6:
        raise RuntimeError(f"{dll}: API set namespace version {version}, expected 6")

    def utf16(off, length):
        return data[off:off + length].decode("utf-16-le")

    schema = {}
    for i in range(count):
        _f, name_off, name_len, hashed_len, value_off, value_count = struct.unpack_from(
            "<6I", data, entry_off + 24 * i)
        key = utf16(name_off, hashed_len).lower()
        hosts = []
        for j in range(value_count):
            _vf, _imp_off, _imp_len, host_off, host_len = struct.unpack_from(
                "<5I", data, value_off + 20 * j)
            if host_len:
                hosts.append(utf16(host_off, host_len).lower())
        schema[key] = {"contract": utf16(name_off, name_len).lower(), "hosts": hosts}
    return {"version": version, "count": count, "entries": schema}


def apiset_key(name):
    base = name.lower()
    if base.endswith(".dll"):
        base = base[:-4]
    return base[:base.rfind("-")] if "-" in base else base


def is_apiset(name):
    return name.lower().startswith(("api-ms-", "ext-ms-"))


class Resolver:
    def __init__(self, inspector, app_dir, wine_dirs, schema):
        self.inspector = inspector
        self.app = {p.name.lower(): p for p in app_dir.iterdir() if p.is_file()}
        self.wine = {}
        for d in wine_dirs:
            for p in d.iterdir():
                if p.is_file():
                    self.wine.setdefault(p.name.lower(), p)  # first directory wins
        self.schema = schema

    def module(self, name):
        """(provider path or None, origin, note)."""
        lname = name.lower()
        note = None
        if is_apiset(lname):
            entry = self.schema["entries"].get(apiset_key(lname))
            if entry is None:
                return None, "missing", "API set not in schema"
            if not entry["hosts"]:
                return None, "missing", "API set has no host in schema"
            note = f"API set -> {entry['hosts'][0]}"
            lname = entry["hosts"][0]
        if lname in self.app:
            return self.app[lname], "app", note
        if lname in self.wine:
            return self.wine[lname], "wine", note
        return None, "missing", note

    def exports(self, path):
        exp = self.inspector.inventory(path)["exports"]
        if exp["status"] != "ok":
            return {}, {}
        by_name, by_ord = {}, {}
        for s in exp["symbols"]:
            by_ord[s["ordinal"]] = s
            for n in [s["name"], *s.get("aliases", [])]:
                if n:
                    by_name[n] = s
        return by_name, by_ord

    def symbol(self, module_name, name=None, ordinal=None, depth=0):
        """(status, detail). status: resolved | missing_module | missing_symbol |
        forward_loop."""
        path, origin, _ = self.module(module_name)
        if path is None:
            return "missing_module", module_name
        by_name, by_ord = self.exports(path)
        s = by_name.get(name) if name is not None else by_ord.get(ordinal)
        if s is None:
            return "missing_symbol", f"{path.name} ({origin})"
        fwd = s.get("forwarder")
        if not fwd:
            return "resolved", f"{path.name} ({origin})"
        if depth >= MAX_FORWARD_DEPTH:
            return "forward_loop", fwd
        dll, _, target = fwd.rpartition(".")
        dll = dll if dll.lower().endswith(".dll") else dll + ".dll"
        if target.startswith("#"):
            return self.symbol(dll, ordinal=int(target[1:]), depth=depth + 1)
        return self.symbol(dll, name=target, depth=depth + 1)


def analyse(resolver, inspector, main):
    queue, seen, report = [main], set(), []
    while queue:
        image = queue.pop(0)
        if image.name.lower() in seen:
            continue
        seen.add(image.name.lower())
        inv = inspector.inventory(image)
        entry = {"image": image.name, "sha256": inv["input"]["sha256"], "modules": []}
        tables = [("import", inv["imports"]), ("delay", inv["delay_imports"])]
        for kind, table in tables:
            for m in table.get("modules", []):
                path, origin, note = resolver.module(m["dll"])
                syms = []
                for s in m["symbols"]:
                    if "ordinal" in s:
                        status, detail = resolver.symbol(m["dll"], ordinal=s["ordinal"])
                        label = f"#{s['ordinal']}"
                    else:
                        status, detail = resolver.symbol(m["dll"], name=s["name"])
                        label = s["name"]
                    syms.append({"symbol": label, "status": status, "provider": detail})
                entry["modules"].append({
                    "dll": m["dll"], "kind": kind,
                    "provider": path.name if path else None, "origin": origin, "note": note,
                    "symbols": syms,
                    "missing": [x["symbol"] for x in syms if x["status"] != "resolved"]})
                if path is not None and origin == "app":
                    queue.append(path)
        report.append(entry)
    return report


def write_stub_specs(images, directory):
    """One <dll>.spec per module no provider was found for (cmake/StubDll.cmake syntax)."""
    directory.mkdir(parents=True, exist_ok=False)
    modules = {}
    for img in images:
        for m in img["modules"]:
            if m["origin"] != "missing":
                continue
            key = m["dll"].lower()
            name, symbols = modules.setdefault(key, (m["dll"], set()))
            symbols.update(m["missing"])
    for name, symbols in modules.values():
        named = sorted(x for x in symbols if not x.startswith("#"))
        ordinals = sorted(int(x[1:]) for x in symbols if x.startswith("#"))
        lines = [f"// Unresolved imports of {name} (analysis/import_gap.py)", *named,
                 *[f"@{o}" for o in ordinals]]
        (directory / f"{name}.spec").write_text("\n".join(lines) + "\n")
    return {name: len(symbols) for name, symbols in modules.values()}


def markdown(result):
    lines = [f"# Import gap: {result['main']['name']}", "",
             f"Wine: {', '.join(result['wine_dirs'])}  ",
             f"API set schema: version {result['apiset_schema']['version']}, "
             f"{result['apiset_schema']['count']} entries  ",
             f"Static only: exported does not mean implemented (Wine stubs), and run-time "
             f"loading is not visible.", ""]
    for img in result["images"]:
        total = sum(len(m["symbols"]) for m in img["modules"])
        missing = sum(len(m["missing"]) for m in img["modules"])
        lines += [f"## {img['image']}", "",
                  f"{len(img['modules'])} modules, {total} symbols, {missing} unresolved", "",
                  "| Module | Kind | Provider | Origin | Symbols | Unresolved |",
                  "| --- | --- | --- | --- | --- | --- |"]
        for m in sorted(img["modules"], key=lambda m: (-len(m["missing"]), m["dll"].lower())):
            lines.append(f"| {m['dll']} | {m['kind']} | {m['provider'] or '—'} | "
                         f"{m['origin']}{' (' + m['note'] + ')' if m['note'] else ''} | "
                         f"{len(m['symbols'])} | {len(m['missing'])} |")
        gaps = [m for m in img["modules"] if m["missing"]]
        if gaps:
            lines += ["", "Unresolved symbols:", ""]
            for m in gaps:
                lines.append(f"- **{m['dll']}**: {', '.join(m['missing'])}")
        lines.append("")
    return "\n".join(lines)


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--inspector", required=True)
    ap.add_argument("--wine-dir", action="append", required=True, type=Path,
                    help="directory of Wine PE DLLs (x86_64-windows); repeatable, first wins")
    ap.add_argument("--apiset", type=Path,
                    help="apisetschema.dll (default: first --wine-dir/apisetschema.dll)")
    ap.add_argument("--out", required=True, type=Path, help="output directory (must not exist)")
    ap.add_argument("--stub-specs", type=Path,
                    help="also write one stub spec per missing module into this new directory")
    ap.add_argument("main", type=Path, help="main executable; its directory is the app dir")
    args = ap.parse_args()

    args.out.mkdir(parents=True, exist_ok=False)
    inspector = Inspector(args.inspector)
    apiset = args.apiset or args.wine_dir[0] / "apisetschema.dll"
    schema = read_apiset_schema(inspector, apiset)
    resolver = Resolver(inspector, args.main.parent, args.wine_dir, schema)
    images = analyse(resolver, inspector, args.main)
    result = {
        "schema": SCHEMA,
        "main": {"name": args.main.name, "sha256": sha256(args.main)},
        "app_dir": str(args.main.parent),
        "wine_dirs": [str(d) for d in args.wine_dir],
        "apiset_schema": {"file": str(apiset), "sha256": sha256(apiset),
                          "version": schema["version"], "count": schema["count"]},
        "images": images,
    }
    (args.out / "import-gap.json").write_text(json.dumps(result, indent=1) + "\n")
    (args.out / "import-gap.md").write_text(markdown(result))
    for img in images:
        missing = sum(len(m["missing"]) for m in img["modules"])
        print(f"{img['image']}: {len(img['modules'])} modules, {missing} unresolved")
    if args.stub_specs:
        for name, count in write_stub_specs(images, args.stub_specs).items():
            print(f"stub spec {name}: {count} exports")
    return 0


if __name__ == "__main__":
    sys.exit(main())
