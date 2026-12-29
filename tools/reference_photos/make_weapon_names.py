"""weapons.txt -> samples/trainer/real_weapon_names.inc"""
import os
here = os.path.dirname(os.path.abspath(__file__))
n = 0
with open(os.path.join(here, "../../samples/trainer/real_weapon_names.inc"), "w", encoding="utf-8", newline="\n") as f:
    f.write("// Made by tools/reference_photos/make_weapon_names.py from weapons.txt (what each weapon looks like).\n"
            "struct RealWeaponName { std::uint32_t hash; const char* game; const char* name; };  // name \"\": the game's own\n"
            "inline constexpr RealWeaponName kRealWeaponNames[] = {\n")
    for line in open(os.path.join(here, "weapons.txt"), encoding="utf-8"):
        if line.strip() and line[0] != "#":
            h, game, real, _, _ = line.rstrip("\n").split("|")
            q = lambda s: s.replace('"', '\\"')
            f.write('    {0x%s, "%s", "%s"},\n' % (h + "u", q(game), q(real)))
            n += 1
    f.write("};\n")
print(n, "weapons")
