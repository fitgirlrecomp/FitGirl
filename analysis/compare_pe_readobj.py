#!/usr/bin/env python3
"""Cross-check executable-inspector inventories against llvm-readobj.

For each IMAGE, runs `executable-inspector --relocations IMAGE` and
`llvm-readobj --file-headers --sections --coff-imports --coff-exports --coff-basereloc
--coff-tls-directory IMAGE`, then compares headers, data directories, sections, imports,
delay imports, exports, base relocations and the TLS directory field by field.

llvm-readobj is the independent reference: the two programs share no code. Exit status 0
when every image agrees, 1 on any mismatch or tool failure, 2 on usage errors.
"""

import argparse
import json
import re
import subprocess
import sys
from pathlib import Path

READOBJ_FLAGS = ["--file-headers", "--sections", "--coff-imports", "--coff-exports",
                 "--coff-basereloc", "--coff-tls-directory"]

# llvm-readobj DataDirectory key prefixes, in data directory index order.
DIRECTORY_KEYS = ["ExportTable", "ImportTable", "ResourceTable", "ExceptionTable",
                  "CertificateTable", "BaseRelocationTable", "Debug", "Architecture",
                  "GlobalPtr", "TLSTable", "LoadConfigTable", "BoundImport", "IAT",
                  "DelayImportDescriptor", "CLRRuntimeHeader", "Reserved"]

RELOC_NAMES = {0: "ABSOLUTE", 1: "HIGH", 2: "LOW", 3: "HIGHLOW", 4: "HIGHADJ", 10: "DIR64"}

FLAGS_RE = re.compile(r"^(\w+) \[ \((0x[0-9A-Fa-f]+)\)$")
PAREN_HEX_RE = re.compile(r"\((0x[0-9A-Fa-f]+)\)$")


class Node:
    def __init__(self, name):
        self.name = name
        self.kv = []        # (key, value) in order; keys may repeat (Symbol)
        self.children = []

    def get(self, key):
        for k, v in self.kv:
            if k == key:
                return v
        return None

    def all(self, key):
        return [v for k, v in self.kv if k == key]

    def blocks(self, name):
        return [c for c in self.children if c.name == name]


def parse_readobj(text):
    root = Node("root")
    stack = [root]
    skip = 0
    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        if skip:
            if line == "]":
                skip -= 1
            continue
        m = FLAGS_RE.match(line)
        if m:
            stack[-1].kv.append((m.group(1), m.group(2)))
            skip = 1
            continue
        if line.endswith("{") or line.endswith("["):
            node = Node(line[:-1].strip())
            stack[-1].children.append(node)
            stack.append(node)
            continue
        if line in ("}", "]"):
            stack.pop()
            continue
        key, _, value = line.partition(":")
        stack[-1].kv.append((key.strip(), value.strip()))
    return root


def num(value):
    """Integer from '0x1F', '42', 'IMAGE_X (0x3)' or '2026-... (0x6B08C214)'."""
    if value is None:
        return None
    m = PAREN_HEX_RE.search(value)
    if m:
        return int(m.group(1), 16)
    return int(value, 0)


class Checker:
    def __init__(self, image):
        self.image = image
        self.compared = 0
        self.mismatches = []

    def eq(self, where, ours, theirs):
        self.compared += 1
        if ours != theirs:
            self.mismatches.append(f"{where}: inspector={ours!r} llvm-readobj={theirs!r}")


def find_block(root, name):
    for c in root.children:
        if c.name == name:
            return c
        found = find_block(c, name)
        if found is not None:
            return found
    return None


def check_headers(c, inv, root):
    fh = find_block(root, "ImageFileHeader")
    oh = find_block(root, "ImageOptionalHeader")
    if fh is None or oh is None:
        c.mismatches.append("llvm-readobj printed no file/optional header")
        return
    f = inv["headers"]["file"]
    for ours, key in [("machine", "Machine"), ("number_of_sections", "SectionCount"),
                      ("time_date_stamp", "TimeDateStamp"),
                      ("pointer_to_symbol_table", "PointerToSymbolTable"),
                      ("number_of_symbols", "SymbolCount"),
                      ("size_of_optional_header", "OptionalHeaderSize"),
                      ("characteristics", "Characteristics")]:
        c.eq(f"file.{ours}", f[ours], num(fh.get(key)))
    o = inv["headers"]["optional"]
    for ours, key in [("magic", "Magic"), ("major_linker_version", "MajorLinkerVersion"),
                      ("minor_linker_version", "MinorLinkerVersion"),
                      ("size_of_code", "SizeOfCode"),
                      ("size_of_initialized_data", "SizeOfInitializedData"),
                      ("size_of_uninitialized_data", "SizeOfUninitializedData"),
                      ("address_of_entry_point", "AddressOfEntryPoint"),
                      ("base_of_code", "BaseOfCode"), ("image_base", "ImageBase"),
                      ("section_alignment", "SectionAlignment"),
                      ("file_alignment", "FileAlignment"),
                      ("major_os_version", "MajorOperatingSystemVersion"),
                      ("minor_os_version", "MinorOperatingSystemVersion"),
                      ("major_image_version", "MajorImageVersion"),
                      ("minor_image_version", "MinorImageVersion"),
                      ("major_subsystem_version", "MajorSubsystemVersion"),
                      ("minor_subsystem_version", "MinorSubsystemVersion"),
                      ("size_of_image", "SizeOfImage"), ("size_of_headers", "SizeOfHeaders"),
                      ("checksum", "CheckSum"), ("subsystem", "Subsystem"),
                      ("dll_characteristics", "Characteristics"),
                      ("size_of_stack_reserve", "SizeOfStackReserve"),
                      ("size_of_stack_commit", "SizeOfStackCommit"),
                      ("size_of_heap_reserve", "SizeOfHeapReserve"),
                      ("size_of_heap_commit", "SizeOfHeapCommit"),
                      ("number_of_rva_and_sizes", "NumberOfRvaAndSize")]:
        c.eq(f"optional.{ours}", o[ours], num(oh.get(key)))
    dd = find_block(oh, "DataDirectory")
    if dd is None:
        c.mismatches.append("llvm-readobj printed no DataDirectory block")
        return
    for entry in o["data_directories"]:
        prefix = DIRECTORY_KEYS[entry["index"]]
        rva, size = dd.get(prefix + "RVA"), dd.get(prefix + "Size")
        if rva is None and entry["index"] >= o["number_of_rva_and_sizes"]:
            continue  # not present in the image; inspector reports zeros
        c.eq(f"directory[{entry['name']}].rva", entry["rva"], num(rva))
        c.eq(f"directory[{entry['name']}].size", entry["size"], num(size))


def check_sections(c, inv, root):
    container = find_block(root, "Sections")
    theirs = container.blocks("Section") if container else []
    ours = inv["sections"]
    c.eq("sections.count", len(ours), len(theirs))
    for s, t in zip(ours, theirs):
        where = f"section[{s['number']}]"
        c.eq(f"{where}.number", s["number"], num(t.get("Number")))
        c.eq(f"{where}.name", s["name"], t.get("Name").split(" (")[0])
        for ours_key, key in [("virtual_size", "VirtualSize"),
                              ("virtual_address", "VirtualAddress"),
                              ("size_of_raw_data", "RawDataSize"),
                              ("pointer_to_raw_data", "PointerToRawData"),
                              ("characteristics", "Characteristics")]:
            c.eq(f"{where}.{ours_key}", s[ours_key], num(t.get(key)))


def symbol_view(value):
    """llvm-readobj 'Symbol: name (N)': N is the hint for a named import, the ordinal
    when the name is empty."""
    m = re.match(r"^(.*?)\s*\((\d+)\)$", value)
    name, n = (m.group(1), int(m.group(2))) if m else (value, None)
    return {"ordinal": n} if name == "" else {"name": name, "hint": n}


def ours_symbol_view(s):
    return {"ordinal": s["ordinal"]} if "ordinal" in s else {"name": s["name"],
                                                              "hint": s["hint"]}


def table_ok(c, inv, key):
    status = inv[key]["status"]
    if status == "invalid":
        c.mismatches.append(f"{key}: inspector reports invalid table: {inv[key].get('error')}")
        return False
    return True


def check_imports(c, inv, root):
    theirs = root.blocks("Import")
    if not table_ok(c, inv, "imports"):
        return
    ours = inv["imports"].get("modules", [])
    c.eq("imports.module_count", len(ours), len(theirs))
    for m, t in zip(ours, theirs):
        where = f"imports[{m['dll']}]"
        c.eq(f"{where}.dll", m["dll"], t.get("Name"))
        c.eq(f"{where}.lookup_table_rva", m["lookup_table_rva"],
             num(t.get("ImportLookupTableRVA")))
        c.eq(f"{where}.address_table_rva", m["address_table_rva"],
             num(t.get("ImportAddressTableRVA")))
        c.eq(f"{where}.symbols", [ours_symbol_view(s) for s in m["symbols"]],
             [symbol_view(v) for v in t.all("Symbol")])


def check_delay_imports(c, inv, root):
    theirs = root.blocks("DelayImport")
    if not table_ok(c, inv, "delay_imports"):
        return
    ours = inv["delay_imports"].get("modules", [])
    c.eq("delay_imports.module_count", len(ours), len(theirs))
    for m, t in zip(ours, theirs):
        where = f"delay_imports[{m['dll']}]"
        c.eq(f"{where}.dll", m["dll"], t.get("Name"))
        for ours_key, key in [("attributes", "Attributes"),
                              ("module_handle_rva", "ModuleHandle"),
                              ("address_table_rva", "ImportAddressTable"),
                              ("name_table_rva", "ImportNameTable"),
                              ("bound_table_rva", "BoundDelayImportTable"),
                              ("unload_table_rva", "UnloadDelayImportTable")]:
            c.eq(f"{where}.{ours_key}", m[ours_key], num(t.get(key)))
        their_syms = [symbol_view(b.get("Symbol")) for b in t.blocks("Import")]
        c.eq(f"{where}.symbols", [ours_symbol_view(s) for s in m["symbols"]], their_syms)


def check_exports(c, inv, root):
    theirs = root.blocks("Export")
    if not table_ok(c, inv, "exports"):
        return
    ours = inv["exports"].get("symbols", [])
    c.eq("exports.count", len(ours), len(theirs))
    for s, t in zip(ours, theirs):
        where = f"exports[ordinal {s['ordinal']}]"
        c.eq(f"{where}.ordinal", s["ordinal"], num(t.get("Ordinal")))
        c.eq(f"{where}.name", s["name"] or "", t.get("Name") or "")
        if "forwarder" in s:
            c.eq(f"{where}.forwarder", s["forwarder"], t.get("ForwardedTo"))
        else:
            c.eq(f"{where}.rva", s["rva"], num(t.get("RVA")))


def check_relocations(c, inv, root):
    container = find_block(root, "BaseReloc")
    theirs = container.blocks("Entry") if container else []
    if not table_ok(c, inv, "relocations"):
        return
    ours = inv["relocations"].get("entries", [])
    c.eq("relocations.count", len(ours), len(theirs))
    ours_list = [(RELOC_NAMES.get(t, f"type{t}"), rva) for rva, t in ours]
    their_list = [(b.get("Type"), num(b.get("Address"))) for b in theirs]
    first = next((i for i, (a, b) in enumerate(zip(ours_list, their_list)) if a != b), None)
    c.compared += 1
    if first is not None:
        c.mismatches.append(f"relocations[{first}]: inspector={ours_list[first]} "
                            f"llvm-readobj={their_list[first]}")


def check_tls(c, inv, root):
    t = find_block(root, "TLSDirectory")
    if t is not None and not t.kv:
        t = None  # llvm-readobj prints an empty block when the image has no TLS directory
    if not table_ok(c, inv, "tls"):
        return
    ours = inv["tls"]
    if ours["status"] == "absent":
        c.eq("tls.present", False, t is not None)
        return
    if t is None:
        c.mismatches.append("tls: inspector found a TLS directory, llvm-readobj printed none")
        return
    for ours_key, key in [("start_of_raw_data", "StartAddressOfRawData"),
                          ("end_of_raw_data", "EndAddressOfRawData"),
                          ("address_of_index", "AddressOfIndex"),
                          ("address_of_callbacks", "AddressOfCallBacks"),
                          ("size_of_zero_fill", "SizeOfZeroFill"),
                          ("characteristics", "Characteristics")]:
        c.eq(f"tls.{ours_key}", ours[ours_key], num(t.get(key)))


def check_image(inspector, readobj, image):
    c = Checker(image)
    ins = subprocess.run([inspector, "--relocations", str(image)], capture_output=True,
                         text=True, check=False)
    if ins.returncode not in (0, 3):
        c.mismatches.append(f"executable-inspector exit {ins.returncode}: {ins.stderr.strip()}")
        return c
    ref = subprocess.run([readobj, *READOBJ_FLAGS, str(image)], capture_output=True,
                         text=True, check=False)
    if ref.returncode != 0:
        c.mismatches.append(f"llvm-readobj exit {ref.returncode}: {ref.stderr.strip()}")
        return c
    inv = json.loads(ins.stdout)
    root = parse_readobj(ref.stdout)
    for check in (check_headers, check_sections, check_imports, check_delay_imports,
                  check_exports, check_relocations, check_tls):
        check(c, inv, root)
    return c


def main():
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--inspector", required=True, help="executable-inspector binary")
    ap.add_argument("--readobj", required=True, help="llvm-readobj binary")
    ap.add_argument("images", nargs="+", type=Path)
    args = ap.parse_args()

    failed = 0
    for image in args.images:
        c = check_image(args.inspector, args.readobj, image)
        if c.mismatches:
            failed += 1
            print(f"MISMATCH {image}: {len(c.mismatches)} of {c.compared} checks")
            for m in c.mismatches[:20]:
                print(f"  {m}")
        else:
            print(f"OK {image}: {c.compared} checks agree")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
