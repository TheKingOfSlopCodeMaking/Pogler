//! Versioned, checksummed on-disk world format for the NOVA Voxel Engine.
//!
//! # File layout (version 1, all integers little-endian)
//!
//! ```text
//! Header (40 bytes)
//!   magic            8 bytes  "NOVAWRLD"
//!   version          u32      FORMAT_VERSION
//!   chunk_edge       u32      voxels per chunk edge (32)
//!   voxel_size_um    u32      voxel edge in micrometres (25000 = 2.5 cm)
//!   reserved         u32      0
//!   seed             u64      world generator seed
//!   chunk_count      u32
//!   reserved         u32      0
//! Chunk record, chunk_count times
//!   cx, cy, cz       i32 x 3  chunk coordinate
//!   payload_len      u32
//!   checksum         u64      FNV-1a 64 of the payload
//!   payload          payload_len bytes:
//!     palette_len    u32      1..=65536
//!     palette        u16 x palette_len  (material ids)
//!     bits           u8       0, 1, 2, 4, 8 or 16
//!     indices        u64 x (volume * bits / 64)  packed palette indices, XZY order
//! ```
//!
//! The payload uses the same palette scheme as the engine's in-memory chunks, so typical
//! chunks take 2 bytes (uniform) to 16 KiB instead of 64 KiB. Reading validates everything
//! (magic, version, dimensions, lengths, checksums, palette indices) before returning data,
//! so a damaged file is rejected rather than half-loaded. Writing goes to a temporary file that
//! replaces the target only once complete.

use std::fs;
use std::io::{self, Write};
use std::path::{Path, PathBuf};

/// The file magic.
pub const MAGIC: [u8; 8] = *b"NOVAWRLD";
/// Format version written by this crate. Readers reject other versions.
pub const FORMAT_VERSION: u32 = 1;

const HEADER_LEN: usize = 40;

/// World-level metadata stored in the header.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct WorldHeader {
    /// Voxels per chunk edge.
    pub chunk_edge: u32,
    /// Voxel edge length in micrometres.
    pub voxel_size_um: u32,
    /// Seed of the generator that produced the unsaved parts of the world.
    pub seed: u64,
}

impl WorldHeader {
    fn volume(&self) -> usize {
        let e = self.chunk_edge as usize;
        e * e * e
    }
}

/// One stored chunk: coordinate plus `chunk_edge^3` material ids in XZY order.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ChunkRecord {
    /// Chunk coordinate.
    pub coord: [i32; 3],
    /// Material ids, XZY order.
    pub materials: Vec<u16>,
}

/// Everything that can go wrong reading or writing a world file.
#[derive(Debug)]
pub enum FormatError {
    /// The operating system reported an error.
    Io(io::Error),
    /// The file does not start with [`MAGIC`].
    BadMagic,
    /// The file was written by an incompatible format version.
    UnsupportedVersion(u32),
    /// Header values are unusable (zero or oversized chunk edge, wrong voxel size...).
    InvalidHeader(&'static str),
    /// A chunk's data does not match its checksum or is structurally invalid.
    Corrupt(&'static str),
    /// A caller passed data of the wrong shape (e.g. a buffer of the wrong length).
    InvalidArgument(&'static str),
}

impl From<io::Error> for FormatError {
    fn from(e: io::Error) -> Self {
        FormatError::Io(e)
    }
}

/// FNV-1a 64-bit hash: cheap, dependency-free corruption detection (not cryptographic).
pub fn fnv1a64(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325u64;
    for &b in bytes {
        hash ^= u64::from(b);
        hash = hash.wrapping_mul(0x0000_0100_0000_01B3);
    }
    hash
}

fn bits_for_palette(len: usize) -> u8 {
    match len {
        0 | 1 => 0,
        2 => 1,
        3..=4 => 2,
        5..=16 => 4,
        17..=256 => 8,
        _ => 16,
    }
}

/// Palette-encodes one chunk's materials into a record payload.
pub fn encode_chunk(materials: &[u16]) -> Vec<u8> {
    let mut palette: Vec<u16> = Vec::new();
    let mut lookup = vec![u32::MAX; 65536];
    let mut indices = Vec::with_capacity(materials.len());
    for &m in materials {
        let slot = &mut lookup[m as usize];
        if *slot == u32::MAX {
            *slot = palette.len() as u32;
            palette.push(m);
        }
        indices.push(*slot);
    }

    let bits = bits_for_palette(palette.len());
    let mut out = Vec::with_capacity(5 + palette.len() * 2 + materials.len() * bits as usize / 8);
    out.extend_from_slice(&(palette.len() as u32).to_le_bytes());
    for p in &palette {
        out.extend_from_slice(&p.to_le_bytes());
    }
    out.push(bits);
    if bits > 0 {
        let mut words = vec![0u64; materials.len() * bits as usize / 64];
        for (i, &index) in indices.iter().enumerate() {
            let bit = i * bits as usize;
            words[bit / 64] |= u64::from(index) << (bit % 64);
        }
        for w in words {
            out.extend_from_slice(&w.to_le_bytes());
        }
    }
    out
}

struct Cursor<'a> {
    bytes: &'a [u8],
    pos: usize,
}

impl<'a> Cursor<'a> {
    fn take(&mut self, n: usize, what: &'static str) -> Result<&'a [u8], FormatError> {
        let end = self.pos.checked_add(n).ok_or(FormatError::Corrupt(what))?;
        let slice = self.bytes.get(self.pos..end).ok_or(FormatError::Corrupt(what))?;
        self.pos = end;
        Ok(slice)
    }
    fn u8(&mut self, what: &'static str) -> Result<u8, FormatError> {
        Ok(self.take(1, what)?[0])
    }
    fn u16(&mut self, what: &'static str) -> Result<u16, FormatError> {
        Ok(u16::from_le_bytes(self.take(2, what)?.try_into().expect("length checked")))
    }
    fn u32(&mut self, what: &'static str) -> Result<u32, FormatError> {
        Ok(u32::from_le_bytes(self.take(4, what)?.try_into().expect("length checked")))
    }
    fn i32(&mut self, what: &'static str) -> Result<i32, FormatError> {
        Ok(i32::from_le_bytes(self.take(4, what)?.try_into().expect("length checked")))
    }
    fn u64(&mut self, what: &'static str) -> Result<u64, FormatError> {
        Ok(u64::from_le_bytes(self.take(8, what)?.try_into().expect("length checked")))
    }
}

/// Decodes a record payload into `volume` material ids, validating its structure.
pub fn decode_chunk(payload: &[u8], volume: usize) -> Result<Vec<u16>, FormatError> {
    let mut c = Cursor { bytes: payload, pos: 0 };
    let palette_len = c.u32("palette length")? as usize;
    if palette_len == 0 || palette_len > 65536 {
        return Err(FormatError::Corrupt("palette length out of range"));
    }
    let mut palette = Vec::with_capacity(palette_len);
    for _ in 0..palette_len {
        palette.push(c.u16("palette entry")?);
    }
    let bits = c.u8("index width")?;
    if bits != bits_for_palette(palette_len) {
        return Err(FormatError::Corrupt("index width does not match palette size"));
    }

    let mut out = vec![0u16; volume];
    if bits == 0 {
        out.fill(palette[0]);
    } else {
        let word_count = volume * bits as usize / 64;
        let mut words = Vec::with_capacity(word_count);
        for _ in 0..word_count {
            words.push(c.u64("packed indices")?);
        }
        let mask = (1u64 << bits) - 1;
        for (i, value) in out.iter_mut().enumerate() {
            let bit = i * bits as usize;
            let index = ((words[bit / 64] >> (bit % 64)) & mask) as usize;
            *value = *palette.get(index).ok_or(FormatError::Corrupt("palette index out of range"))?;
        }
    }
    if c.pos != payload.len() {
        return Err(FormatError::Corrupt("trailing bytes in chunk payload"));
    }
    Ok(out)
}

fn validate_header(header: &WorldHeader) -> Result<(), FormatError> {
    // Edges must keep volume * bits divisible by 64 and stay reasonable in memory.
    if header.chunk_edge == 0 || header.chunk_edge > 256 || header.volume() % 64 != 0 {
        return Err(FormatError::InvalidHeader("chunk edge"));
    }
    if header.voxel_size_um == 0 {
        return Err(FormatError::InvalidHeader("voxel size"));
    }
    Ok(())
}

/// Accumulates encoded chunks and writes them as one world file.
#[derive(Debug)]
pub struct WorldWriter {
    header: WorldHeader,
    records: Vec<u8>,
    chunk_count: u32,
}

impl WorldWriter {
    /// Starts a new world file with the given header.
    pub fn new(header: WorldHeader) -> Result<Self, FormatError> {
        validate_header(&header)?;
        Ok(Self { header, records: Vec::new(), chunk_count: 0 })
    }

    /// Encodes and appends one chunk.
    pub fn add_chunk(&mut self, coord: [i32; 3], materials: &[u16]) -> Result<(), FormatError> {
        if materials.len() != self.header.volume() {
            return Err(FormatError::InvalidArgument("material buffer length must equal the chunk volume"));
        }
        let payload = encode_chunk(materials);
        for c in coord {
            self.records.extend_from_slice(&c.to_le_bytes());
        }
        self.records.extend_from_slice(&(payload.len() as u32).to_le_bytes());
        self.records.extend_from_slice(&fnv1a64(&payload).to_le_bytes());
        self.records.extend_from_slice(&payload);
        self.chunk_count += 1;
        Ok(())
    }

    /// Number of chunks added so far.
    pub fn chunk_count(&self) -> u32 {
        self.chunk_count
    }

    /// Writes the file. The data goes to `<path>.tmp` first and replaces `path` only when
    /// complete, so a crash mid-save never destroys the previous save.
    pub fn write_to(&self, path: &Path) -> Result<(), FormatError> {
        let mut header = Vec::with_capacity(HEADER_LEN);
        header.extend_from_slice(&MAGIC);
        header.extend_from_slice(&FORMAT_VERSION.to_le_bytes());
        header.extend_from_slice(&self.header.chunk_edge.to_le_bytes());
        header.extend_from_slice(&self.header.voxel_size_um.to_le_bytes());
        header.extend_from_slice(&0u32.to_le_bytes());
        header.extend_from_slice(&self.header.seed.to_le_bytes());
        header.extend_from_slice(&self.chunk_count.to_le_bytes());
        header.extend_from_slice(&0u32.to_le_bytes());
        debug_assert_eq!(header.len(), HEADER_LEN);

        if let Some(parent) = path.parent().filter(|p| !p.as_os_str().is_empty()) {
            fs::create_dir_all(parent)?;
        }
        let mut tmp = PathBuf::from(path);
        tmp.as_mut_os_string().push(".tmp");
        {
            let mut file = io::BufWriter::new(fs::File::create(&tmp)?);
            file.write_all(&header)?;
            file.write_all(&self.records)?;
            file.flush()?;
            file.get_ref().sync_all()?;
        }
        fs::rename(&tmp, path)?;
        Ok(())
    }
}

/// Reads and fully validates a world file.
pub fn read_world(path: &Path) -> Result<(WorldHeader, Vec<ChunkRecord>), FormatError> {
    parse_world(&fs::read(path)?)
}

/// Parses and fully validates world-file bytes.
pub fn parse_world(bytes: &[u8]) -> Result<(WorldHeader, Vec<ChunkRecord>), FormatError> {
    let mut c = Cursor { bytes, pos: 0 };
    if c.take(8, "header").map_err(|_| FormatError::BadMagic)? != MAGIC {
        return Err(FormatError::BadMagic);
    }
    let version = c.u32("header")?;
    if version != FORMAT_VERSION {
        return Err(FormatError::UnsupportedVersion(version));
    }
    let chunk_edge = c.u32("header")?;
    let voxel_size_um = c.u32("header")?;
    let _reserved = c.u32("header")?;
    let seed = c.u64("header")?;
    let chunk_count = c.u32("header")?;
    let _reserved = c.u32("header")?;
    let header = WorldHeader { chunk_edge, voxel_size_um, seed };
    validate_header(&header)?;

    let mut chunks = Vec::with_capacity(chunk_count.min(1 << 20) as usize);
    for _ in 0..chunk_count {
        let coord = [c.i32("record header")?, c.i32("record header")?, c.i32("record header")?];
        let payload_len = c.u32("record header")? as usize;
        let checksum = c.u64("record header")?;
        let payload = c.take(payload_len, "chunk payload")?;
        if fnv1a64(payload) != checksum {
            return Err(FormatError::Corrupt("chunk checksum mismatch"));
        }
        chunks.push(ChunkRecord { coord, materials: decode_chunk(payload, header.volume())? });
    }
    if c.pos != bytes.len() {
        return Err(FormatError::Corrupt("trailing bytes after the last chunk"));
    }
    Ok((header, chunks))
}

#[cfg(test)]
mod tests {
    use super::*;

    const HEADER: WorldHeader = WorldHeader { chunk_edge: 32, voxel_size_um: 25_000, seed: 1337 };
    const VOLUME: usize = 32 * 32 * 32;

    fn mixed_chunk(kinds: u16) -> Vec<u16> {
        (0..VOLUME).map(|i| ((i * 7) % kinds as usize) as u16).collect()
    }

    fn temp_path(name: &str) -> PathBuf {
        std::env::temp_dir().join(format!("nova_world_format_{}_{name}", std::process::id()))
    }

    #[test]
    fn encode_decode_roundtrip_for_every_index_width() {
        for kinds in [1u16, 2, 3, 9, 200, 3000] {
            let materials = mixed_chunk(kinds);
            let payload = encode_chunk(&materials);
            assert_eq!(decode_chunk(&payload, VOLUME).unwrap(), materials, "kinds = {kinds}");
        }
        assert_eq!(encode_chunk(&vec![5u16; VOLUME]).len(), 4 + 2 + 1); // uniform: 7 bytes
    }

    #[test]
    fn file_roundtrip() {
        let path = temp_path("roundtrip.nova");
        let mut writer = WorldWriter::new(HEADER).unwrap();
        writer.add_chunk([0, 0, 0], &mixed_chunk(3)).unwrap();
        writer.add_chunk([-5, 2, 9], &vec![0u16; VOLUME]).unwrap();
        writer.add_chunk([1, -1, 1], &mixed_chunk(40)).unwrap();
        writer.write_to(&path).unwrap();

        let (header, chunks) = read_world(&path).unwrap();
        assert_eq!(header, HEADER);
        assert_eq!(chunks.len(), 3);
        assert_eq!(chunks[1].coord, [-5, 2, 9]);
        assert!(chunks[1].materials.iter().all(|&m| m == 0));
        assert_eq!(chunks[2].materials, mixed_chunk(40));
        assert!(!PathBuf::from(format!("{}.tmp", path.display())).exists());
        fs::remove_file(path).unwrap();
    }

    #[test]
    fn corruption_is_detected() {
        let mut writer = WorldWriter::new(HEADER).unwrap();
        writer.add_chunk([0, 0, 0], &mixed_chunk(5)).unwrap();
        let path = temp_path("corrupt.nova");
        writer.write_to(&path).unwrap();
        let good = fs::read(&path).unwrap();
        fs::remove_file(&path).unwrap();

        let mut flipped = good.clone();
        let last = flipped.len() - 1;
        flipped[last] ^= 0x40;
        assert!(matches!(parse_world(&flipped), Err(FormatError::Corrupt(_))));

        assert!(matches!(parse_world(&good[..good.len() - 3]), Err(FormatError::Corrupt(_))));

        let mut wrong_magic = good.clone();
        wrong_magic[0] = b'X';
        assert!(matches!(parse_world(&wrong_magic), Err(FormatError::BadMagic)));

        let mut future = good;
        future[8] = 99;
        assert!(matches!(parse_world(&future), Err(FormatError::UnsupportedVersion(99))));
    }

    #[test]
    fn rejects_bad_inputs() {
        assert!(WorldWriter::new(WorldHeader { chunk_edge: 0, ..HEADER }).is_err());
        let mut writer = WorldWriter::new(HEADER).unwrap();
        assert!(matches!(writer.add_chunk([0, 0, 0], &[1, 2, 3]), Err(FormatError::InvalidArgument(_))));
        assert!(matches!(read_world(Path::new("Z:/definitely/missing.nova")), Err(FormatError::Io(_))));
    }
}
