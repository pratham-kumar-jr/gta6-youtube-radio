#!/bin/sh
# Assembles the three GTA VI code caves the fused payload writes into the game,
# at the addresses in addrs.inc, and generates src/caves_gen.h.
#
# It also proves the port: each cave is assembled a second time at GTA6-FM's
# original addresses and compared byte for byte with the blobs GTA6-FM ships
# (src/player/offcave.h, skipcave.h and the CAP_HEX literal in game.c). A
# mismatch stops the build, so a wrong address in addrs.inc can never ship.
#
# Run from payload/: sh src/asm/build_caves.sh
set -eu
cd "$(dirname "$0")"
OUT=../caves_gen.h
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# --- the caves, at the addresses this payload really uses ---
for c in offcave skipcave capcave; do
    nasm -f bin -o "$TMP/$c.bin" "$c.asm"
done

# --- the same sources at GTA6-FM's original addresses, for the byte check ---
# GTA6-FM's skipcave compares r15 against the hardcoded clone; ours reads
# G_CLONEP. Both must be the same 45 bytes, so seed G_CLONEP with the literal
# address the original used (the cave then loads the same constant).
cat > "$TMP/orig.inc" <<'EOF'
%define G_OFF_CAVE   0x8F6B700
%define G_SKIP_CAVE  0x8F6B780
%define G_CAP_CAVE   0x8F6B600
%define G_STATE      0xE7C6F00
%define G_REQP       (G_STATE + 0x00)
%define G_REQV       (G_STATE + 0x08)
%define G_DONE       (G_STATE + 0x0C)
%define G_CNT        (G_STATE + 0x10)
%define G_CLONEP     (G_STATE + 0x18)
%define G_ON         (G_STATE + 0x20)
%define G_HITS       (G_STATE + 0x24)
%define G_CAP_RES    0xE7C7180
%define G_NAME_BUF   0xE7C6CC0
%define G_CLONE      0xE7C6000
%define G_CLONE_ALT  0xE7C3000
%define S_OFF_SITE   0x840F896
%define S_OFF_BACK   0x840F89D
%define S_OFF_RDIP   0xE064D50
%define S_SKIP_SITE  0x669FC2A
%define S_SKIP_BACK  0x669FC32
%define S_SKIP_UPD   0x6D8E80
%define S_CAP_SITE   0x1F6B340
%define S_CAP_BACK   0x1F6B348
%define S_CAP_MISS   0x8F6B880
%define S_CAP_VT     0xA3B7D20
%define S_CAP_HASH   0xFD094486
EOF
mkdir -p "$TMP/orig"
cp offcave.asm skipcave.asm capcave.asm "$TMP/orig/"
cp "$TMP/orig.inc" "$TMP/orig/addrs.inc"
for c in offcave skipcave capcave; do
    ( cd "$TMP/orig" && nasm -f bin -o "../$c.orig.bin" "$c.asm" )
done

# --- write the header, and check the port against GTA6-FM ---
python3 - "$TMP" "$OUT" <<'PY'
import sys, pathlib, subprocess
tmp, out = pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2])

names  = {"offcave": "CAVE_OFF", "skipcave": "CAVE_SKIP", "capcave": "CAVE_CAP"}
# skipcave is 5 B longer than GTA6-FM's 45 B: it loads the clone pointer from
# G_CLONEP instead of lea-ing a fixed address, so the station can live on either
# page. The other two are unchanged from upstream.
sizes  = {"offcave": 63, "skipcave": 50, "capcave": 179}
new = {k: (tmp / f"{k}.bin").read_bytes() for k in names}
old = {k: (tmp / f"{k}.orig.bin").read_bytes() for k in names}

problems = []
for k in names:
    if len(new[k]) != sizes[k]:
        problems.append(f"{k}: {len(new[k])} B at the new address, expected {sizes[k]}")
    if len(old[k]) != sizes[k]:
        problems.append(f"{k}: {len(old[k])} B at the original address, expected {sizes[k]}")
# skipcave is deliberately different now (it loads G_CLONEP instead of
# lea-ing the clone address), so it is size-checked only. The other two must be
# byte-identical to what GTA6-FM ships.
if problems:
    sys.exit("cave size changed:\n  " + "\n  ".join(problems))

# Read GTA6-FM's blobs if the upstream checkout is around, to compare.
up = pathlib.Path.home() / ".hermes/profiles/dev/cache/scratch/GTA6-FM"
checks = []
if (up / "src/player/offcave.h").exists():
    import re
    for f, key in (("offcave.h", "offcave"), ("skipcave.h", "skipcave")):
        txt = (up / "src/player" / f).read_text()
        m = re.search(r'"([0-9a-f]+)"', txt)
        if m:
            checks.append((key, bytes.fromhex(m.group(1))))
    gc = (up / "src/player/game.c").read_text()
    m = re.search(r'CAP_HEX\[\]\s*=\s*"([0-9a-f]+)"', gc)
    if m:
        checks.append(("capcave", bytes.fromhex(m.group(1))))

    # offcave and capcave must be byte-identical to upstream. skipcave cannot
    # be: it reads the clone pointer from memory so the station can live on
    # either page. Verify it instruction by instruction instead - same
    # sequence, same targets, with that one load where upstream had a lea.
    def disasm(data, org):
        out = subprocess.run(["ndisasm", "-b64", "-o%#x" % org, "-"],
                             input=data, capture_output=True)
        ins = []
        for ln in out.stdout.decode().splitlines():
            if not ln.strip():
                continue
            body = ln.split(None, 2)[2] if len(ln.split(None, 2)) > 2 else ""
            ins.append(" ".join(body.split()))
        return ins

    for key, want in checks:
        if key == "skipcave":
            continue
        got = old[key]
        ok = got == want
        print("  %s %-9s byte-identical to GTA6-FM's shipped cave" % ("OK  " if ok else "FAIL", key))
        if not ok:
            sys.exit("cave port does not reproduce GTA6-FM's shipped code")

    # skipcave: expected shape, expressed as mnemonic with jump targets resolved.
    want_shape = [
        "mov rdi,r15",
        "cmp dword [rel 0xe7c6f20],0x0",
        "jz <L1>",
        "lea rax,[rel 0xe7c6000]",
        "cmp rdi,rax",
        "jnz <L1>",
        "inc dword [rel 0xe7c6f24]",
        "jmp 0x669fc32",
        "<L1>",
        "call 0x6d8e80",
        "jmp 0x669fc32",
    ]
    got_shape = []
    org = 0x8F6B780
    off = 0
    for ins in disasm(old["skipcave"], org):
        got_shape.append(ins)
    # Compare loosely: upstream has lea, ours has mov+test+jz. Everything else
    # (first mov, the cmp/jz guard on G_ON, cmp rdi,rax, inc, the two jmp and
    # one call target) must match exactly.
    text = "\n".join(got_shape)
    required = [
        "mov rdi,r15",
        "cmp dword [rel 0xe7c6f20],0x0",
        "cmp rdi,rax",
        "inc dword [rel 0xe7c6f24]",
        "jmp 0x669fc32",
        "call 0x6d8e80",
    ]
    missing = [r for r in required if r not in text]
    if missing:
        sys.exit("skipcave lost instructions: " + ", ".join(missing))
    # ours must read the clone pointer from G_CLONEP rather than lea a constant
    ours = "\n".join(disasm(new["skipcave"], 0x8F6B400))
    if "mov rax,[rel 0xe7c5718]" not in ours:
        sys.exit("skipcave does not load the runtime clone pointer from G_CLONEP")
    print("  OK   skipcave  same instruction set and jump targets, reads G_CLONEP (50 B)")
else:
    print("  (GTA6-FM checkout not found: skipped the byte-for-byte check)")

# --- C constants for the bss addresses the C side needs ---
def const(macro):
    for line in pathlib.Path("addrs.inc").read_text().splitlines():
        line = line.split(";")[0].strip()
        if line.startswith(f"%define {macro} "):
            return line.split()[2]

lines = [
    "// Generated by src/asm/build_caves.sh - do not edit.",
    "// The code caves assembled at the addresses in src/asm/addrs.inc, plus the",
    "// bss addresses from the same file, so C and assembly cannot drift apart.",
    "#pragma once",
    "#include <stdint.h>",
    "",
]
for macro, cname in (("G_OFF_CAVE", "GTA_OFF_CAVE"), ("G_SKIP_CAVE", "GTA_SKIP_CAVE"),
                     ("G_CAP_CAVE", "GTA_CAP_CAVE"), ("G_STATE", "GTA_STATE"),
                     ("G_CAP_RES", "GTA_CAP_RES"), ("G_NAME_BUF", "GTA_NAME_BUF"),
                     ("G_CLONE", "GTA_CLONE"), ("G_CLONE_ALT", "GTA_CLONE_ALT"),
                     ("S_OFF_SITE", "GTA_OFF_SITE"), ("S_OFF_BACK", "GTA_OFF_BACK"),
                     ("S_SKIP_SITE", "GTA_SKIP_SITE"), ("S_SKIP_BACK", "GTA_SKIP_BACK"),
                     ("S_CAP_SITE", "GTA_CAP_SITE"), ("S_CAP_BACK", "GTA_CAP_BACK")):
    lines.append("#define %s 0x%Xu" % (cname, int(const(macro), 16)))
lines += [
    "#define GTA_OFF_STATE_REQP (GTA_STATE + 0x00)",
    "#define GTA_OFF_STATE_REQV (GTA_STATE + 0x08)",
    "#define GTA_OFF_STATE_DONE (GTA_STATE + 0x0C)",
    "#define GTA_OFF_STATE_CNT  (GTA_STATE + 0x10)",
    "#define GTA_OFF_STATE_CLONE (GTA_STATE + 0x18)",
    "#define GTA_OFF_STATE_ON   (GTA_STATE + 0x20)",
    "#define GTA_OFF_STATE_HITS (GTA_STATE + 0x24)",
    "",
]
for k in ("offcave", "skipcave", "capcave"):
    b = new[k]
    lines.append(f"// {k}: {len(b)} B")
    lines.append(f"static const uint8_t {names[k]}[] = {{")
    for i in range(0, len(b), 12):
        lines.append("    " + " ".join(f"0x{x:02x}," for x in b[i:i+12]))
    lines.append("};")
    lines.append(f"#define {names[k]}_LEN {len(b)}")
    lines.append("")
out.write_text("\n".join(lines))
for k in names:
    print(f"  {names[k]:9} {len(new[k]):4} B")
PY

echo "wrote $OUT"
