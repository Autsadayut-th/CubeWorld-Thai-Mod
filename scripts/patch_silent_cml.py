# Deterministic Silent CubeModLoader 7.3 Patcher (ThaiRPG v3.6)
# Disables the two startup MessageBoxA popups ("Would you like to run with mods?" & "Loaded Mods")
# while preserving 100% of CubeModLoader 7.3 hooks and callbacks.
import hashlib
import os
import shutil
import sys

EXPECTED_VANILLA_SHA256 = "3B0C333BF733D158211C22918FE2DFA9605BAE8EB7FE4F7363BCB6B27E59C71C"
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC_LP = os.path.join(ROOT, "scripts", "LevelPoints", "CubeModLoader.fip")
SRC_MOD = os.path.join(ROOT, "mod", "CubeModLoader.fip")
BACKUP = os.path.join(ROOT, "backup", "CubeModLoader.fip.vanilla")

# Locate pristine vanilla source (prefer backup if already patched once)
src = BACKUP if os.path.isfile(BACKUP) else SRC_LP
raw = open(src, "rb").read()
h_in = hashlib.sha256(raw).hexdigest().upper()
if h_in != EXPECTED_VANILLA_SHA256:
    print(f"ERROR: Unexpected vanilla CubeModLoader.fip SHA256: {h_in}", file=sys.stderr)
    sys.exit(1)

if not os.path.isfile(BACKUP):
    os.makedirs(os.path.dirname(BACKUP), exist_ok=True)
    shutil.copy2(src, BACKUP)

buf = bytearray(raw)

# Patch 1: DllMain at file offset 0xECE5: 74 25 (jz +0x25 skipping MessageBoxA) -> EB 25 (jmp +0x25)
if buf[0xECE5:0xECE7] != bytes([0x74, 0x25]):
    print(f"ERROR: Unexpected bytes at 0xECE5: {buf[0xECE5:0xECE7].hex()}", file=sys.stderr)
    sys.exit(1)
buf[0xECE5] = 0xEB

# Patch 2: PrintLoadedMods at file offset 0xE8E9: E8 02 F6 FF FF (call Popup) -> 90 90 90 90 90 (nop)
if buf[0xE8E9:0xE8EE] != bytes([0xE8, 0x02, 0xF6, 0xFF, 0xFF]):
    print(f"ERROR: Unexpected bytes at 0xE8E9: {buf[0xE8E9:0xE8EE].hex()}", file=sys.stderr)
    sys.exit(1)
buf[0xE8E9:0xE8EE] = bytes([0x90, 0x90, 0x90, 0x90, 0x90])

h_out = hashlib.sha256(buf).hexdigest().upper()
for dst in (SRC_LP, SRC_MOD):
    with open(dst, "wb") as f:
        f.write(buf)

print(f"VANILLA_SHA256={h_in}")
print(f"SILENT_SHA256={h_out}")
print("PATCH_SILENT_CML_OK")
