//! Model files (`*.nvm`): what the click editor saves.
//!
//! ```text
//! magic     8 bytes  "NOVAMODL"
//! version   u32      1
//! checksum  u64      FNV-1a 64 of everything after it
//! size      u32 x 3
//! environment  sun elevation, azimuth, intensity f32; horizon, zenith 3 x u8; sky intensity,
//!              fog, exposure, bloom f32
//! palette   u32 count, then per entry: name, base (u32 length + UTF-8), rgb 3 x u8,
//!           emissive, gloss, grain f32
//! views     u32 count, then per view: name, position 3 x f32, target 3 x f32
//! voxels    runs until the volume is full: value u8, length as LEB128
//! ```
//! All integers little-endian. A file is checked completely before anything is returned.

use std::fs;
use std::io::Write;
use std::path::Path;

use crate::{Environment, Model, PaletteEntry, View, check_size};

const MAGIC: &[u8; 8] = b"NOVAMODL";
const VERSION: u32 = 1;

fn fnv1a64(bytes: &[u8]) -> u64 {
    bytes.iter().fold(0xcbf2_9ce4_8422_2325, |h, &b| (h ^ u64::from(b)).wrapping_mul(0x0000_0100_0000_01b3))
}

struct Reader<'a> {
    bytes: &'a [u8],
}

impl<'a> Reader<'a> {
    fn take(&mut self, n: usize) -> Result<&'a [u8], String> {
        if n > self.bytes.len() {
            return Err("the file is cut short".into());
        }
        let (head, tail) = self.bytes.split_at(n);
        self.bytes = tail;
        Ok(head)
    }
    fn array<const N: usize>(&mut self) -> Result<[u8; N], String> {
        Ok(self.take(N)?.try_into().expect("take returns N bytes"))
    }
    fn u32(&mut self) -> Result<u32, String> {
        Ok(u32::from_le_bytes(self.array()?))
    }
    fn f32(&mut self) -> Result<f32, String> {
        let v = f32::from_le_bytes(self.array()?);
        if v.is_finite() { Ok(v) } else { Err("a number is not finite".into()) }
    }
    fn vec3(&mut self) -> Result<[f32; 3], String> {
        Ok([self.f32()?, self.f32()?, self.f32()?])
    }
    fn text(&mut self) -> Result<String, String> {
        let n = self.u32()? as usize;
        String::from_utf8(self.take(n)?.to_vec()).map_err(|_| "a name is not valid UTF-8".into())
    }
}

/// Encodes a model.
pub fn encode(model: &Model) -> Result<Vec<u8>, String> {
    let volume = check_size(model.size)?;
    if model.voxels.len() != volume {
        return Err("voxel count does not match the size".into());
    }
    if model.palette.len() > 255 || model.voxels.iter().any(|&v| usize::from(v) > model.palette.len()) {
        return Err("a voxel has no palette entry".into());
    }
    let mut b = Vec::new();
    let text = |b: &mut Vec<u8>, s: &str| {
        b.extend((s.len() as u32).to_le_bytes());
        b.extend(s.as_bytes());
    };
    model.size.iter().for_each(|s| b.extend(s.to_le_bytes()));
    let e = &model.environment;
    [e.sun_elevation, e.sun_azimuth, e.sun_intensity].iter().for_each(|v| b.extend(v.to_le_bytes()));
    b.extend(e.horizon);
    b.extend(e.zenith);
    [e.sky_intensity, e.fog, e.exposure, e.bloom].iter().for_each(|v| b.extend(v.to_le_bytes()));
    b.extend((model.palette.len() as u32).to_le_bytes());
    for p in &model.palette {
        text(&mut b, &p.name);
        text(&mut b, &p.base);
        b.extend(p.rgb);
        [p.emissive, p.gloss, p.grain].iter().for_each(|v| b.extend(v.to_le_bytes()));
    }
    b.extend((model.views.len() as u32).to_le_bytes());
    for v in &model.views {
        text(&mut b, &v.name);
        v.position.iter().chain(&v.target).for_each(|c| b.extend(c.to_le_bytes()));
    }
    for run in model.voxels.chunk_by(|a, b| a == b) {
        b.push(run[0]);
        let mut n = run.len();
        while n >= 0x80 {
            b.push((n & 0x7f) as u8 | 0x80);
            n >>= 7;
        }
        b.push(n as u8);
    }
    let mut out = Vec::with_capacity(b.len() + 20);
    out.extend(MAGIC);
    out.extend(VERSION.to_le_bytes());
    out.extend(fnv1a64(&b).to_le_bytes());
    out.extend(b);
    Ok(out)
}

/// Decodes and checks a model.
pub fn decode(bytes: &[u8]) -> Result<Model, String> {
    let mut r = Reader { bytes };
    if r.take(8)? != MAGIC {
        return Err("not a NOVA model file".into());
    }
    let version = r.u32()?;
    if version != VERSION {
        return Err(format!("made by another version (format {version}, this engine reads {VERSION})"));
    }
    if u64::from_le_bytes(r.array()?) != fnv1a64(r.bytes) {
        return Err("the file is damaged (checksum mismatch)".into());
    }
    let size = [r.u32()?, r.u32()?, r.u32()?];
    let volume = check_size(size)?;
    let environment = Environment {
        sun_elevation: r.f32()?,
        sun_azimuth: r.f32()?,
        sun_intensity: r.f32()?,
        horizon: r.array()?,
        zenith: r.array()?,
        sky_intensity: r.f32()?,
        fog: r.f32()?,
        exposure: r.f32()?,
        bloom: r.f32()?,
    };
    let count = r.u32()?;
    if count > 255 {
        return Err("too many palette entries".into());
    }
    let mut palette = Vec::new();
    for _ in 0..count {
        palette.push(PaletteEntry {
            name: r.text()?,
            base: r.text()?,
            rgb: r.array()?,
            emissive: r.f32()?,
            gloss: r.f32()?,
            grain: r.f32()?,
        });
    }
    let mut views = Vec::new();
    for _ in 0..r.u32()? {
        views.push(View { name: r.text()?, position: r.vec3()?, target: r.vec3()? });
    }
    let mut voxels = Vec::with_capacity(volume);
    while voxels.len() < volume {
        let value = r.array::<1>()?[0];
        let mut n = 0usize;
        for shift in (0..35).step_by(7) {
            let byte = r.array::<1>()?[0];
            n |= usize::from(byte & 0x7f) << shift;
            if byte & 0x80 == 0 {
                break;
            }
        }
        if n == 0 || n > volume - voxels.len() || usize::from(value) > palette.len() {
            return Err("the voxel data is malformed".into());
        }
        voxels.resize(voxels.len() + n, value);
    }
    if !r.bytes.is_empty() {
        return Err("unexpected data at the end".into());
    }
    Ok(Model { size, palette, voxels, views, environment })
}

/// Reads a model file.
pub fn read(path: &Path) -> Result<Model, String> {
    let bytes = fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
    decode(&bytes).map_err(|e| format!("{}: {e}", path.display()))
}

/// Writes a model file (through a temporary file, so a crash cannot destroy the old one).
pub fn write(path: &Path, model: &Model) -> Result<(), String> {
    let bytes = encode(model)?;
    let temporary = path.with_extension("nvm.tmp");
    let result = (|| {
        if let Some(parent) = path.parent() {
            fs::create_dir_all(parent)?;
        }
        let mut f = fs::File::create(&temporary)?;
        f.write_all(&bytes)?;
        f.sync_all()?;
        fs::rename(&temporary, path)
    })();
    result.map_err(|e| format!("{}: {e}", path.display()))
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> Model {
        let mut voxels = vec![0u8; 5 * 300 * 7];
        voxels[3] = 1;
        voxels[700..9000].fill(2);
        let entry = |name: &str, emissive| PaletteEntry {
            name: name.into(),
            rgb: [1, 2, 250],
            emissive,
            gloss: 0.5,
            grain: 0.1,
            base: "wood".into(),
        };
        Model {
            size: [5, 300, 7],
            palette: vec![entry("café", 0.0), entry("lamp", 4.0)],
            voxels,
            views: vec![View { name: "main".into(), position: [1.0, 2.0, 3.0], target: [4.0, 5.0, 6.0] }],
            environment: Environment::default(),
        }
    }

    #[test]
    fn round_trip() {
        let model = sample();
        assert_eq!(decode(&encode(&model).unwrap()).unwrap(), model);
    }

    #[test]
    fn damage_is_refused_not_half_loaded() {
        let bytes = encode(&sample()).unwrap();
        for at in 0..bytes.len() {
            let mut broken = bytes.clone();
            broken[at] ^= 0x10;
            assert!(decode(&broken).is_err(), "byte {at}");
            assert!(decode(&bytes[..at]).is_err(), "cut at {at}");
        }
    }
}
