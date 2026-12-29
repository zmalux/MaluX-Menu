"""real_names.txt -> samples/trainer/real_vehicle_names.inc (sorted by key)."""
import os
here = os.path.dirname(os.path.abspath(__file__))
rows = {}
for line in open(os.path.join(here, "real_names.txt"), encoding="utf-8"):
    if line.strip() and line[0] != "#":
        key, make, model, _ = line.rstrip("\n").split("|")
        assert len(key) == 16 and int(key, 16) not in rows, line
        rows[int(key, 16)] = (make, model)
with open(os.path.join(here, "../../samples/trainer/real_vehicle_names.inc"), "w", encoding="utf-8", newline="\n") as f:
    f.write("// Made by tools/vehicle_names/make_real_names.py from real_names.txt (what each vehicle looks like). Sorted by key.\n"
            "struct RealVehicleName { std::uint64_t key; const char* make; const char* name; };\n"
            "inline constexpr RealVehicleName kRealVehicleNames[] = {\n")
    for k in sorted(rows):
        f.write('    {0x%016Xull, "%s", "%s"},\n' % (k, *rows[k]))
    f.write("};\n")
print(len(rows), "names")
