// chiev-game-pictures: writes the car, weapon and animal pictures of the player's OWN game files as PNG files
// for the Chiev VI menu. Nothing is shipped and nothing leaves the PC: it reads data\ttdb\ui\ttdb_ui.ttpf and
// data.rpf of the game folder given, and writes into the picture folder given.
//
// The reader (veh_preview.rs, bcpack.rs, bcn_decode.rs, bcpack-tables.bin) is M0 Mod Menu's, GPL-3.0
// (src/veh_preview.rs v4.2.0, commit d821045); see LICENSE-M0. Only `config` below is new.
//
//   chiev-game-pictures <game folder> <picture folder>
//
// Writes vehicles\0x<model key>.png, weapons\game_<hash>.png (listed in weapons\index.txt) and
// animals\0x<model key>.png, 512x256. Pictures that are already there are left as they are.

mod bcn_decode;
mod bcpack;
mod veh_preview;

// M0 matches animal pictures to its own ped list (trainer-engine names.json); here the trainer's list
// (samples/trainer/trainer_ped_models.inc, groups 4 to 8 are animals) stands in for it.
mod m0_trainer_engine {
    pub mod names {
        #[derive(Clone, Copy, PartialEq, Eq)]
        pub enum PedCatalogCategory { Npc, Animal }
        #[derive(Clone)]
        pub struct PedNameEntry { pub name: String, pub model: String, pub category: PedCatalogCategory }
        pub fn peds() -> Vec<(u64, PedNameEntry)> {
            let src = include_str!("../../../samples/trainer/trainer_ped_models.inc");
            let mut out = Vec::new();
            for line in src.lines() {
                // {0x75DC0C5E975003E9ull, "Bat", "a_c_bat_01", 4},
                let l = line.trim();
                let Some(rest) = l.strip_prefix("{0x") else { continue };
                let Some((hex, rest)) = rest.split_once("ull, \"") else { continue };
                let Some((name, rest)) = rest.split_once("\", \"") else { continue };
                let Some((model, rest)) = rest.split_once("\", ") else { continue };
                let group: u32 = rest.trim_end_matches("},").trim().parse().unwrap_or(0);
                let Ok(key) = u64::from_str_radix(hex, 16) else { continue };
                let category = if (4..=8).contains(&group) { PedCatalogCategory::Animal } else { PedCatalogCategory::Npc };
                out.push((key, PedNameEntry { name: name.to_string(), model: model.to_string(), category }));
            }
            out
        }
    }
}

mod config {
    use std::path::PathBuf;
    // M0 looks for the game from its larp folder; here the game folder is given (LARP_GAME_DIR, set by main).
    pub fn resolve_larp_root() -> PathBuf {
        PathBuf::from(std::env::var("LARP_GAME_DIR").unwrap_or_default())
    }
    // M0's cache of the name-to-picture map goes in the picture folder.
    pub fn resolve_stuff_dir() -> PathBuf {
        PathBuf::from(std::env::var("CHIEV_PICTURE_DIR").unwrap_or_default())
    }
}

use std::collections::BTreeMap;
use std::io::Write;
use std::path::Path;

fn write_png(path: &Path, t: &veh_preview::VehThumb) -> std::io::Result<()> {
    // premultiplied BGRA (a<<24 | r<<16 | g<<8 | b) to straight RGBA
    let mut rgba = Vec::with_capacity(t.w * t.h * 4);
    for &p in &t.pixels {
        let a = (p >> 24) & 0xFF;
        let un = |c: u32| if a == 0 { 0u8 } else { ((c * 255 + a / 2) / a).min(255) as u8 };
        rgba.extend_from_slice(&[un((p >> 16) & 0xFF), un((p >> 8) & 0xFF), un(p & 0xFF), a as u8]);
    }
    // Written in place: the game's picture folder lets users create files but not rename or delete them.
    {
        let f = std::io::BufWriter::new(std::fs::File::create(path)?);
        let mut enc = png::Encoder::new(f, t.w as u32, t.h as u32);
        enc.set_color(png::ColorType::Rgba);
        enc.set_depth(png::BitDepth::Eight);
        let mut w = enc.write_header().map_err(std::io::Error::other)?;
        w.write_image_data(&rgba).map_err(std::io::Error::other)?;
        w.finish().map_err(std::io::Error::other)?;
    }
    Ok(())
}

fn exists_any(dir: &Path, stem: &str) -> bool {
    ["png", "jpg", "jpeg", "webp"].iter().any(|e| dir.join(format!("{stem}.{e}")).is_file())
}

fn main() {
    let args: Vec<String> = std::env::args().collect();
    if args.len() != 3 && args.len() != 4 {
        eprintln!("usage: chiev-game-pictures <game folder> <picture folder> [game_photos.txt]");
        std::process::exit(2);
    }
    let out = Path::new(&args[2]);
    // SAFETY: set before any other thread exists (M0's worker thread is never started here).
    unsafe {
        std::env::set_var("LARP_GAME_DIR", &args[1]);
        std::env::set_var("CHIEV_PICTURE_DIR", out);
    }
    if veh_preview::resolve_game_root().is_none() {
        eprintln!("no data\\ttdb\\ui\\ttdb_ui.ttpf under {}", args[1]);
        std::process::exit(1);
    }
    // Renders go to <pictures>\game\: the menu takes them before any other picture of the same name, and the
    // folder lets users create files but not delete them, so nothing already there is touched.
    let game = out.join("game");
    let (veh_dir, wpn_dir, anml_dir) = (game.join("vehicles"), game.join("weapons"), game.join("animals"));
    let index_dir = out.join("weapons");
    for d in [&veh_dir, &wpn_dir, &anml_dir, &index_dir] {
        if let Err(e) = std::fs::create_dir_all(d) {
            eprintln!("cannot make {}: {e}", d.display());
            std::process::exit(1);
        }
    }
    let (mut wrote, mut kept, mut failed) = (0u32, 0u32, 0u32);
    let mut save = |dir: &Path, stem: String, t: Option<std::sync::Arc<veh_preview::VehThumb>>| {
        if exists_any(dir, &stem) {  // rendered on an earlier run
            kept += 1;
            return;
        }
        match t {
            Some(t) if write_png(&dir.join(format!("{stem}.png")), &t).is_ok() => wrote += 1,
            _ => failed += 1,
        }
    };
    let vehicles = veh_preview::mapped_vehicle_hashes();
    for &h in &vehicles {
        save(&veh_dir, format!("0x{h:016X}"), veh_preview::decode_sync(h));
    }
    // "<vehicles|weapons>|<id>|ui:<texture key>" lines (tools/reference_photos/game_photos.txt)
    if let Some(list) = args.get(3) {
        for line in std::fs::read_to_string(list).unwrap_or_default().lines() {
            let f: Vec<&str> = line.trim().split('|').collect();
            let [dir, id, tex] = f[..] else { continue };
            let Some(key) = tex.strip_prefix("ui:").and_then(|k| u64::from_str_radix(k, 16).ok()) else { continue };
            let (dir, stem) = if dir == "weapons" { (&wpn_dir, format!("game_{id}")) } else { (&veh_dir, format!("0x{id}")) };
            save(dir, stem, veh_preview::decode_texture_sync(key).map(std::sync::Arc::new));
        }
    }
    let animals = veh_preview::mapped_animal_hashes();
    for &h in &animals {
        save(&anml_dir, format!("0x{h:016X}"), veh_preview::decode_animal_sync(h));
    }
    // weapons: the menu finds them through weapons\index.txt; the game's lines are kept in their own block
    let weapons = veh_preview::mapped_weapon_hashes();
    let mut lines: BTreeMap<u32, String> = BTreeMap::new();
    for &h in &weapons {
        let stem = format!("game_{h:08X}");
        save(&wpn_dir, stem.clone(), veh_preview::decode_weapon_sync(h));
        if wpn_dir.join(format!("{stem}.png")).is_file() {
            lines.insert(h, format!("0x{h:08X}\t{stem}.png"));
        }
    }
    let index = index_dir.join("index.txt");
    let old = std::fs::read_to_string(&index).unwrap_or_default();
    const BEGIN: &str = "# --- from the game's own files (chiev-game-pictures) ---";
    const END: &str = "# --- end of the game's own files ---";
    let mut keep = String::new();
    let mut inside = false;
    let mut listed = std::collections::HashSet::new();
    for l in old.lines() {
        if l == BEGIN { inside = true; continue; }
        if l == END { inside = false; continue; }
        if inside { continue; }
        if let Some(h) = l.strip_prefix("0x").and_then(|r| r.split('\t').next()).and_then(|x| u32::from_str_radix(x, 16).ok()) {
            listed.insert(h);  // a picture the player chose stays first
        }
        keep.push_str(l);
        keep.push('\n');
    }
    keep.push_str(BEGIN);
    keep.push('\n');
    for (h, l) in &lines {
        {  // after the player's own lines: the menu reads the file top down and the last line for a hash wins
            let _ = listed.contains(h);
            keep.push_str(l);
            keep.push('\n');
        }
    }
    keep.push_str(END);
    keep.push('\n');
    if let Err(e) = std::fs::File::create(&index).and_then(|mut f| f.write_all(keep.as_bytes())) {
        eprintln!("cannot write {}: {e}", index.display());
        failed += 1;
    }
    println!(
        "game pictures: {} vehicles, {} weapons, {} animals in the game files; {wrote} written, {kept} already there, {failed} could not be read",
        vehicles.len(), weapons.len(), animals.len()
    );
}
