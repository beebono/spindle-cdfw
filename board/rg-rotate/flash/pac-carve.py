#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Take the loaders out of a console's stock Unisoc .pac (BP_R2.0.1).

Spindle does not ship Unisoc's or the maker's download loaders (FDL1, FDL2);
they come out of the stock firmware package the user
already has for their console:

    pac-carve.py STOCK.pac DIR     writes DIR/fdl1.bin, DIR/fdl2.bin
                                   and DIR/fdl.conf
    pac-carve.py --list STOCK.pac  lists what the package holds

fdl.conf holds the package's product name (ums512_1h10, ums9620_2h10: which SoC
it is for) and the two load addresses its own XML gives for the loaders, for
flash.sh. Nothing is written to the .pac.

The header and entry layout are from thwonp's make-spl-pac.py.
"""
import os, re, struct, sys

HDR = struct.Struct("<44s I I 512s 512s I I I I I I I 200s I I I 800s I H H")
ENT = struct.Struct("<I 512s 512s 504s I I I I I I I I 5I 996s")
WANT = {"FDL": "fdl1.bin", "FDL2": "fdl2.bin"}


def u16(b):
    return b.decode("utf-16-le").split("\0", 1)[0]


def entries(f):
    h = HDR.unpack(f.read(HDR.size))
    if u16(h[0]) != "BP_R2.0.1":
        sys.exit("pac-carve: not a BP_R2.0.1 .pac (version '%s')" % u16(h[0]))
    count, first = h[5], h[6]
    f.seek(first)
    out = []
    for _ in range(count):
        e = ENT.unpack(f.read(ENT.size))
        out.append({"id": u16(e[1]), "name": u16(e[2]),
                    "size": (e[4] << 32) | e[6], "off": (e[5] << 32) | e[9]})
    return u16(h[3]), u16(h[4]), out


def read(f, e):
    f.seek(e["off"])
    return f.read(e["size"])


def bases(xml):
    """{file ID: load address} from the package's XML"""
    out = {}
    for m in re.finditer(r"<File>(.*?)</File>", xml, re.S):
        fid = re.search(r"<ID>([^<]*)</ID>", m.group(1))
        base = re.search(r"<Base>\s*(0x[0-9A-Fa-f]+)\s*</Base>", m.group(1))
        if fid and base and fid.group(1) not in out:
            out[fid.group(1)] = int(base.group(1), 16)
    return out


def main():
    a = sys.argv[1:]
    if len(a) == 2 and a[0] == "--list":
        with open(a[1], "rb") as f:
            product, version, ents = entries(f)
            print("%s, %s" % (product, version))
            for e in ents:
                print("%-24s %12d  %s" % (e["id"] or "(xml)", e["size"], e["name"]))
        return
    if len(a) != 2:
        sys.exit(__doc__)
    pac, d = a
    os.makedirs(d, exist_ok=True)
    with open(pac, "rb") as f:
        product, version, ents = entries(f)
        by_id = {e["id"]: e for e in ents if e["size"]}
        xml = next((e for e in ents if e["name"].lower().endswith(".xml") and e["size"]), None)
        if not xml:
            sys.exit("pac-carve: no XML in the package")
        base = bases(read(f, xml).decode("utf-8", "replace"))
        for fid, name in WANT.items():
            if fid not in by_id:
                sys.exit("pac-carve: the package has no %s" % fid)
            data = read(f, by_id[fid])
            with open(os.path.join(d, name), "wb") as o:
                o.write(data)
            print("pac-carve: %s <- %s (%s, %d bytes)" % (name, fid, by_id[fid]["name"], len(data)))
    for fid in ("FDL", "FDL2"):
        if fid not in base:
            sys.exit("pac-carve: the XML gives no load address for %s" % fid)
    with open(os.path.join(d, "fdl.conf"), "w") as o:
        o.write("# from %s (%s, %s)\nPRODUCT=%s\nFDL1_BASE=0x%X\nFDL2_BASE=0x%X\n"
                % (os.path.basename(pac), product, version,
                   re.sub(r"[^A-Za-z0-9_.-]", "", product), base["FDL"], base["FDL2"]))
    print("pac-carve: fdl.conf: FDL1 at 0x%X, FDL2 at 0x%X" % (base["FDL"], base["FDL2"]))


if __name__ == "__main__":
    main()
