//! Detailed voxel models (2.5 cm voxels) for the NOVA Voxel Engine.
//!
//! A [`Model`] is a dense box of voxels, each an index into a palette of up to 255 colours with
//! surface properties (glow, gloss) and a physical base material. Models come from
//! * modelling scripts (`*.rhai`, see [`script`]): a small language of shapes, block patterns and
//!   repetition, meant for building large detailed things from text, and
//! * model files (`*.nvm`, see [`file`]): what the in-engine click editor saves.

pub mod file;
pub mod font;
pub mod raster;
pub mod script;

use std::path::Path;

/// Longest allowed edge of a model, in voxels (25.6 m).
pub const MAX_EDGE: u32 = 1024;
/// Largest allowed model volume, in voxels.
pub const MAX_VOLUME: u64 = 256 * 1024 * 1024;

/// One palette colour with its surface properties.
#[derive(Clone, Debug, PartialEq)]
pub struct PaletteEntry {
    /// Name given in the script or editor.
    pub name: String,
    /// sRGB colour.
    pub rgb: [u8; 3],
    /// Light given off, as a multiple of the colour (0 = none).
    pub emissive: f32,
    /// Mirror-like reflection, 0 (matte) to 1.
    pub gloss: f32,
    /// Random brightness variation from voxel to voxel, 0 to 1.
    pub grain: f32,
    /// Physical material: the name of an engine material (weight, strength).
    pub base: String,
}

/// A named camera position looking at a target, in voxels.
#[derive(Clone, Debug, PartialEq)]
pub struct View {
    /// Name.
    pub name: String,
    /// Camera position.
    pub position: [f32; 3],
    /// Point the camera looks at.
    pub target: [f32; 3],
}

/// Lighting a model wants to be shown in.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Environment {
    /// Height of the sun above the horizon, degrees.
    pub sun_elevation: f32,
    /// Compass direction of the sun, degrees.
    pub sun_azimuth: f32,
    /// Brightness of the sun.
    pub sun_intensity: f32,
    /// Sky at the horizon, sRGB.
    pub horizon: [u8; 3],
    /// Sky straight up, sRGB.
    pub zenith: [u8; 3],
    /// Brightness of the sky.
    pub sky_intensity: f32,
    /// Fog per meter.
    pub fog: f32,
    /// Camera exposure.
    pub exposure: f32,
    /// Strength of the glow around bright things.
    pub bloom: f32,
}

impl Default for Environment {
    fn default() -> Self {
        Self {
            sun_elevation: 50.0,
            sun_azimuth: -40.0,
            sun_intensity: 2.6,
            horizon: [180, 206, 237],
            zenith: [111, 155, 220],
            sky_intensity: 1.0,
            fog: 0.005,
            exposure: 0.8,
            bloom: 0.06,
        }
    }
}

/// A voxel model.
#[derive(Clone, Debug, PartialEq)]
pub struct Model {
    /// Size in voxels (x, y = up, z).
    pub size: [u32; 3],
    /// Palette; voxel value `i` (1-based) is `palette[i - 1]`.
    pub palette: Vec<PaletteEntry>,
    /// 0 = empty, else palette index + 1. Order: `x + size.x * (z + size.z * y)`.
    pub voxels: Vec<u8>,
    /// Named cameras.
    pub views: Vec<View>,
    /// Lighting.
    pub environment: Environment,
}

/// Checks a model size.
pub fn check_size(size: [u32; 3]) -> Result<usize, String> {
    let volume = size.iter().map(|&s| u64::from(s)).product::<u64>();
    if size.iter().any(|&s| s == 0 || s > MAX_EDGE) {
        return Err(format!("model size {size:?} is out of range: each edge must be 1 to {MAX_EDGE} voxels"));
    }
    if volume > MAX_VOLUME {
        return Err(format!("model size {size:?} is too large: at most {MAX_VOLUME} voxels in all"));
    }
    Ok(volume as usize)
}

/// Loads a model: runs a `.rhai` script or reads a `.nvm` file. Errors are readable messages.
pub fn load(path: &Path) -> Result<Model, String> {
    let extension = path.extension().and_then(|e| e.to_str()).unwrap_or("").to_ascii_lowercase();
    match extension.as_str() {
        "rhai" => script::run_file(path),
        "nvm" => file::read(path),
        _ => Err(format!("{}: not a model (expected .rhai or .nvm)", path.display())),
    }
}
