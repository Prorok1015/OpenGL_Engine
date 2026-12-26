import json, os, struct, sys
with open(sys.argv[1], encoding="utf-8") as handle:
    manifest = json.load(handle)
manifest["package"] = {"version": "1.2.3", "icon": "game.ico"}
# 32x32, all pixels one red.
image = struct.pack("<IiiHHIIiiII", 40, 32, 64, 1, 32, 0, 32 * 32 * 4, 0, 0, 0, 0) + b"\x20\x10\xe0\xff" * (32 * 32) + bytes(4 * 32)
with open(os.path.join(os.path.dirname(sys.argv[1]), "game.ico"), "wb") as handle:
    handle.write(struct.pack("<HHHBBBBHHII", 0, 1, 1, 32, 32, 0, 0, 1, 32, len(image), 22) + image)
with open(sys.argv[1], "w", encoding="utf-8") as handle:
    json.dump(manifest, handle, indent=4)
