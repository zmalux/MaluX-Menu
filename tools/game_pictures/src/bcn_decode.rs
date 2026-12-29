//! Pure-Rust, zero-dependency BC1 (`DXGI 71/72`), BC3 (`DXGI 77/78`), and BC7 (`DXGI 98/99`,
//! all 8 modes) block decoders for live GTA VI `ttdb_ui.ttpf` vehicle showroom textures.

const BPTC_W2: [u16; 4] = [0, 21, 43, 64];
const BPTC_W3: [u16; 8] = [0, 9, 18, 27, 37, 46, 55, 64];
const BPTC_W4: [u16; 16] = [
    0, 4, 9, 13, 17, 21, 26, 30, 34, 38, 43, 47, 51, 55, 60, 64,
];

/// Standard Khronos BPTC BC7 2-subset partition masks (1 bit per texel `0..16`).
const BC7_PART2: [u16; 64] = [
    0xCCCC, 0x8888, 0xEEEE, 0xECC8, 0xC880, 0xFEEC, 0xFEC8, 0xEC80, 0xC800, 0xFFEC, 0xFE80,
    0xE800, 0xFFE8, 0xFF00, 0xFFF0, 0xF000, 0xF710, 0x008E, 0x7100, 0x08CE, 0x008C, 0x7310,
    0x3100, 0x8CCE, 0x088C, 0x3110, 0x6666, 0x366C, 0x17E8, 0x0FF0, 0x718E, 0x399C, 0xAAAA,
    0xF0F0, 0x5A5A, 0x33CC, 0x3C3C, 0x55AA, 0x9696, 0xA55A, 0x73CE, 0x13C8, 0x324C, 0x3BDC,
    0x6996, 0xC33C, 0x9966, 0x0660, 0x0272, 0x04E4, 0x4E40, 0x2720, 0xC936, 0x936C, 0x39C6,
    0x639C, 0x9336, 0x9CC6, 0x817E, 0xE718, 0xCCF0, 0x0FCC, 0x7744, 0xEE22,
];

/// Standard Khronos BPTC BC7 3-subset partition masks (2 bits per texel `0..16`).
const BC7_PART3: [u32; 64] = [
    0xAA685050, 0x6A5A5040, 0x5A5A4200, 0x5450A0A8, 0xA5A50000, 0xA0A05050, 0x5555A0A0, 0x5A5A5050,
    0xAA550000, 0xAA555500, 0xAAAA5500, 0x90909090, 0x94949494, 0xA4A4A4A4, 0xA9A59450, 0x2A0A4250,
    0xA5945040, 0x0A425054, 0xA5A5A500, 0x55A0A0A0, 0xA8A85454, 0x6A6A4040, 0xA4A45000, 0x1A1A0500,
    0x0050A4A4, 0xAAA59090, 0x14696914, 0x69691400, 0xA08585A0, 0xAA821414, 0x50A4A450, 0x6A5A0200,
    0xA9A58000, 0x5090A0A8, 0xA8A09050, 0x24242424, 0x00AA5500, 0x24924924, 0x24499224, 0x50A50A50,
    0x500AA550, 0xAAAA4444, 0x66660000, 0xA5A0A5A0, 0x50A050A0, 0x69286928, 0x44AAAA44, 0x66666600,
    0xAA444444, 0x54A854A8, 0x95809580, 0x96969600, 0xA85454A8, 0x80959580, 0xAA141414, 0x96960000,
    0xAAAA1414, 0xA05050A0, 0xA0A5A5A0, 0x96000000, 0x40804080, 0xA9A8A9A8, 0xAAAAAA44, 0x2A4A5254,
];

const BC7_ANCHOR2: [u8; 64] = [
    15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 15, 2, 8, 2, 2, 8, 8, 15, 2,
    8, 2, 2, 8, 8, 2, 2, 15, 15, 6, 8, 2, 8, 15, 15, 2, 8, 2, 2, 2, 15, 15, 6, 6, 2, 6, 8, 15, 15,
    2, 2, 15, 15, 15, 15, 15, 2, 2, 15,
];

const BC7_ANCHOR3A: [u8; 64] = [
    3, 3, 15, 15, 8, 3, 15, 15, 8, 8, 6, 6, 6, 5, 3, 3, 3, 3, 8, 15, 3, 3, 6, 10, 5, 8, 8, 6, 8,
    5, 15, 15, 8, 15, 3, 5, 6, 10, 8, 15, 15, 3, 15, 5, 15, 15, 15, 15, 3, 15, 5, 5, 5, 8, 5, 10,
    5, 10, 8, 13, 15, 12, 3, 3,
];

const BC7_ANCHOR3B: [u8; 64] = [
    15, 8, 8, 3, 15, 15, 3, 8, 15, 15, 15, 15, 15, 15, 15, 8, 15, 8, 15, 3, 15, 8, 15, 8, 3, 15,
    6, 10, 15, 15, 10, 8, 15, 3, 15, 10, 10, 8, 9, 10, 6, 15, 8, 15, 3, 6, 6, 8, 15, 3, 15, 15,
    15, 15, 15, 15, 15, 15, 15, 15, 3, 15, 15, 8,
];

struct Bc7Mode {
    ns: usize,
    pb: u32,
    rb: u32,
    isb: u32,
    cb: u32,
    ab: u32,
    epb: bool,
    spb: bool,
    ib: u32,
    ib2: u32,
}

const BC7_MODES: [Bc7Mode; 8] = [
    Bc7Mode { ns: 3, pb: 4, rb: 0, isb: 0, cb: 4, ab: 0, epb: true, spb: false, ib: 3, ib2: 0 },
    Bc7Mode { ns: 2, pb: 6, rb: 0, isb: 0, cb: 6, ab: 0, epb: false, spb: true, ib: 3, ib2: 0 },
    Bc7Mode { ns: 3, pb: 6, rb: 0, isb: 0, cb: 5, ab: 0, epb: false, spb: false, ib: 2, ib2: 0 },
    Bc7Mode { ns: 2, pb: 6, rb: 0, isb: 0, cb: 7, ab: 0, epb: true, spb: false, ib: 2, ib2: 0 },
    Bc7Mode { ns: 1, pb: 0, rb: 2, isb: 1, cb: 5, ab: 6, epb: false, spb: false, ib: 2, ib2: 3 },
    Bc7Mode { ns: 1, pb: 0, rb: 2, isb: 0, cb: 7, ab: 8, epb: false, spb: false, ib: 2, ib2: 2 },
    Bc7Mode { ns: 1, pb: 0, rb: 0, isb: 0, cb: 7, ab: 7, epb: true, spb: false, ib: 4, ib2: 0 },
    Bc7Mode { ns: 2, pb: 6, rb: 0, isb: 0, cb: 5, ab: 5, epb: true, spb: false, ib: 2, ib2: 0 },
];

#[inline]
fn rgb565_to_rgba(c: u16) -> [u8; 4] {
    let r5 = ((c >> 11) & 31) as u8;
    let g6 = ((c >> 5) & 63) as u8;
    let b5 = (c & 31) as u8;
    [
        (r5 << 3) | (r5 >> 2),
        (g6 << 2) | (g6 >> 4),
        (b5 << 3) | (b5 >> 2),
        255,
    ]
}

#[inline]
pub fn decode_bc1_block(blk: &[u8; 8], four_color: bool) -> [[u8; 4]; 16] {
    let c0 = u16::from_le_bytes([blk[0], blk[1]]);
    let c1 = u16::from_le_bytes([blk[2], blk[3]]);
    let idx = u32::from_le_bytes([blk[4], blk[5], blk[6], blk[7]]);
    let p0 = rgb565_to_rgba(c0);
    let p1 = rgb565_to_rgba(c1);
    let mut pal = [p0, p1, [0, 0, 0, 255], [0, 0, 0, 255]];
    if four_color || c0 > c1 {
        for ch in 0..3 {
            pal[2][ch] = ((2 * u16::from(p0[ch]) + u16::from(p1[ch]) + 1) / 3) as u8;
            pal[3][ch] = ((u16::from(p0[ch]) + 2 * u16::from(p1[ch]) + 1) / 3) as u8;
        }
    } else {
        for ch in 0..3 {
            pal[2][ch] = ((u16::from(p0[ch]) + u16::from(p1[ch])) / 2) as u8;
        }
        pal[3] = [0, 0, 0, 0];
    }
    let mut out = [[0u8; 4]; 16];
    for p in 0..16 {
        out[p] = pal[((idx >> (p * 2)) & 3) as usize];
    }
    out
}

#[inline]
pub fn decode_bc3_block(blk: &[u8; 16]) -> [[u8; 4]; 16] {
    let a0 = blk[0];
    let a1 = blk[1];
    let mut apal = [0u8; 8];
    apal[0] = a0;
    apal[1] = a1;
    if a0 > a1 {
        for i in 1..7 {
            apal[i + 1] = (((7 - i as u16) * u16::from(a0) + (i as u16) * u16::from(a1) + 3) / 7) as u8;
        }
    } else {
        for i in 1..5 {
            apal[i + 1] = (((5 - i as u16) * u16::from(a0) + (i as u16) * u16::from(a1) + 2) / 5) as u8;
        }
        apal[6] = 0;
        apal[7] = 255;
    }
    let abits = u64::from(blk[2])
        | (u64::from(blk[3]) << 8)
        | (u64::from(blk[4]) << 16)
        | (u64::from(blk[5]) << 24)
        | (u64::from(blk[6]) << 32)
        | (u64::from(blk[7]) << 40);

    let mut color_blk = [0u8; 8];
    color_blk.copy_from_slice(&blk[8..16]);
    let mut out = decode_bc1_block(&color_blk, true);
    for p in 0..16 {
        out[p][3] = apal[((abits >> (p * 3)) & 7) as usize];
    }
    out
}

#[inline]
fn bc7_weights(bits: u32) -> &'static [u16] {
    match bits {
        2 => &BPTC_W2,
        3 => &BPTC_W3,
        _ => &BPTC_W4,
    }
}

#[inline]
pub fn decode_bc7_block(blk_bytes: &[u8; 16]) -> [[u8; 4]; 16] {
    let b0 = blk_bytes[0];
    if b0 == 0 {
        return [[0, 0, 0, 0]; 16];
    }
    let mode_idx = b0.trailing_zeros() as usize;
    if mode_idx >= 8 {
        return [[0, 0, 0, 0]; 16];
    }
    let m = &BC7_MODES[mode_idx];
    let blk = u128::from_le_bytes(*blk_bytes);
    let mut pos = (mode_idx as u32) + 1;

    let part = if m.pb > 0 {
        let v = ((blk >> pos) & ((1u128 << m.pb) - 1)) as usize;
        pos += m.pb;
        v
    } else {
        0
    };
    let rot = if m.rb > 0 {
        let v = ((blk >> pos) & ((1u128 << m.rb) - 1)) as u8;
        pos += m.rb;
        v
    } else {
        0
    };
    let isel = if m.isb > 0 {
        let v = ((blk >> pos) & 1) as u8;
        pos += m.isb;
        v
    } else {
        0
    };

    let n_ep = 2 * m.ns;
    let cb_mask = (1u128 << m.cb) - 1;
    let mut raw_c = [[0u16; 6]; 4];
    for ch in 0..3 {
        for k in 0..n_ep {
            raw_c[ch][k] = ((blk >> pos) & cb_mask) as u16;
            pos += m.cb;
        }
    }
    if m.ab > 0 {
        let ab_mask = (1u128 << m.ab) - 1;
        for k in 0..n_ep {
            raw_c[3][k] = ((blk >> pos) & ab_mask) as u16;
            pos += m.ab;
        }
    }

    let mut c_bits = m.cb;
    let mut a_bits = m.ab;
    let mut pbits = [0u16; 6];
    let has_pbits = m.epb || m.spb;
    if m.epb {
        for k in 0..n_ep {
            pbits[k] = ((blk >> (pos + k as u32)) & 1) as u16;
        }
        pos += n_ep as u32;
        c_bits += 1;
        if m.ab > 0 {
            a_bits += 1;
        }
    } else if m.spb {
        let mut sp = [0u16; 3];
        for s in 0..m.ns {
            sp[s] = ((blk >> (pos + s as u32)) & 1) as u16;
        }
        pos += m.ns as u32;
        for k in 0..n_ep {
            pbits[k] = sp[k >> 1];
        }
        c_bits += 1;
    }

    let c_sh = 8 - c_bits;
    let c_rep = 2 * c_bits - 8;
    let mut ep = [[255u16; 6]; 4];
    for ch in 0..3 {
        for k in 0..n_ep {
            let v = if has_pbits {
                (raw_c[ch][k] << 1) | pbits[k]
            } else {
                raw_c[ch][k]
            };
            ep[ch][k] = (v << c_sh) | (v >> c_rep);
        }
    }
    if m.ab > 0 {
        let a_sh = 8 - a_bits;
        let a_rep = 2 * a_bits - 8;
        for k in 0..n_ep {
            let v = if m.epb {
                (raw_c[3][k] << 1) | pbits[k]
            } else {
                raw_c[3][k]
            };
            ep[3][k] = (v << a_sh) | (v >> a_rep);
        }
    }

    let (anchors, p2_mask, p3_mask): ([u8; 3], u16, u32) = match m.ns {
        1 => ([0, 255, 255], 0, 0),
        2 => ([0, BC7_ANCHOR2[part], 255], BC7_PART2[part], 0),
        _ => ([0, BC7_ANCHOR3A[part], BC7_ANCHOR3B[part]], 0, BC7_PART3[part]),
    };

    let subset_of = |p: usize| -> usize {
        match m.ns {
            1 => 0,
            2 => ((p2_mask >> p) & 1) as usize,
            _ => ((p3_mask >> (p * 2)) & 3) as usize,
        }
    };

    let ib_mask = (1u128 << m.ib) - 1;
    let ib_amask = (1u128 << (m.ib - 1)) - 1;
    let mut idx1 = [0usize; 16];
    for p in 0..16 {
        let sub = subset_of(p);
        if p as u8 == anchors[sub] {
            idx1[p] = ((blk >> pos) & ib_amask) as usize;
            pos += m.ib - 1;
        } else {
            idx1[p] = ((blk >> pos) & ib_mask) as usize;
            pos += m.ib;
        }
    }

    let mut idx2 = [0usize; 16];
    if m.ib2 > 0 {
        let ib2_mask = (1u128 << m.ib2) - 1;
        let ib2_amask = (1u128 << (m.ib2 - 1)) - 1;
        for p in 0..16 {
            if p == 0 {
                idx2[p] = ((blk >> pos) & ib2_amask) as usize;
                pos += m.ib2 - 1;
            } else {
                idx2[p] = ((blk >> pos) & ib2_mask) as usize;
                pos += m.ib2;
            }
        }
    }

    let (c_idx, c_wt, a_idx, a_wt) = if m.ib2 > 0 {
        if isel != 0 {
            (&idx2, bc7_weights(m.ib2), &idx1, bc7_weights(m.ib))
        } else {
            (&idx1, bc7_weights(m.ib), &idx2, bc7_weights(m.ib2))
        }
    } else {
        (&idx1, bc7_weights(m.ib), &idx1, bc7_weights(m.ib))
    };

    let mut out = [[0u8; 4]; 16];
    for p in 0..16 {
        let s2 = subset_of(p) * 2;
        let wc = c_wt[c_idx[p]];
        let iwc = 64 - wc;
        let wa = a_wt[a_idx[p]];
        let iwa = 64 - wa;
        let mut r = ((iwc * ep[0][s2] + wc * ep[0][s2 + 1] + 32) >> 6) as u8;
        let mut g = ((iwc * ep[1][s2] + wc * ep[1][s2 + 1] + 32) >> 6) as u8;
        let mut b = ((iwc * ep[2][s2] + wc * ep[2][s2 + 1] + 32) >> 6) as u8;
        let mut a = ((iwa * ep[3][s2] + wa * ep[3][s2 + 1] + 32) >> 6) as u8;
        match rot {
            1 => std::mem::swap(&mut r, &mut a),
            2 => std::mem::swap(&mut g, &mut a),
            3 => std::mem::swap(&mut b, &mut a),
            _ => {}
        }
        out[p] = [r, g, b, a];
    }
    out
}

/// Decodes a linear block-compressed 2D image (`DXGI 71/72 = BC1`, `77/78 = BC3`, `98/99 = BC7`)
/// into tightly packed `w * h * 4` RGBA8 bytes.
pub fn decode_bcn_rgba(dxgi_fmt: u32, linear_blocks: &[u8], w: usize, h: usize) -> Option<Vec<u8>> {
    let bw = w.div_ceil(4);
    let bh = h.div_ceil(4);
    let bpe = match dxgi_fmt {
        71 | 72 => 8usize,
        77 | 78 | 98 | 99 => 16usize,
        _ => return None,
    };
    if linear_blocks.len() < bw * bh * bpe {
        return None;
    }
    let mut rgba = vec![0u8; w * h * 4];
    for by in 0..bh {
        for bx in 0..bw {
            let off = (by * bw + bx) * bpe;
            let pixels: [[u8; 4]; 16] = match dxgi_fmt {
                71 | 72 => {
                    let blk: &[u8; 8] = linear_blocks[off..off + 8].try_into().ok()?;
                    decode_bc1_block(blk, false)
                }
                77 | 78 => {
                    let blk: &[u8; 16] = linear_blocks[off..off + 16].try_into().ok()?;
                    decode_bc3_block(blk)
                }
                98 | 99 => {
                    let blk: &[u8; 16] = linear_blocks[off..off + 16].try_into().ok()?;
                    decode_bc7_block(blk)
                }
                _ => return None,
            };
            for py in 0..4 {
                let y = by * 4 + py;
                if y >= h {
                    break;
                }
                for px in 0..4 {
                    let x = bx * 4 + px;
                    if x >= w {
                        break;
                    }
                    let dst = (y * w + x) * 4;
                    rgba[dst..dst + 4].copy_from_slice(&pixels[py * 4 + px]);
                }
            }
        }
    }
    Some(rgba)
}
