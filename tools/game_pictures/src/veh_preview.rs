//! Live GTA VI 1.0.2.1 game-resource vehicle showroom & weapon armory image loader (`v4.2.0`).
//!
//! Reads official studio-lit `512x256` vehicle & weapon renders DIRECTLY from the user's own game
//! files (`data\ttdb\ui\ttdb_ui.ttpf` + `data.rpf`) at runtime — ZERO external images bundled and
//! ZERO hardcoded vehicle or weapon names in source!
//!
//! Pipeline (runs completely off the render/Present thread in ~3–6 ms per item, LRU-cached):
//! 1. Locates `data\ttdb\ui\ttdb_ui.ttpf` & `data.rpf` next to `Larp\..`.
//! 2. Parses the compact RDS5/ETPF header & `asset_key` table (~320 KB RAM total).
//! 3. Builds (and caches in `M0ModMenu\trainer\veh_thumb_map.bin`) BOTH:
//!    - `(veh_hash64 -> ttdb_ui_idx)` from `GRID_SML_L_VEH_*` entries (`MurmurHash3_x64_128.h1`).
//!    - `(wpn_hash32 -> ttdb_ui_idx)` from `(weaponspec_*, GRID_SML_L_WPN_*)` compendium records
//!      (`joaat(weaponspec_*) -> MurmurHash3_x64_128(ui_tex).h1`), with automatic unique-variant
//!      prefix fallback (`GRID_SML_L_WPN_UNIQUE_*`) and `weaponspec_*` texture fallback.
//! 4. On hover/selection in Vehicle Spawner or Weapons & Fun, decompresses the texture chunk(s)
//!    (RFC-1950 zlib via `zlib-rs` OR lossless AVX2 `bcpack::decode` for BC1/BC7), detiles AMD
//!    GFX10/RDNA2 RB+ (`SW_64KB_D` / `SW_4KB_S`), decodes BC7/BC1/BC3 -> RGBA8, and aspect-safe
//!    area-downscales to `360x180` premultiplied-BGRA for direct zero-cost blitting!

use std::collections::{HashMap, VecDeque};
use std::fs::File;
use std::io::{Read, Seek, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, AtomicU8, Ordering};
use std::sync::{Arc, Condvar, Mutex, OnceLock};

use crate::bcpack;
use crate::bcn_decode;
use crate::config;

// MaluX Menu 2026-12-22: the size the game keeps them in (M0 made them 360x180).
pub const THUMB_W: usize = 512;
pub const THUMB_H: usize = 256;

const ETPF_VERSION: u32 = 634;
const MAX_CHUNKS: usize = 1_000_002;
const MAX_TEXTURES: usize = 250_000;
const LRU_CAPACITY: usize = 64;
const CACHE_MAGIC_V3: &[u8; 8] = b"LBVTMAP3";

// AMD Gfx10/RDNA2 (RbPlus) intra-tile bit permutations for 8-byte (BC1) and 16-byte (BC3/BC7) blocks.
const PAT_4K_8B: [i8; 12] = [0, 0, 0, 1, -1, -2, 2, 3, -3, 4, -4, 5];
const PAT_4K_16B: [i8; 12] = [0, 0, 0, 0, -1, -2, 1, 2, -3, 3, -4, 4];
const PAT_64K_8B: [i8; 16] = [0, 0, 0, 1, -1, 2, 3, -2, -3, 4, -4, 5, -5, 6, -6, 7];
const PAT_64K_16B: [i8; 16] = [0, 0, 0, 0, 1, -1, 2, -2, -3, 3, -4, 4, -5, 5, -6, 6];

#[derive(Clone)]
pub struct VehThumb {
    pub w: usize,
    pub h: usize,
    pub src_w: u32,
    pub src_h: u32,
    pub fmt_tag: &'static str,
    /// Premultiplied BGRA8 (`(a<<24)|(r<<16)|(g<<8)|b`) ready for direct blit into `render.rs`.
    pub pixels: Vec<u32>,
}

pub enum PreviewLookup {
    Ready(Arc<VehThumb>),
    Loading,
    Unavailable,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
enum PreviewKey {
    Vehicle(u64),
    Weapon(u32),
    Animal(u64),
}

#[derive(Clone, Copy)]
struct Rds5Chunk {
    virt: u64,
    size: u32,
    phys: u64,
    packed: u32,
    codec: u8,
}

#[derive(Clone, Copy)]
struct EtpfDesc {
    width: u32,
    height: u32,
    format: u32,
    mode: u32,
    base: u64,
    span: u64,
}

struct TtpfIndex {
    path: PathBuf,
    file_len: u64,
    chunks: Vec<Rds5Chunk>,
    descs: Vec<EtpfDesc>,
    /// Sorted `asset_key` table matching `descs` 1:1 (binary-searchable!).
    asset_keys: Vec<u64>,
}

/// Exact RAGE9 64-bit asset hash: low 64 bits (`h1`) of `MurmurHash3_x64_128(data, seed = 0)`.
pub fn murmur3_x64_128_h1(data: &[u8]) -> u64 {
    const C1: u64 = 0x87c3_7b91_1142_53d5;
    const C2: u64 = 0x4cf5_ad43_2745_937f;

    #[inline(always)]
    fn fmix64(mut k: u64) -> u64 {
        k ^= k >> 33;
        k = k.wrapping_mul(0xff51_afd7_ed55_8ccd);
        k ^= k >> 33;
        k = k.wrapping_mul(0xc4ce_b9fe_1a85_ec53);
        k ^= k >> 33;
        k
    }

    let mut h1: u64 = 0;
    let mut h2: u64 = 0;
    let nblocks = data.len() / 16;

    for i in 0..nblocks {
        let off = i * 16;
        let mut k1 = u64::from_le_bytes(data[off..off + 8].try_into().unwrap());
        let mut k2 = u64::from_le_bytes(data[off + 8..off + 16].try_into().unwrap());

        k1 = k1.wrapping_mul(C1).rotate_left(31).wrapping_mul(C2);
        h1 ^= k1;
        h1 = h1
            .rotate_left(27)
            .wrapping_add(h2)
            .wrapping_mul(5)
            .wrapping_add(0x52dc_e729);

        k2 = k2.wrapping_mul(C2).rotate_left(33).wrapping_mul(C1);
        h2 ^= k2;
        h2 = h2
            .rotate_left(31)
            .wrapping_add(h1)
            .wrapping_mul(5)
            .wrapping_add(0x3849_5ab5);
    }

    let tail = &data[nblocks * 16..];
    let mut k1: u64 = 0;
    let mut k2: u64 = 0;
    for idx in (0..tail.len()).rev() {
        if idx >= 8 {
            k2 = (k2 << 8) | u64::from(tail[idx]);
        } else {
            k1 = (k1 << 8) | u64::from(tail[idx]);
        }
    }
    if tail.len() > 8 {
        k2 = k2.wrapping_mul(C2).rotate_left(33).wrapping_mul(C1);
        h2 ^= k2;
    }
    if !tail.is_empty() {
        k1 = k1.wrapping_mul(C1).rotate_left(31).wrapping_mul(C2);
        h1 ^= k1;
    }

    let len = data.len() as u64;
    h1 ^= len;
    h2 ^= len;
    h1 = h1.wrapping_add(h2);
    h2 = h2.wrapping_add(h1);
    h1 = fmix64(h1);
    h2 = fmix64(h2);
    h1.wrapping_add(h2)
}

/// Exact RAGE lowercase Jenkins one-at-a-time 32-bit hash (used for `weaponspec_*` weapon IDs).
pub fn joaat_lower(s: &str) -> u32 {
    let mut h: u32 = 0;
    for b in s.bytes() {
        h = h.wrapping_add(u32::from(b.to_ascii_lowercase()));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h.wrapping_add(h << 15)
}

#[inline]
fn align_up(v: u64, a: u64) -> u64 {
    (v + a - 1) / a * a
}

#[inline]
fn read_u32_le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes(b[off..off + 4].try_into().unwrap())
}

#[inline]
fn read_u64_le(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes(b[off..off + 8].try_into().unwrap())
}

impl TtpfIndex {
    fn open(path: &Path) -> Option<Self> {
        let mut f = File::open(path).ok()?;
        let file_len = f.metadata().ok()?.len();
        if file_len < 256 {
            return None;
        }
        let mut hdr = [0u8; 24];
        f.read_exact(&mut hdr).ok()?;
        if &hdr[0..4] != b"RDS5" {
            return None;
        }
        let count = read_u32_le(&hdr, 4) as usize;
        let size_word = read_u64_le(&hdr, 8);
        let virtual_size = size_word & 0x00FF_FFFF_FFFF_FFFF;
        if count < 3 || count > MAX_CHUNKS || (size_word >> 56) != 22 || virtual_size < 4096 {
            return None;
        }
        let chunk_count = count - 2;
        let table_bytes = (count - 1) * 8;
        let table_end = 24u64 + table_bytes as u64;
        let etpf_off = align_up(table_end, 256);
        if etpf_off + 16 > file_len {
            return None;
        }

        let mut table = vec![0u8; table_bytes];
        f.read_exact(&mut table).ok()?;

        let mut chunks = Vec::with_capacity(chunk_count);
        for i in 0..chunk_count {
            let v = read_u64_le(&table, i * 8);
            let nxt = read_u64_le(&table, (i + 1) * 8);
            let start = (v & 0x03FF_FFFF) * 256;
            let end = (nxt & 0x03FF_FFFF) * 256;
            let virt = ((v >> 30) & 0x003F_FFFF) * 4096;
            let vend = ((nxt >> 30) & 0x003F_FFFF) * 4096;
            let pad = v >> 52;
            let codec = ((v >> 26) & 15) as u8;
            if end < start + pad || vend <= virt || end > file_len {
                return None;
            }
            chunks.push(Rds5Chunk {
                virt,
                size: (vend - virt) as u32,
                phys: start,
                packed: (end - start - pad) as u32,
                codec,
            });
        }

        f.seek(SeekFrom::Start(etpf_off)).ok()?;
        let mut eh = [0u8; 16];
        f.read_exact(&mut eh).ok()?;
        if &eh[0..4] != b"ETPF" || read_u32_le(&eh, 4) != ETPF_VERSION {
            return None;
        }
        let tex_count = read_u32_le(&eh, 8) as usize;
        let area = read_u32_le(&eh, 12) as usize;
        if tex_count == 0 || tex_count > MAX_TEXTURES || area < tex_count * 16 {
            return None;
        }
        let meta_len = area + tex_count * 32;
        if etpf_off + 16 + meta_len as u64 > file_len {
            return None;
        }
        let mut meta = vec![0u8; meta_len];
        f.read_exact(&mut meta).ok()?;

        let mut descs = Vec::with_capacity(tex_count);
        let mut asset_keys = Vec::with_capacity(tex_count);
        let key_base = tex_count * 16;
        for i in 0..tex_count {
            let r = &meta[i * 16..i * 16 + 16];
            let a = read_u32_le(r, 0);
            let b = read_u32_le(r, 4);
            let c = read_u32_le(r, 8);
            let width = (a & 0x3FFF) + 1;
            let height = ((a >> 14) & 0x3FFF) + 1;
            let format = (b >> 3) & 0x7F;
            let mode = b >> 23;
            let base = u64::from(c & 0x001F_FFFF) * 4096;
            descs.push(EtpfDesc {
                width,
                height,
                format,
                mode,
                base,
                span: 0,
            });
            asset_keys.push(read_u64_le(&meta, key_base + i * 8));
        }
        for i in 0..tex_count {
            let next_base = if i + 1 < tex_count {
                descs[i + 1].base
            } else {
                virtual_size
            };
            descs[i].span = next_base.saturating_sub(descs[i].base);
        }

        Some(Self {
            path: path.to_path_buf(),
            file_len,
            chunks,
            descs,
            asset_keys,
        })
    }

    fn find_by_key(&self, key: u64) -> Option<usize> {
        // ETPF asset_keys are sorted in ascending u64 order; fall back to linear scan if unsorted.
        if let Ok(i) = self.asset_keys.binary_search(&key) {
            return Some(i);
        }
        self.asset_keys.iter().position(|&k| k == key)
    }

    fn decode_thumbnail(&self, idx: usize, bc_tables: &bcpack::Tables) -> Option<VehThumb> {
        let d = *self.descs.get(idx)?;
        if d.width == 0 || d.height == 0 || d.width > 2048 || d.height > 2048 || d.span == 0 {
            return None;
        }
        let eb = match d.format {
            71 | 72 => 8usize,
            77 | 78 | 98 | 99 => 16usize,
            _ => return None,
        };
        let bw_blocks = (d.width as usize).div_ceil(4);
        let bh_blocks = (d.height as usize).div_ceil(4);
        let tile_mode = (d.mode >> 1) & 0xF;
        let tile_bytes: usize = if tile_mode == 0 { 65536 } else { 4096 };
        let (tile_bw, tile_bh) = match (tile_bytes, eb) {
            (65536, 16) => (64usize, 64usize),
            (65536, 8) => (128usize, 64usize),
            (4096, 16) => (16usize, 16usize),
            (4096, 8) => (32usize, 16usize),
            _ => return None,
        };
        let padded_w = bw_blocks.div_ceil(tile_bw) * tile_bw;
        let padded_h = bh_blocks.div_ceil(tile_bh) * tile_bh;
        let top_mip_bytes = (padded_w / tile_bw) * (padded_h / tile_bh) * tile_bytes;
        if (top_mip_bytes as u64) > d.span {
            return None;
        }
        // In GFX10 compact mip layout, mip 0 sits at the END of the texture allocation!
        let mip0_virt_start = d.base + d.span - (top_mip_bytes as u64);
        let tiled = self.read_virtual_range(mip0_virt_start, top_mip_bytes, bc_tables)?;

        let linear = detile_2d(
            &tiled,
            bw_blocks,
            bh_blocks,
            padded_w,
            eb,
            tile_bytes,
            tile_bw,
            tile_bh,
        );
        let rgba = bcn_decode::decode_bcn_rgba(
            d.format,
            &linear,
            d.width as usize,
            d.height as usize,
        )?;

        let pixels = downscale_aspect_fit_premul_bgra(
            &rgba,
            d.width as usize,
            d.height as usize,
            THUMB_W,
            THUMB_H,
        );
        let fmt_tag = match d.format {
            98 | 99 => "BC7",
            71 | 72 => "BC1",
            77 | 78 => "BC3",
            _ => "BCN",
        };
        Some(VehThumb {
            w: THUMB_W,
            h: THUMB_H,
            src_w: d.width,
            src_h: d.height,
            fmt_tag,
            pixels,
        })
    }

    fn read_virtual_range(
        &self,
        start: u64,
        size: usize,
        bc_tables: &bcpack::Tables,
    ) -> Option<Vec<u8>> {
        let end = start + size as u64;
        let mut i = self
            .chunks
            .partition_point(|c| c.virt <= start)
            .saturating_sub(1);
        let mut f = File::open(&self.path).ok()?;
        let mut out = vec![0u8; size];
        let mut covered = start;
        let mut packed_buf = Vec::new();
        let mut chunk_buf = Vec::new();

        while i < self.chunks.len() && self.chunks[i].virt < end {
            let c = self.chunks[i];
            if c.virt > covered {
                return None;
            }
            let csize = c.size as usize;
            packed_buf.resize(c.packed as usize, 0);
            f.seek(SeekFrom::Start(c.phys)).ok()?;
            f.read_exact(&mut packed_buf).ok()?;

            chunk_buf.resize(csize, 0);
            match c.codec {
                0 => {
                    if packed_buf.len() != csize {
                        return None;
                    }
                    chunk_buf.copy_from_slice(&packed_buf);
                }
                8 => {
                    let config = zlib_rs::InflateConfig::default();
                    let (decoded, rc) =
                        zlib_rs::decompress_slice(&mut chunk_buf, &packed_buf, config);
                    if rc != zlib_rs::ReturnCode::Ok || decoded.len() != csize {
                        return None;
                    }
                }
                1 | 3 | 4 | 5 | 6 | 7 => {
                    bcpack::decode(c.codec, &packed_buf, &mut chunk_buf, bc_tables).ok()?;
                }
                _ => return None,
            }

            let lo = covered.max(c.virt);
            let hi = end.min(c.virt + c.size as u64);
            let src_off = (lo - c.virt) as usize;
            let dst_off = (lo - start) as usize;
            let len = (hi - lo) as usize;
            out[dst_off..dst_off + len].copy_from_slice(&chunk_buf[src_off..src_off + len]);
            covered = hi;
            i += 1;
        }
        (covered == end).then_some(out)
    }
}

#[allow(clippy::too_many_arguments)]
fn detile_2d(
    tiled: &[u8],
    bw: usize,
    bh: usize,
    padded_w: usize,
    eb: usize,
    tile_bytes: usize,
    tile_bw: usize,
    tile_bh: usize,
) -> Vec<u8> {
    let pat: &[i8] = match (tile_bytes, eb) {
        (65536, 16) => &PAT_64K_16B,
        (65536, 8) => &PAT_64K_8B,
        (4096, 16) => &PAT_4K_16B,
        _ => &PAT_4K_8B,
    };
    let tiles_x = padded_w / tile_bw;
    let row_stride = tiles_x * tile_bytes;

    let mut x_offs = vec![0usize; bw];
    for (x, slot) in x_offs.iter_mut().enumerate() {
        let mut o = (x / tile_bw) * tile_bytes;
        for (bit, &s) in pat.iter().enumerate() {
            if s > 0 && ((x >> (s - 1)) & 1) != 0 {
                o |= 1usize << bit;
            }
        }
        *slot = o;
    }

    let mut out = vec![0u8; bw * bh * eb];
    for y in 0..bh {
        let mut y_base = (y / tile_bh) * row_stride;
        for (bit, &s) in pat.iter().enumerate() {
            if s < 0 && ((y >> (-s - 1)) & 1) != 0 {
                y_base |= 1usize << bit;
            }
        }
        let dst_row = y * bw * eb;
        for (x, &xo) in x_offs.iter().enumerate() {
            let src = y_base + xo;
            let dst = dst_row + x * eb;
            if src + eb <= tiled.len() {
                out[dst..dst + eb].copy_from_slice(&tiled[src..src + eb]);
            }
        }
    }
    out
}

/// Area-downscales RGBA8 into premultiplied BGRA8, preserving aspect ratio for non-2:1 renders
/// (such as `256x256` fallback weapon icons) over a subtle dark studio backdrop.
fn downscale_aspect_fit_premul_bgra(
    src: &[u8],
    sw: usize,
    sh: usize,
    dw: usize,
    dh: usize,
) -> Vec<u32> {
    let src_ratio = sw as f32 / sh.max(1) as f32;
    let dst_ratio = dw as f32 / dh.max(1) as f32;
    if (src_ratio - dst_ratio).abs() < 0.08 {
        return downscale_rgba_to_premul_bgra(src, sw, sh, dw, dh);
    }

    // Fit cleanly inside dw x dh on a dark studio gradient backdrop (no stretching!).
    let fit_scale = (dw as f32 / sw.max(1) as f32).min(dh as f32 / sh.max(1) as f32);
    let fw = ((sw as f32 * fit_scale).round() as usize).clamp(1, dw);
    let fh = ((sh as f32 * fit_scale).round() as usize).clamp(1, dh);
    let ox = (dw - fw) / 2;
    let oy = (dh - fh) / 2;

    let fitted = downscale_rgba_to_premul_bgra(src, sw, sh, fw, fh);
    let mut out = vec![0u32; dw * dh];
    for y in 0..dh {
        let t = y as f32 / dh.max(1) as f32;
        let br = (14.0 + 8.0 * (1.0 - t)) as u32;
        let bg = (18.0 + 10.0 * (1.0 - t)) as u32;
        let bb = (28.0 + 16.0 * (1.0 - t)) as u32;
        let bg_px = 0xFF00_0000 | (br << 16) | (bg << 8) | bb;
        for x in 0..dw {
            out[y * dw + x] = bg_px;
        }
    }
    for y in 0..fh {
        for x in 0..fw {
            let fg = fitted[y * fw + x];
            let a = fg >> 24;
            let bg = out[(oy + y) * dw + (ox + x)];
            if a == 255 {
                out[(oy + y) * dw + (ox + x)] = fg;
            } else if a > 0 {
                let inv = 255 - a;
                let r = (((fg >> 16) & 0xFF) + (((bg >> 16) & 0xFF) * inv + 127) / 255).min(255);
                let g = (((fg >> 8) & 0xFF) + (((bg >> 8) & 0xFF) * inv + 127) / 255).min(255);
                let b = ((fg & 0xFF) + ((bg & 0xFF) * inv + 127) / 255).min(255);
                out[(oy + y) * dw + (ox + x)] = 0xFF00_0000 | (r << 16) | (g << 8) | b;
            }
        }
    }
    out
}

fn downscale_rgba_to_premul_bgra(
    src: &[u8],
    sw: usize,
    sh: usize,
    dw: usize,
    dh: usize,
) -> Vec<u32> {
    let mut out = vec![0u32; dw * dh];
    let sx_scale = sw as f32 / dw as f32;
    let sy_scale = sh as f32 / dh as f32;
    for dy in 0..dh {
        let fy0 = dy as f32 * sy_scale;
        let fy1 = ((dy + 1) as f32 * sy_scale).min(sh as f32);
        let y0 = (fy0.floor() as usize).min(sh - 1);
        let y1 = (fy1.ceil() as usize).clamp(y0 + 1, sh);
        for dx in 0..dw {
            let fx0 = dx as f32 * sx_scale;
            let fx1 = ((dx + 1) as f32 * sx_scale).min(sw as f32);
            let x0 = (fx0.floor() as usize).min(sw - 1);
            let x1 = (fx1.ceil() as usize).clamp(x0 + 1, sw);

            let mut sr = 0.0f32;
            let mut sg = 0.0f32;
            let mut sb = 0.0f32;
            let mut sa = 0.0f32;
            let mut wsum = 0.0f32;
            for sy in y0..y1 {
                let wy = (((sy + 1) as f32).min(fy1) - (sy as f32).max(fy0)).max(0.0);
                for sx in x0..x1 {
                    let wx = (((sx + 1) as f32).min(fx1) - (sx as f32).max(fx0)).max(0.0);
                    let w = wx * wy;
                    let o = (sy * sw + sx) * 4;
                    sr += f32::from(src[o]) * w;
                    sg += f32::from(src[o + 1]) * w;
                    sb += f32::from(src[o + 2]) * w;
                    sa += f32::from(src[o + 3]) * w;
                    wsum += w;
                }
            }
            let inv = if wsum > 0.0 { 1.0 / wsum } else { 0.0 };
            let r = (sr * inv).round().clamp(0.0, 255.0) as u32;
            let g = (sg * inv).round().clamp(0.0, 255.0) as u32;
            let b = (sb * inv).round().clamp(0.0, 255.0) as u32;
            let a = (sa * inv).round().clamp(0.0, 255.0) as u32;
            let pr = (r * a + 127) / 255;
            let pg = (g * a + 127) / 255;
            let pb = (b * a + 127) / 255;
            out[dy * dw + dx] = (a << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
    out
}

/// Locates the GTA VI game root folder containing `data\ttdb\ui\ttdb_ui.ttpf`.
/// Universal discovery order (zero hardcoded user paths):
/// 1. `LARP_GAME_DIR` environment variable
/// 2. `Larp\game-dir.txt` (UTF-8, BOM stripped — official Larp game directory pointer)
/// 3. `Larp\options.ini` (`game_dir` / `game_root` / `package` / `game`)
/// 4. Parent directory of `Larp\` (`Larp\..`) and `Larp\` itself
pub fn resolve_game_root() -> Option<PathBuf> {
    let mut cands = Vec::new();
    if let Ok(env_dir) = std::env::var("LARP_GAME_DIR") {
        let trimmed = env_dir.trim().trim_matches('"');
        if !trimmed.is_empty() {
            cands.push(PathBuf::from(trimmed));
        }
    }
    let larp_root = config::resolve_larp_root();
    let game_dir_txt = larp_root.join("game-dir.txt");
    if let Ok(txt) = std::fs::read_to_string(&game_dir_txt) {
        for line in txt.lines() {
            let clean = line.trim_start_matches('\u{FEFF}').trim().trim_matches('"');
            if !clean.is_empty() && !clean.starts_with('#') && !clean.starts_with(';') {
                cands.push(PathBuf::from(clean));
                break;
            }
        }
    }
    let opts = larp_root.join("options.ini");
    if let Ok(txt) = std::fs::read_to_string(&opts) {
        for line in txt.lines() {
            if let Some((k, v)) = line.split_once('=') {
                let kl = k.trim().to_ascii_lowercase();
                if matches!(kl.as_str(), "game_dir" | "game_root" | "package" | "game") {
                    let p = PathBuf::from(v.trim().trim_matches('"'));
                    if p.is_dir() {
                        cands.push(p);
                    }
                }
            }
        }
    }
    if let Some(p) = larp_root.parent() {
        cands.push(p.to_path_buf());
    }
    cands.push(larp_root);

    for c in cands {
        if c.join("data")
            .join("ttdb")
            .join("ui")
            .join("ttdb_ui.ttpf")
            .is_file()
        {
            return Some(c);
        }
    }
    None
}

fn cache_file_path() -> PathBuf {
    config::resolve_stuff_dir()
        .join("trainer")
        .join("veh_thumb_map.bin")
}

struct CatalogMaps {
    veh_map: HashMap<u64, usize>,
    wpn_map: HashMap<u32, usize>,
    /// Live `GRID_SML_L_ANML_<stem>` -> `ttpf_idx` pairs extracted from `data.rpf` + `ttdb_ui.ttpf`.
    anml_stems: Vec<(String, usize)>,
}

fn load_map_cache_v3(
    path: &Path,
    expected_data_len: u64,
    expected_ttpf_len: u64,
) -> Option<CatalogMaps> {
    let bytes = std::fs::read(path).ok()?;
    if bytes.len() < 36 || &bytes[0..8] != CACHE_MAGIC_V3 {
        return None;
    }
    let data_len = read_u64_le(&bytes, 8);
    let ttpf_len = read_u64_le(&bytes, 16);
    let veh_count = read_u32_le(&bytes, 24) as usize;
    let wpn_count = read_u32_le(&bytes, 28) as usize;
    let anml_count = read_u32_le(&bytes, 32) as usize;
    let min_len = 36usize
        .checked_add(veh_count.checked_mul(12)?)?
        .checked_add(wpn_count.checked_mul(8)?)?;
    if data_len != expected_data_len || ttpf_len != expected_ttpf_len || bytes.len() < min_len {
        return None;
    }
    let mut veh_map = HashMap::with_capacity(veh_count);
    let mut off = 36usize;
    for _ in 0..veh_count {
        let h64 = read_u64_le(&bytes, off);
        let idx = read_u32_le(&bytes, off + 8) as usize;
        veh_map.insert(h64, idx);
        off += 12;
    }
    let mut wpn_map = HashMap::with_capacity(wpn_count);
    for _ in 0..wpn_count {
        let h32 = read_u32_le(&bytes, off);
        let idx = read_u32_le(&bytes, off + 4) as usize;
        wpn_map.insert(h32, idx);
        off += 8;
    }
    let mut anml_stems = Vec::with_capacity(anml_count);
    for _ in 0..anml_count {
        if off + 6 > bytes.len() {
            return None;
        }
        let slen = u16::from_le_bytes([bytes[off], bytes[off + 1]]) as usize;
        off += 2;
        if off + slen + 4 > bytes.len() {
            return None;
        }
        let stem = std::str::from_utf8(&bytes[off..off + slen]).ok()?.to_owned();
        off += slen;
        let idx = read_u32_le(&bytes, off) as usize;
        off += 4;
        anml_stems.push((stem, idx));
    }
    if off != bytes.len() {
        return None;
    }
    Some(CatalogMaps {
        veh_map,
        wpn_map,
        anml_stems,
    })
}

fn save_map_cache_v3(path: &Path, data_len: u64, ttpf_len: u64, maps: &CatalogMaps) {
    if let Some(p) = path.parent() {
        let _ = std::fs::create_dir_all(p);
    }
    let anml_bytes: usize = maps.anml_stems.iter().map(|(s, _)| 6 + s.len()).sum();
    let mut out =
        Vec::with_capacity(36 + maps.veh_map.len() * 12 + maps.wpn_map.len() * 8 + anml_bytes);
    out.extend_from_slice(CACHE_MAGIC_V3);
    out.extend_from_slice(&data_len.to_le_bytes());
    out.extend_from_slice(&ttpf_len.to_le_bytes());
    out.extend_from_slice(&(maps.veh_map.len() as u32).to_le_bytes());
    out.extend_from_slice(&(maps.wpn_map.len() as u32).to_le_bytes());
    out.extend_from_slice(&(maps.anml_stems.len() as u32).to_le_bytes());
    for (&h64, &idx) in &maps.veh_map {
        out.extend_from_slice(&h64.to_le_bytes());
        out.extend_from_slice(&(idx as u32).to_le_bytes());
    }
    for (&h32, &idx) in &maps.wpn_map {
        out.extend_from_slice(&h32.to_le_bytes());
        out.extend_from_slice(&(idx as u32).to_le_bytes());
    }
    for (stem, idx) in &maps.anml_stems {
        let sb = stem.as_bytes();
        let slen = sb.len().min(u16::MAX as usize);
        out.extend_from_slice(&(slen as u16).to_le_bytes());
        out.extend_from_slice(&sb[..slen]);
        out.extend_from_slice(&(*idx as u32).to_le_bytes());
    }
    let _ = std::fs::write(path, &out);
}

fn strip_animal_model_stem(model: &str) -> String {
    let lo = model.trim().to_ascii_lowercase();
    let mut s = lo.as_str();
    let b = s.as_bytes();
    if b.len() > 4 && b[0] == b'c' && b[1] == b'r' && b[2].is_ascii_alphabetic() && b[3] == b'_' {
        s = &s[4..];
    }
    // Strip trailing variant digits (`_00`, `_01`) and optional sex suffix (`_m`, `_f`).
    loop {
        if let Some((head, tail)) = s.rsplit_once('_')
            && !tail.is_empty()
            && tail.bytes().all(|c| c.is_ascii_digit())
        {
            s = head;
            continue;
        }
        break;
    }
    if let Some((head, tail)) = s.rsplit_once('_')
        && (tail == "m" || tail == "f")
    {
        s = head;
    }
    s.to_owned()
}

fn strip_generic_suffixes(stem: &str) -> String {
    let parts: Vec<&str> = stem
        .split('_')
        .filter(|p| !matches!(*p, "generic" | "standard" | "male" | "female"))
        .collect();
    if parts.is_empty() {
        stem.to_owned()
    } else {
        parts.join("_")
    }
}

fn compact_alnum(s: &str) -> String {
    s.bytes()
        .filter(|b| b.is_ascii_alphanumeric())
        .map(|b| b.to_ascii_lowercase() as char)
        .collect()
}

fn sorted_letters(s: &str) -> String {
    let mut chars: Vec<u8> = s
        .bytes()
        .filter(|b| b.is_ascii_alphanumeric())
        .map(|b| b.to_ascii_lowercase())
        .collect();
    chars.sort_unstable();
    String::from_utf8(chars).unwrap_or_default()
}

fn clean_display_words(display_name: &str) -> Vec<String> {
    let mut out = Vec::new();
    let mut cur = String::new();
    for ch in display_name.chars() {
        if ch.is_ascii_alphanumeric() {
            cur.push(ch.to_ascii_lowercase());
        } else if !cur.is_empty() {
            if cur != "f" && cur != "m" && !cur.bytes().all(|b| b.is_ascii_digit()) {
                out.push(std::mem::take(&mut cur));
            } else {
                cur.clear();
            }
        }
    }
    if !cur.is_empty() && cur != "f" && cur != "m" && !cur.bytes().all(|b| b.is_ascii_digit()) {
        out.push(cur);
    }
    out
}

/// Maps every animal ped `(hash64 -> ttpf_idx)` loaded from external `names.json` against the
/// live `GRID_SML_L_ANML_*` compendium tokens from `data.rpf` + `ttdb_ui.ttpf` with zero hardcoded names!
fn build_animal_hash_map(anml_stems: &[(String, usize)]) -> HashMap<u64, usize> {
    if anml_stems.is_empty() {
        return HashMap::new();
    }
    let mut by_exact: HashMap<&str, usize> = HashMap::with_capacity(anml_stems.len());
    let mut by_base: HashMap<String, usize> = HashMap::with_capacity(anml_stems.len());
    let mut by_compact: HashMap<String, usize> = HashMap::with_capacity(anml_stems.len());
    let mut by_anagram: HashMap<String, Vec<(&str, usize)>> = HashMap::with_capacity(anml_stems.len());
    let mut stem_words: Vec<(&str, Vec<&str>, usize)> = Vec::with_capacity(anml_stems.len());

    for (stem, idx) in anml_stems {
        by_exact.entry(stem.as_str()).or_insert(*idx);
        let base = strip_generic_suffixes(stem);
        by_base.entry(base.clone()).or_insert(*idx);
        by_compact.entry(compact_alnum(stem)).or_insert(*idx);
        by_compact.entry(compact_alnum(&base)).or_insert(*idx);
        by_anagram
            .entry(sorted_letters(stem))
            .or_default()
            .push((stem.as_str(), *idx));
        let base_ana = sorted_letters(&base);
        by_anagram
            .entry(base_ana)
            .or_default()
            .push((stem.as_str(), *idx));
        stem_words.push((stem.as_str(), stem.split('_').collect(), *idx));
    }

    let pick_anagram = |key: &str, species: &str| -> Option<usize> {
        let bucket = by_anagram.get(key)?;
        if bucket.len() == 1 {
            return Some(bucket[0].1);
        }
        bucket
            .iter()
            .find(|(st, _)| st.starts_with(species))
            .or_else(|| bucket.first())
            .map(|(_, idx)| *idx)
    };

    let mut map = HashMap::new();
    for (h64, info) in crate::m0_trainer_engine::names::peds() {
        if h64 == 0 || info.category != crate::m0_trainer_engine::names::PedCatalogCategory::Animal {
            continue;
        }
        let m_stem = strip_animal_model_stem(&info.model);
        let m_base = strip_generic_suffixes(&m_stem);
        let species = m_stem.split('_').next().unwrap_or("");
        let name_words = clean_display_words(&info.name);

        // Pass 1: Exact stem or suffix-normalized exact stem (e.g. tiger_bengal -> tiger_bengal).
        if let Some(&idx) = by_exact
            .get(m_stem.as_str())
            .or_else(|| by_exact.get(m_base.as_str()))
            .or_else(|| by_base.get(&m_base))
        {
            map.insert(h64, idx);
            continue;
        }

        // Pass 2: Underscore-stripped exact match (e.g. snake_coraleastern -> snake_coral_eastern).
        if let Some(&idx) = by_compact
            .get(&compact_alnum(&m_stem))
            .or_else(|| by_compact.get(&compact_alnum(&m_base)))
        {
            map.insert(h64, idx);
            continue;
        }

        // Pass 3: Sorted-letter anagram match (catches Rockstar inverted-adjective model names
        // such as bear_blackamerican <-> bear_americanblack, hawk_shoulderedred <-> hawk_redshouldered,
        // bear_polar <-> polarbear, panther_legendary <-> legendary_panther!).
        let name_joined = name_words.concat();
        let mut matched = pick_anagram(&sorted_letters(&m_stem), species)
            .or_else(|| pick_anagram(&sorted_letters(&m_base), species))
            .or_else(|| {
                (!name_joined.is_empty())
                    .then(|| pick_anagram(&sorted_letters(&name_joined), species))
                    .flatten()
            });
        if matched.is_none() && !m_base.is_empty() {
            let with_male = format!("{m_base}_male");
            matched = pick_anagram(&sorted_letters(&with_male), species);
        }
        if let Some(idx) = matched {
            map.insert(h64, idx);
            continue;
        }

        // Pass 4: Species-locked token/subword overlap (e.g. panther_black -> black_panther_leonida,
        // shark_hammerheadgreat -> shark_hammerhead, whale_orca -> orca, carp_koi -> koi).
        let m_segs: Vec<&str> = m_stem.split('_').collect();
        let mut best: Option<(i32, usize)> = None;
        for (tok_stem, tok_segs, idx) in &stem_words {
            let has_species = !species.is_empty()
                && (tok_segs.contains(&species)
                    || *tok_stem == species
                    || (species.len() >= 4 && tok_stem.contains(species)));
            let tok_is_m_seg = tok_segs.len() == 1
                && tok_stem.len() >= 3
                && m_segs.iter().any(|s| *s == *tok_stem);
            if !has_species && !tok_is_m_seg {
                continue;
            }
            let mut score: i32 = if has_species { 80 } else { 75 };
            if !species.is_empty() && tok_segs.first() == Some(&species) {
                score += 15;
            }
            // Count matching modifier words from display name & model segments.
            let mut mod_hits = 0i32;
            for w in &name_words {
                if w == species || w.len() < 3 || matches!(w.as_str(), "common" | "generic") {
                    continue;
                }
                if tok_stem.contains(w.as_str()) {
                    mod_hits += 1;
                }
            }
            score += mod_hits * 35;
            // Also check if rest of model stem starts with or contains a non-species token segment.
            let mut extra_tok_pen = 0i32;
            for &ts in tok_segs {
                if ts == species || matches!(ts, "generic" | "male" | "female" | "common") {
                    continue;
                }
                if m_stem.contains(ts) || name_words.iter().any(|w| w.contains(ts) || ts.contains(w.as_str())) {
                    score += 20;
                } else {
                    extra_tok_pen += 8;
                }
            }
            score -= extra_tok_pen;
            if score >= 90 && best.is_none_or(|(bs, _)| score > bs) {
                best = Some((score, *idx));
            }
        }
        if let Some((_, idx)) = best {
            map.insert(h64, idx);
        }
    }
    map
}

#[derive(Default)]
struct ScannedCompendiumTokens {
    veh_tokens: Vec<String>,
    wpn_grid_tokens: Vec<String>,
    wpn_spec_tokens: Vec<String>,
    /// Direct `(weaponspec_lower, grid_sml_l_wpn_lower)` pairs found adjacent in RBF0 records.
    wpn_pairs: Vec<(String, String)>,
    anml_tokens: Vec<String>,
}

/// Scans `data.rpf` once for `GRID_SML_L_VEH_*`, `(weaponspec_*, GRID_SML_L_WPN_*)`, and
/// `GRID_SML_L_ANML_*` compendium tokens and maps every vehicle (`hash64`), weapon (`hash32`),
/// and wildlife species to its exact `ttdb_ui.ttpf` texture index.
fn build_catalog_thumb_maps(game_root: &Path, ttpf: &TtpfIndex) -> CatalogMaps {
    let data_rpf = game_root.join("data.rpf");
    let data_len = std::fs::metadata(&data_rpf).map(|m| m.len()).unwrap_or(0);
    if data_len == 0 {
        return CatalogMaps {
            veh_map: HashMap::new(),
            wpn_map: HashMap::new(),
            anml_stems: Vec::new(),
        };
    }
    let cache_path = cache_file_path();
    if let Some(cached) = load_map_cache_v3(&cache_path, data_len, ttpf.file_len)
        && !cached.veh_map.is_empty()
        && !cached.wpn_map.is_empty()
        && !cached.anml_stems.is_empty()
    {
        return cached;
    }

    let mut scanned = ScannedCompendiumTokens::default();
    // Fast targeted scan of the RBF0 UI compendium window (~24 MB) first; falls back to full scan if moved.
    let windows: &[(u64, u64)] = &[(0x11D0_0000, 0x1340_0000), (0, data_len)];
    for &(win_start, win_end) in windows {
        if win_start >= data_len {
            continue;
        }
        let end = win_end.min(data_len);
        scan_data_rpf_compendium(&data_rpf, win_start, end, &mut scanned);
        if scanned.veh_tokens.len() >= 100
            && !scanned.wpn_grid_tokens.is_empty()
            && !scanned.anml_tokens.is_empty()
        {
            break;
        }
    }

    // --- 1. Vehicle Map (hash64 -> ttpf_idx) ---
    scanned.veh_tokens.sort();
    scanned.veh_tokens.dedup();
    let mut veh_exact: HashMap<u64, usize> = HashMap::new();
    let mut veh_prefix: HashMap<u64, usize> = HashMap::new();
    for lower in &scanned.veh_tokens {
        let ui_key = murmur3_x64_128_h1(lower.as_bytes());
        let Some(ttpf_idx) = ttpf.find_by_key(ui_key) else {
            continue;
        };
        let Some(rest) = lower.strip_prefix("grid_sml_l_veh_") else {
            continue;
        };
        if rest.is_empty() {
            continue;
        }
        let exact_h = murmur3_x64_128_h1(rest.as_bytes());
        veh_exact.entry(exact_h).or_insert(ttpf_idx);
        if let Some((pfx, _)) = rest.split_once('_')
            && !pfx.is_empty()
        {
            let pfx_h = murmur3_x64_128_h1(pfx.as_bytes());
            veh_prefix.entry(pfx_h).or_insert(ttpf_idx);
        }
    }
    let mut veh_map = veh_prefix;
    for (k, v) in veh_exact {
        veh_map.insert(k, v);
    }

    // --- 2. Weapon Map (hash32 = joaat("weaponspec_*") -> ttpf_idx) ---
    let mut wpn_map: HashMap<u32, usize> = HashMap::new();

    for (spec_l, grid_l) in &scanned.wpn_pairs {
        if let Some(ttpf_idx) = ttpf.find_by_key(murmur3_x64_128_h1(grid_l.as_bytes())) {
            wpn_map.entry(joaat_lower(spec_l)).or_insert(ttpf_idx);
        }
    }

    scanned.wpn_grid_tokens.sort();
    scanned.wpn_grid_tokens.dedup();
    for grid_l in &scanned.wpn_grid_tokens {
        let Some(ttpf_idx) = ttpf.find_by_key(murmur3_x64_128_h1(grid_l.as_bytes())) else {
            continue;
        };
        let Some(rest) = grid_l.strip_prefix("grid_sml_l_wpn_") else {
            continue;
        };
        if let Some(uniq_rest) = rest.strip_prefix("unique_") {
            let parts: Vec<&str> = uniq_rest.split('_').collect();
            if parts.len() >= 3 {
                let base3 = format!("weaponspec_{}_{}_{}", parts[0], parts[1], parts[2]);
                wpn_map.entry(joaat_lower(&base3)).or_insert(ttpf_idx);
            }
            continue;
        }
        if rest.starts_with("bonus_") || rest.is_empty() {
            continue;
        }
        let direct = format!("weaponspec_{rest}");
        wpn_map.entry(joaat_lower(&direct)).or_insert(ttpf_idx);
        if !rest.ends_with("_default") {
            let def = format!("weaponspec_{rest}_default");
            wpn_map.entry(joaat_lower(&def)).or_insert(ttpf_idx);
        }
    }

    scanned.wpn_spec_tokens.sort();
    scanned.wpn_spec_tokens.dedup();
    for spec_l in &scanned.wpn_spec_tokens {
        if spec_l.ends_with("_desc") {
            continue;
        }
        let h32 = joaat_lower(spec_l);
        if !wpn_map.contains_key(&h32)
            && let Some(ttpf_idx) = ttpf.find_by_key(murmur3_x64_128_h1(spec_l.as_bytes()))
        {
            wpn_map.insert(h32, ttpf_idx);
        }
    }

    // --- 3. Animal Compendium Stems (GRID_SML_L_ANML_<stem> -> ttpf_idx) ---
    scanned.anml_tokens.sort();
    scanned.anml_tokens.dedup();
    let mut anml_stems = Vec::with_capacity(scanned.anml_tokens.len());
    for lower in &scanned.anml_tokens {
        let Some(stem) = lower.strip_prefix("grid_sml_l_anml_") else {
            continue;
        };
        if stem.is_empty() {
            continue;
        }
        if let Some(ttpf_idx) = ttpf.find_by_key(murmur3_x64_128_h1(lower.as_bytes())) {
            anml_stems.push((stem.to_owned(), ttpf_idx));
        }
    }

    let maps = CatalogMaps {
        veh_map,
        wpn_map,
        anml_stems,
    };
    if !maps.veh_map.is_empty() || !maps.wpn_map.is_empty() || !maps.anml_stems.is_empty() {
        save_map_cache_v3(&cache_path, data_len, ttpf.file_len, &maps);
    }
    maps
}

fn read_ident_at(buf: &[u8], start: usize) -> Option<(String, usize)> {
    let mut end = start;
    while end < buf.len() && (buf[end].is_ascii_alphanumeric() || buf[end] == b'_') {
        end += 1;
    }
    if end <= start {
        return None;
    }
    std::str::from_utf8(&buf[start..end])
        .ok()
        .map(|s| (s.to_ascii_lowercase(), end))
}

fn extract_compendium_tokens(buf: &[u8], out: &mut ScannedCompendiumTokens) {
    let veh_needle = b"GRID_SML_L_VEH_";
    let wpn_needle = b"GRID_SML_L_WPN_";
    let anml_needle = b"GRID_SML_L_ANML_";
    let spec_needle_lo = b"weaponspec_";

    // 1. Scan for GRID_SML_L_VEH_
    let mut scan = 0usize;
    while scan + veh_needle.len() < buf.len() {
        if let Some(rel) = buf[scan..]
            .windows(veh_needle.len())
            .position(|w| w == veh_needle)
        {
            let start = scan + rel;
            if let Some((tok, end)) = read_ident_at(buf, start) {
                if tok.len() > veh_needle.len() {
                    out.veh_tokens.push(tok);
                }
                scan = end;
            } else {
                scan = start + veh_needle.len();
            }
        } else {
            break;
        }
    }

    // 2. Scan for GRID_SML_L_WPN_
    let mut wpn_grid_positions: Vec<(usize, String)> = Vec::new();
    scan = 0;
    while scan + wpn_needle.len() < buf.len() {
        if let Some(rel) = buf[scan..]
            .windows(wpn_needle.len())
            .position(|w| w == wpn_needle)
        {
            let start = scan + rel;
            if let Some((tok, end)) = read_ident_at(buf, start) {
                if tok.len() > wpn_needle.len() {
                    wpn_grid_positions.push((start, tok.clone()));
                    out.wpn_grid_tokens.push(tok);
                }
                scan = end;
            } else {
                scan = start + wpn_needle.len();
            }
        } else {
            break;
        }
    }

    // 3. Scan for weaponspec_* (lowercase identifier in RBF0) and pair with nearest following GRID_SML_L_WPN_*
    scan = 0;
    while scan + spec_needle_lo.len() < buf.len() {
        if let Some(rel) = buf[scan..]
            .windows(spec_needle_lo.len())
            .position(|w| w == spec_needle_lo)
        {
            let start = scan + rel;
            if let Some((spec_tok, end)) = read_ident_at(buf, start) {
                if spec_tok.len() > spec_needle_lo.len() && !spec_tok.ends_with("_desc") {
                    out.wpn_spec_tokens.push(spec_tok.clone());
                    // Pair with the first GRID_SML_L_WPN_* appearing within 280 bytes after weaponspec_*
                    if let Some((_, grid_tok)) = wpn_grid_positions
                        .iter()
                        .find(|(gp, _)| *gp > end && (*gp - end) <= 280)
                    {
                        out.wpn_pairs.push((spec_tok, grid_tok.clone()));
                    }
                }
                scan = end;
            } else {
                scan = start + spec_needle_lo.len();
            }
        } else {
            break;
        }
    }

    // 4. Scan for GRID_SML_L_ANML_ (255 official GTA VI wildlife compendium studio renders!)
    scan = 0;
    while scan + anml_needle.len() < buf.len() {
        if let Some(rel) = buf[scan..]
            .windows(anml_needle.len())
            .position(|w| w == anml_needle)
        {
            let start = scan + rel;
            if let Some((tok, end)) = read_ident_at(buf, start) {
                if tok.len() > anml_needle.len() {
                    out.anml_tokens.push(tok);
                }
                scan = end;
            } else {
                scan = start + anml_needle.len();
            }
        } else {
            break;
        }
    }
}

fn scan_data_rpf_compendium(
    path: &Path,
    start: u64,
    end: u64,
    out: &mut ScannedCompendiumTokens,
) {
    let Ok(mut f) = File::open(path) else {
        return;
    };
    let len = (end - start) as usize;
    if len < 64 {
        return;
    }
    if f.seek(SeekFrom::Start(start)).is_err() {
        return;
    }
    let mut raw = vec![0u8; len];
    if f.read_exact(&mut raw).is_err() {
        return;
    }

    let mut pos = 0usize;
    let mut decomp = vec![0u8; 131_072];
    let mut carry = Vec::<u8>::new();

    while pos + 2 < raw.len() {
        if raw[pos] != 0x78 || !matches!(raw[pos + 1], 0x01 | 0x5E | 0x9C | 0xDA) {
            pos += 1;
            continue;
        }
        let slice_end = (pos + 131_072).min(raw.len());
        let (inflated, rc) = zlib_rs::decompress_slice(
            &mut decomp,
            &raw[pos..slice_end],
            zlib_rs::InflateConfig::default(),
        );
        if rc == zlib_rs::ReturnCode::Ok && inflated.len() >= 64 {
            let mut combined = Vec::with_capacity(carry.len() + inflated.len());
            combined.extend_from_slice(&carry);
            combined.extend_from_slice(inflated);

            extract_compendium_tokens(&combined, out);

            if inflated.len() == 65_536 {
                let tail_keep = inflated.len().min(320);
                carry.clear();
                carry.extend_from_slice(&inflated[inflated.len() - tail_keep..]);
            } else {
                carry.clear();
            }
            pos += 2;
        } else {
            pos += 1;
        }
    }
}

struct PreviewStore {
    ready: bool,
    mapped_veh_count: usize,
    mapped_wpn_count: usize,
    mapped_anml_count: usize,
    ttpf: Option<TtpfIndex>,
    bc_tables: Option<bcpack::Tables>,
    veh_map: HashMap<u64, usize>,
    wpn_map: HashMap<u32, usize>,
    anml_stems: Vec<(String, usize)>,
    anml_map: HashMap<u64, usize>,
    lru_order: VecDeque<PreviewKey>,
    cache: HashMap<PreviewKey, Option<Arc<VehThumb>>>,
}

impl Default for PreviewStore {
    fn default() -> Self {
        Self {
            ready: false,
            mapped_veh_count: 0,
            mapped_wpn_count: 0,
            mapped_anml_count: 0,
            ttpf: None,
            bc_tables: None,
            veh_map: HashMap::new(),
            wpn_map: HashMap::new(),
            anml_stems: Vec::new(),
            anml_map: HashMap::new(),
            lru_order: VecDeque::new(),
            cache: HashMap::new(),
        }
    }
}

const WANT_NONE: u8 = 0;
const WANT_VEH: u8 = 1;
const WANT_WPN: u8 = 2;
const WANT_ANML: u8 = 3;

struct PreviewWorker {
    store: Mutex<PreviewStore>,
    wanted_kind: AtomicU8,
    wanted_veh: AtomicU64,
    wanted_wpn: AtomicU32,
    wanted_anml: AtomicU64,
    wake: (Mutex<u64>, Condvar),
    newly_ready: AtomicBool,
    started: AtomicBool,
    stop: AtomicBool,
}

static WORKER: OnceLock<PreviewWorker> = OnceLock::new();

fn worker() -> &'static PreviewWorker {
    WORKER.get_or_init(|| PreviewWorker {
        store: Mutex::new(PreviewStore::default()),
        wanted_kind: AtomicU8::new(WANT_NONE),
        wanted_veh: AtomicU64::new(0),
        wanted_wpn: AtomicU32::new(0),
        wanted_anml: AtomicU64::new(0),
        wake: (Mutex::new(0), Condvar::new()),
        newly_ready: AtomicBool::new(false),
        started: AtomicBool::new(false),
        stop: AtomicBool::new(false),
    })
}

fn current_wanted(w: &PreviewWorker) -> Option<PreviewKey> {
    match w.wanted_kind.load(Ordering::Acquire) {
        WANT_VEH => {
            let h = w.wanted_veh.load(Ordering::Acquire);
            (h != 0).then_some(PreviewKey::Vehicle(h))
        }
        WANT_WPN => {
            let h = w.wanted_wpn.load(Ordering::Acquire);
            (h != 0).then_some(PreviewKey::Weapon(h))
        }
        WANT_ANML => {
            let h = w.wanted_anml.load(Ordering::Acquire);
            (h != 0).then_some(PreviewKey::Animal(h))
        }
        _ => None,
    }
}

fn ensure_animal_map_synced(st: &mut PreviewStore) {
    if st.anml_map.is_empty() && !st.anml_stems.is_empty() {
        let mapped = build_animal_hash_map(&st.anml_stems);
        if !mapped.is_empty() {
            st.mapped_anml_count = mapped.len();
            st.anml_map = mapped;
        }
    }
}

fn ensure_index_loaded(st: &mut PreviewStore) {
    if st.ready {
        ensure_animal_map_synced(st);
        return;
    }
    st.ready = true;
    let Some(root) = resolve_game_root() else {
        return;
    };
    let ttpf_path = root
        .join("data")
        .join("ttdb")
        .join("ui")
        .join("ttdb_ui.ttpf");
    let Some(ttpf) = TtpfIndex::open(&ttpf_path) else {
        return;
    };
    let bc_tables = bcpack::Tables::builtin().ok();
    let maps = build_catalog_thumb_maps(&root, &ttpf);
    let anml_map = build_animal_hash_map(&maps.anml_stems);
    st.mapped_veh_count = maps.veh_map.len();
    st.mapped_wpn_count = maps.wpn_map.len();
    st.mapped_anml_count = if anml_map.is_empty() {
        maps.anml_stems.len()
    } else {
        anml_map.len()
    };
    st.ttpf = Some(ttpf);
    st.bc_tables = bc_tables;
    st.veh_map = maps.veh_map;
    st.wpn_map = maps.wpn_map;
    st.anml_stems = maps.anml_stems;
    st.anml_map = anml_map;
}

/// Starts the asynchronous vehicle & weapon thumbnail worker (idempotent, ~0ms on caller thread).
pub fn init() {
    let w = worker();
    if !w.started.swap(true, Ordering::AcqRel) {
        let _ = std::thread::Builder::new()
            .name("m0-catalog-preview".into())
            .spawn(worker_loop);
    }
}

pub fn shutdown() {
    let w = worker();
    w.stop.store(true, Ordering::Release);
    let (lock, cv) = &w.wake;
    if let Ok(mut seq) = lock.lock() {
        *seq = seq.wrapping_add(1);
        cv.notify_all();
    }
}

fn worker_loop() {
    let w = worker();
    // Eagerly parse the tiny 320 KB TTPF index & cached catalog maps on the background thread!
    {
        let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
        ensure_index_loaded(&mut st);
    }
    w.newly_ready.store(true, Ordering::Release);

    let mut seen_seq = 0u64;
    while !w.stop.load(Ordering::Acquire) {
        if let Some(key) = current_wanted(w) {
            let need_decode = {
                let st = w.store.lock().unwrap_or_else(|e| e.into_inner());
                !st.cache.contains_key(&key)
            };
            if need_decode {
                let decoded = {
                    let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
                    if matches!(key, PreviewKey::Animal(_)) {
                        ensure_animal_map_synced(&mut st);
                    }
                    let idx_opt = match key {
                        PreviewKey::Vehicle(h64) => st.veh_map.get(&h64).copied(),
                        PreviewKey::Weapon(h32) => st.wpn_map.get(&h32).copied(),
                        PreviewKey::Animal(h64) => st.anml_map.get(&h64).copied(),
                    };
                    if let (Some(ttpf), Some(bc), Some(idx)) =
                        (st.ttpf.as_ref(), st.bc_tables.as_ref(), idx_opt)
                    {
                        ttpf.decode_thumbnail(idx, bc).map(Arc::new)
                    } else {
                        None
                    }
                };
                let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
                if st.cache.len() >= LRU_CAPACITY
                    && let Some(old) = st.lru_order.pop_front()
                {
                    st.cache.remove(&old);
                }
                st.cache.insert(key, decoded);
                st.lru_order.push_back(key);
                w.newly_ready.store(true, Ordering::Release);
            }
            if current_wanted(w) != Some(key) {
                continue;
            }
        }

        let (lock, cv) = &w.wake;
        let mut seq = lock.lock().unwrap_or_else(|e| e.into_inner());
        while *seq == seen_seq && !w.stop.load(Ordering::Acquire) {
            seq = cv.wait(seq).unwrap_or_else(|e| e.into_inner());
        }
        seen_seq = *seq;
    }
}

fn wake_worker(w: &PreviewWorker) {
    let (lock, cv) = &w.wake;
    if let Ok(mut seq) = lock.lock() {
        *seq = seq.wrapping_add(1);
        cv.notify_one();
    }
}

/// Non-blocking request to load the official GTA VI showroom image for vehicle `hash64`.
pub fn request_vehicle(hash64: u64) {
    init();
    let w = worker();
    if hash64 == 0 {
        w.wanted_kind.store(WANT_NONE, Ordering::Release);
        w.wanted_veh.store(0, Ordering::Release);
        return;
    }
    let prev_k = w.wanted_kind.swap(WANT_VEH, Ordering::AcqRel);
    let prev_h = w.wanted_veh.swap(hash64, Ordering::AcqRel);
    if prev_k != WANT_VEH || prev_h != hash64 {
        wake_worker(w);
    }
}

/// Non-blocking request to load the official GTA VI armory image for weapon `hash32`.
pub fn request_weapon(hash32: u32) {
    init();
    let w = worker();
    if hash32 == 0 {
        w.wanted_kind.store(WANT_NONE, Ordering::Release);
        w.wanted_wpn.store(0, Ordering::Release);
        return;
    }
    let prev_k = w.wanted_kind.swap(WANT_WPN, Ordering::AcqRel);
    let prev_h = w.wanted_wpn.swap(hash32, Ordering::AcqRel);
    if prev_k != WANT_WPN || prev_h != hash32 {
        wake_worker(w);
    }
}

/// Non-blocking request to load the official GTA VI wildlife image for animal ped `hash64`.
pub fn request_animal(hash64: u64) {
    init();
    let w = worker();
    if hash64 == 0 {
        w.wanted_kind.store(WANT_NONE, Ordering::Release);
        w.wanted_anml.store(0, Ordering::Release);
        return;
    }
    let prev_k = w.wanted_kind.swap(WANT_ANML, Ordering::AcqRel);
    let prev_h = w.wanted_anml.swap(hash64, Ordering::AcqRel);
    if prev_k != WANT_ANML || prev_h != hash64 {
        wake_worker(w);
    }
}

/// Clears any pending preview request (e.g., when menu closes or leaves spawner/weapons/animals).
pub fn clear_request() {
    let w = worker();
    w.wanted_kind.store(WANT_NONE, Ordering::Release);
    w.wanted_veh.store(0, Ordering::Release);
    w.wanted_wpn.store(0, Ordering::Release);
    w.wanted_anml.store(0, Ordering::Release);
}

fn get_cached_key(key: PreviewKey) -> PreviewLookup {
    let w = worker();
    let Ok(mut st) = w.store.try_lock() else {
        return PreviewLookup::Loading;
    };
    if !st.ready {
        return PreviewLookup::Loading;
    }
    if matches!(key, PreviewKey::Animal(_)) {
        ensure_animal_map_synced(&mut st);
    }
    if let Some(entry) = st.cache.get(&key) {
        return match entry {
            Some(arc) => PreviewLookup::Ready(Arc::clone(arc)),
            None => PreviewLookup::Unavailable,
        };
    }
    let known = match key {
        PreviewKey::Vehicle(h64) => st.veh_map.contains_key(&h64),
        PreviewKey::Weapon(h32) => st.wpn_map.contains_key(&h32),
        PreviewKey::Animal(h64) => st.anml_map.contains_key(&h64),
    };
    if known {
        PreviewLookup::Loading
    } else {
        PreviewLookup::Unavailable
    }
}

/// Non-blocking cache query for vehicles used directly inside `render.rs` (zero disk I/O!).
pub fn get_cached(hash64: u64) -> PreviewLookup {
    if hash64 == 0 {
        return PreviewLookup::Unavailable;
    }
    get_cached_key(PreviewKey::Vehicle(hash64))
}

/// Non-blocking cache query for weapons used directly inside `render.rs` (zero disk I/O!).
pub fn get_cached_weapon(hash32: u32) -> PreviewLookup {
    if hash32 == 0 {
        return PreviewLookup::Unavailable;
    }
    get_cached_key(PreviewKey::Weapon(hash32))
}

/// Non-blocking cache query for animals used directly inside `render.rs` (zero disk I/O!).
pub fn get_cached_animal(hash64: u64) -> PreviewLookup {
    if hash64 == 0 {
        return PreviewLookup::Unavailable;
    }
    get_cached_key(PreviewKey::Animal(hash64))
}

#[inline]
pub fn take_newly_ready() -> bool {
    worker().newly_ready.swap(false, Ordering::AcqRel)
}

pub fn mapped_vehicle_count() -> usize {
    let w = worker();
    w.store
        .try_lock()
        .map(|s| s.mapped_veh_count)
        .unwrap_or(0)
}

pub fn mapped_weapon_count() -> usize {
    let w = worker();
    w.store
        .try_lock()
        .map(|s| s.mapped_wpn_count)
        .unwrap_or(0)
}

pub fn mapped_animal_count() -> usize {
    let w = worker();
    w.store
        .try_lock()
        .map(|mut s| {
            ensure_animal_map_synced(&mut s);
            s.mapped_anml_count
        })
        .unwrap_or(0)
}

/// Returns all mapped showroom vehicle hashes (for offline/pre-world browsing).
pub fn mapped_vehicle_hashes() -> Vec<u64> {
    let w = worker();
    let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
    ensure_index_loaded(&mut st);
    let mut keys: Vec<u64> = st.veh_map.keys().copied().collect();
    keys.sort_unstable();
    keys
}

/// Returns all mapped armory weapon hashes (for offline/pre-world browsing).
pub fn mapped_weapon_hashes() -> Vec<u32> {
    let w = worker();
    let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
    ensure_index_loaded(&mut st);
    let mut keys: Vec<u32> = st.wpn_map.keys().copied().collect();
    keys.sort_unstable();
    keys
}

/// Chiev VI: all mapped animal hashes (the same way as the two above).
pub fn mapped_animal_hashes() -> Vec<u64> {
    let w = worker();
    let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
    ensure_index_loaded(&mut st);
    let mut keys: Vec<u64> = st.anml_map.keys().copied().collect();
    keys.sort_unstable();
    keys
}

/// Synchronous vehicle decode for headless snapshots & unit tests.
pub fn decode_sync(hash64: u64) -> Option<Arc<VehThumb>> {
    decode_key_sync(PreviewKey::Vehicle(hash64))
}

/// Synchronous weapon decode for headless snapshots & unit tests.
pub fn decode_weapon_sync(hash32: u32) -> Option<Arc<VehThumb>> {
    decode_key_sync(PreviewKey::Weapon(hash32))
}

/// Synchronous animal decode for headless snapshots & unit tests.
pub fn decode_animal_sync(hash64: u64) -> Option<Arc<VehThumb>> {
    decode_key_sync(PreviewKey::Animal(hash64))
}

/// MaluX Menu 2026-12-22: any texture of the interface file, by its key.
pub fn decode_texture_sync(key: u64) -> Option<VehThumb> {
    let mut st = worker().store.lock().unwrap_or_else(|e| e.into_inner());
    ensure_index_loaded(&mut st);
    let t = st.ttpf.as_ref()?;
    t.decode_thumbnail(t.find_by_key(key)?, st.bc_tables.as_ref()?)
}

fn decode_key_sync(key: PreviewKey) -> Option<Arc<VehThumb>> {
    let w = worker();
    let mut st = w.store.lock().unwrap_or_else(|e| e.into_inner());
    ensure_index_loaded(&mut st);
    if let Some(existing) = st.cache.get(&key) {
        return existing.clone();
    }
    let idx = match key {
        PreviewKey::Vehicle(h64) => *st.veh_map.get(&h64)?,
        PreviewKey::Weapon(h32) => *st.wpn_map.get(&h32)?,
        PreviewKey::Animal(h64) => *st.anml_map.get(&h64)?,
    };
    let thumb = st
        .ttpf
        .as_ref()?
        .decode_thumbnail(idx, st.bc_tables.as_ref()?)
        .map(Arc::new)?;
    st.cache.insert(key, Some(Arc::clone(&thumb)));
    st.lru_order.push_back(key);
    Some(thumb)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn murmur3_and_joaat_match_rage9_known_vehicle_and_weapon_keys() {
        // Verified against GTA VI 1.0.2.1 ttdb_ui.ttpf & names.json:
        assert_eq!(
            murmur3_x64_128_h1(b"grid_sml_l_veh_astron_amb_pinkypink_preset1"),
            0x920a_00e2_1c07_4470
        );
        assert_eq!(
            murmur3_x64_128_h1(b"grid_sml_l_veh_airbus"),
            0x9153_4a0c_b8d2_b283
        );
        assert_eq!(
            murmur3_x64_128_h1(b"grid_sml_l_veh_astron"),
            0x2576_316e_a732_fe1f
        );
        // Verified GTA VI 1.0.2.1 weapon spec hashes:
        assert_eq!(joaat_lower("weaponspec_pistol_polymer_default"), 0x5875_b5dc);
        assert_eq!(joaat_lower("weaponspec_autorifle_assault_default"), 0x5dd5_e66d);
        assert_eq!(joaat_lower("weaponspec_launched_rpg_default"), 0x1fef_3cbd);
    }

    #[test]
    fn decodes_live_gta6_vehicle_and_weapon_renders() {
        if resolve_game_root().is_none() {
            return;
        }
        // 1) Pfister Astron (ZLIB BC7 vehicle)
        let astron_h = murmur3_x64_128_h1(b"astron");
        let t1 = decode_sync(astron_h).expect("decode Astron from ttdb_ui.ttpf");
        assert_eq!((t1.w, t1.h), (THUMB_W, THUMB_H));
        assert_eq!((t1.src_w, t1.src_h), (512, 256));
        assert!(t1.pixels.iter().any(|&p| (p >> 24) == 0xFF));

        // 2) Grotti Carbonizzare (BCPack BC7 vehicle!)
        let carbo_h = murmur3_x64_128_h1(b"carbonizzare");
        let t2 = decode_sync(carbo_h).expect("decode BCPack BC7 Carbonizzare from ttdb_ui.ttpf");
        assert_eq!((t2.w, t2.h), (THUMB_W, THUMB_H));
        assert_eq!(t2.fmt_tag, "BC7");
        assert!(t2.pixels.iter().any(|&p| (p & 0x00FF_FFFF) != 0));

        // 3) Klose K17 pistol (live weapon render from ttdb_ui.ttpf!)
        let k17_h = joaat_lower("weaponspec_pistol_polymer_default");
        let tw1 = decode_weapon_sync(k17_h).expect("decode Klose K17 from ttdb_ui.ttpf");
        assert_eq!((tw1.w, tw1.h), (THUMB_W, THUMB_H));
        assert_eq!((tw1.src_w, tw1.src_h), (512, 256));
        assert!(tw1.pixels.iter().any(|&p| (p & 0x00FF_FFFF) != 0));

        // 4) Kozlov KZ-59 assault rifle (live weapon render from ttdb_ui.ttpf!)
        let ak_h = joaat_lower("weaponspec_autorifle_assault_default");
        let tw2 = decode_weapon_sync(ak_h).expect("decode Kozlov KZ-59 from ttdb_ui.ttpf");
        assert_eq!((tw2.w, tw2.h), (THUMB_W, THUMB_H));
        assert_eq!((tw2.src_w, tw2.src_h), (512, 256));
        assert!(tw2.pixels.iter().any(|&p| (p & 0x00FF_FFFF) != 0));

        // 5) Live GTA VI wildlife renders from ttdb_ui.ttpf (Bengal Tiger + inverted-name species!)
        let assets_dir = PathBuf::from(env!("CARGO_MANIFEST_DIR"))
            .join("assets")
            .join("trainer");
        let _ = crate::m0_trainer_engine::names::reload(&assets_dir);
        let mapped_animals = mapped_animal_count();
        assert!(
            mapped_animals >= 200,
            "expected >= 200 mapped GTA VI animal studio previews, got {mapped_animals}"
        );
        // Bengal Tiger (`crm_tiger_bengal_m_00`) exact match
        let tiger_h = 0xe7f7_f58d_c546_86d9u64;
        let ta1 = decode_animal_sync(tiger_h).expect("decode Bengal Tiger from ttdb_ui.ttpf");
        assert_eq!((ta1.w, ta1.h), (THUMB_W, THUMB_H));
        assert_eq!((ta1.src_w, ta1.src_h), (512, 256));
        assert!(ta1.pixels.iter().any(|&p| (p & 0x00FF_FFFF) != 0));

        // Verify inverted-adjective & compound-name animals resolve too!
        let mut decoded_extra = 0usize;
        for (h64, info) in crate::m0_trainer_engine::names::peds() {
            if info.model == "crm_bear_blackamerican_m_00"
                || info.model == "crm_panther_black_m_00"
                || info.model == "crm_panther_legendary_m_00"
                || info.model == "crr_alligator_american_m_00"
            {
                let ta = decode_animal_sync(h64)
                    .unwrap_or_else(|| panic!("expected animal preview for {}", info.model));
                assert_eq!((ta.w, ta.h), (THUMB_W, THUMB_H));
                assert!(ta.pixels.iter().any(|&p| (p & 0x00FF_FFFF) != 0));
                decoded_extra += 1;
            }
        }
        assert!(decoded_extra >= 4, "expected >= 4 verified animal renders, got {decoded_extra}");
    }
}
