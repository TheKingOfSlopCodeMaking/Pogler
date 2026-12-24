/*
 * nova_ffi.h - C ABI between the NOVA C++ engine and its Rust crates.
 *
 * Maintained by hand alongside Rust/nova_ffi/src/lib.rs. Any change to a signature,
 * struct layout or constant must update both files and bump NOVA_FFI_ABI_VERSION.
 *
 * Boundary rules (Docs/Architecture.md, "C++ / Rust boundary"):
 *   - Only plain C data and raw pointers cross. No C++ exceptions, no Rust panics.
 *   - Fallible functions return NovaStatus; NOVA_STATUS_OK (0) is success.
 *   - Ownership is stated on every function. Strings returned by Rust are static
 *     unless a function says otherwise; never free them.
 */
#ifndef NOVA_FFI_H
#define NOVA_FFI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Version of this ABI. Must equal nova_ffi_abi_version() at runtime. */
#define NOVA_FFI_ABI_VERSION 6u

typedef int32_t NovaStatus;

#define NOVA_STATUS_OK               0 /* Success. */
#define NOVA_STATUS_NULL_POINTER     1 /* A required pointer argument was null. */
#define NOVA_STATUS_OUT_OF_BOUNDS    2 /* A coordinate or index was out of range. */
#define NOVA_STATUS_INVALID_ARGUMENT 3 /* Any other invalid argument (e.g. zero-sized chunk). */
#define NOVA_STATUS_IO_ERROR            4 /* A file could not be read or written. */
#define NOVA_STATUS_CORRUPT_DATA        5 /* Bad magic, checksum mismatch or malformed data. */
#define NOVA_STATUS_UNSUPPORTED_VERSION 6 /* Data from an incompatible format version. */

/* Chunk dimensions in voxels. */
typedef struct NovaChunkDims {
    uint32_t x;
    uint32_t y;
    uint32_t z;
} NovaChunkDims;

/* Returns the ABI version the Rust library was built with. */
uint32_t nova_ffi_abi_version(void);

/* Returns a static, NUL-terminated UTF-8 description of the Rust library build.
 * Valid for the lifetime of the process. Do not free. */
const char* nova_ffi_build_info(void);

/* Returns a static, NUL-terminated name for a status code. Do not free. */
const char* nova_ffi_status_string(NovaStatus status);

/* Engine voxel edge length in meters: fixed default of 2.5 cm.
 * Must equal nova::voxel::kDefaultVoxelSize; the engine checks this at startup. */
#define NOVA_VOXEL_SIZE_METERS 0.025f
float nova_voxel_size_meters(void);

/* Computes the linear storage index of voxel (x, y, z) in a chunk of size `dims`.
 * Layout is XZY: index = x + dims.x * (z + dims.z * y).
 *
 * out_index: must point to a writable uint64_t; written only on success.
 * Returns NOVA_STATUS_OK, NOVA_STATUS_NULL_POINTER, NOVA_STATUS_INVALID_ARGUMENT
 * (zero-sized dimension or volume overflow) or NOVA_STATUS_OUT_OF_BOUNDS. */
NovaStatus nova_voxel_linear_index(NovaChunkDims dims, uint32_t x, uint32_t y, uint32_t z,
                                   uint64_t* out_index);


/* ---------------------------------------------------------------------------------------
 * Procedural terrain (Rust crate world_generation). Added in ABI version 2.
 *
 * Ownership: nova_terrain_create returns an owning pointer; release it with exactly one
 * nova_terrain_destroy. A generator is immutable after creation: the height and chunk
 * functions may be called concurrently from any number of threads.
 * --------------------------------------------------------------------------------------- */

typedef struct NovaTerrainMaterials {
    uint16_t stone;
    uint16_t dirt;
    uint16_t grass;
    uint16_t sand;
    uint16_t snow;
} NovaTerrainMaterials;

typedef struct NovaTerrainDesc {
    uint64_t seed;                  /* same seed => same terrain, forever */
    NovaTerrainMaterials materials; /* engine material ids to write (0 is air) */
} NovaTerrainDesc;

typedef struct NovaTerrainGenerator NovaTerrainGenerator; /* opaque */

/* Writes an owning pointer to *out_generator. NULL arguments -> NOVA_STATUS_NULL_POINTER. */
NovaStatus nova_terrain_create(const NovaTerrainDesc* desc, NovaTerrainGenerator** out_generator);

/* Releases a generator. NULL is ignored. No other thread may be using it. */
void nova_terrain_destroy(NovaTerrainGenerator* generator);

/* Surface height (voxels) of global column (x, z): voxels with y < height are solid. */
NovaStatus nova_terrain_surface_height(const NovaTerrainGenerator* generator, int32_t x, int32_t z,
                                       int32_t* out_height);

/* Fills out_materials (XZY order, out_len = dims.x*dims.y*dims.z) with chunk (cx, cy, cz).
 * out_solid_count may be NULL. Returns NOVA_STATUS_INVALID_ARGUMENT for zero dims or a wrong
 * out_len, NOVA_STATUS_OUT_OF_BOUNDS if the chunk exceeds the 32-bit voxel range.
 * Outputs are written only on success. */
NovaStatus nova_terrain_generate_chunk(const NovaTerrainGenerator* generator, NovaChunkDims dims, int32_t cx,
                                       int32_t cy, int32_t cz, uint16_t* out_materials, size_t out_len,
                                       uint32_t* out_solid_count);


/* ---------------------------------------------------------------------------------------
 * World files (Rust crate world_format). Added in ABI version 3. Format: see
 * Rust/world_format/src/lib.rs and Docs/WorldFormat.md.
 *
 * Ownership: writer and reader handles are allocated by Rust; release each with exactly one
 * call to its _destroy function. Handles are not thread-safe (one thread at a time).
 * Paths are NUL-terminated UTF-8. Chunk material buffers are XZY, chunk_edge^3 entries;
 * Rust copies input buffers and never keeps pointers to caller memory.
 * --------------------------------------------------------------------------------------- */

typedef struct NovaWorldHeader {
    uint32_t chunk_edge;    /* voxels per chunk edge */
    uint32_t voxel_size_um; /* voxel edge in micrometres (25000 = 2.5 cm) */
    uint64_t seed;          /* world generator seed */
} NovaWorldHeader;

typedef struct NovaWorldWriter NovaWorldWriter; /* opaque */
typedef struct NovaWorldReader NovaWorldReader; /* opaque */

NovaStatus nova_world_writer_create(const NovaWorldHeader* header, NovaWorldWriter** out_writer);
NovaStatus nova_world_writer_add_chunk(NovaWorldWriter* writer, int32_t cx, int32_t cy, int32_t cz,
                                       const uint16_t* materials, size_t len);
/* Writes <path>.tmp, then atomically replaces <path>. */
NovaStatus nova_world_writer_write(const NovaWorldWriter* writer, const char* path_utf8);
void nova_world_writer_destroy(NovaWorldWriter* writer);

/* Reads and validates the whole file. Errors: NOVA_STATUS_IO_ERROR, NOVA_STATUS_CORRUPT_DATA,
 * NOVA_STATUS_UNSUPPORTED_VERSION, NOVA_STATUS_INVALID_ARGUMENT. */
NovaStatus nova_world_reader_open(const char* path_utf8, NovaWorldReader** out_reader);
NovaStatus nova_world_reader_header(const NovaWorldReader* reader, NovaWorldHeader* out_header);
size_t nova_world_reader_chunk_count(const NovaWorldReader* reader);
NovaStatus nova_world_reader_chunk(const NovaWorldReader* reader, size_t index, int32_t* out_cx, int32_t* out_cy,
                                   int32_t* out_cz, uint16_t* out_materials, size_t len);
void nova_world_reader_destroy(NovaWorldReader* reader);

/* ---------------------------------------------------------------------------------------
 * Structural analysis (Rust crate voxel_processing, module structure). Added in ABI version 4.
 * Finds what falls after damage: components cut loose from everything that holds them
 * (detached) and structural parts reaching too far from their supports (overstressed).
 *
 * Voxel classes: 0 = air, 1 = natural ground, 2..254 = structural class (span limit in
 * class_max_span), 255 = unknown content (anchors / supports whatever touches it).
 * The region is a grid of cubic blocks (X fastest, then Z, then Y), each uniform or dense
 * (block_edge^3 classes, XZY). Outside the region is unknown, except through open faces.
 *
 * Ownership: the analyzer is allocated by Rust; release it with one nova_structure_destroy.
 * Use it from one thread at a time. nova_structure_analyze reads the caller's memory only
 * during the call; results stay in the analyzer until the next analysis or destruction.
 * --------------------------------------------------------------------------------------- */

#define NOVA_FACE_POS_X 0x01u
#define NOVA_FACE_NEG_X 0x02u
#define NOVA_FACE_POS_Y 0x04u
#define NOVA_FACE_NEG_Y 0x08u
#define NOVA_FACE_POS_Z 0x10u
#define NOVA_FACE_NEG_Z 0x20u

typedef struct NovaStructureRegion {
    int32_t origin[3];               /* world voxel coordinate of block (0,0,0)'s min corner */
    uint32_t blocks[3];              /* region size in blocks */
    uint32_t block_edge;             /* voxels per block edge: a power of two, 1..256 */
    const uint8_t* block_uniform;    /* per block: class of a uniform block */
    const uint8_t* const* block_data;/* per block: block_edge^3 classes, or NULL if uniform */
    uint8_t open_faces;              /* NOVA_FACE_* bits: outside is open air there */
} NovaStructureRegion;

typedef struct NovaStructureSettings {
    int32_t ground_y;               /* world voxel y below which everything is ground */
    uint64_t max_cluster_voxels;    /* larger connected components are anchored */
    uint64_t max_structure_voxels;  /* of a larger structure only this much around the damage is analysed; what stands beyond it holds it; 0: only look for what is cut loose (much quicker) */
    const uint16_t* class_max_span; /* 256 entries: span limit in voxels per class */
    /* Load check (since ABI version 5): parts too heavy for the cross-section left under them
     * break off. NULL for either table skips the check. */
    const float* class_density;     /* 256 entries: kg/m^3 per class, or NULL */
    const float* class_strength;    /* 256 entries: Pa at which a class breaks, or NULL */
    float voxel_size;               /* meters; must be positive if the check runs */
} NovaStructureSettings;

typedef struct NovaStructureDamage {
    double center[3]; /* world voxel space */
    double radius;    /* voxels */
} NovaStructureDamage;

typedef struct NovaStructureCluster {
    int32_t min[3];       /* bounding box minimum, world voxel coordinates */
    uint32_t size[3];     /* bounding box size */
    uint64_t voxel_count;
    uint32_t kind;        /* 0 = detached, 1 = overstressed, 2 = overloaded, 3 = crushed layer */
} NovaStructureCluster;

typedef struct NovaStructureStats {
    uint64_t seeds;
    uint64_t connectivity_voxels;
    uint64_t structure_voxels;
    uint64_t microseconds;
} NovaStructureStats;

typedef struct NovaStructureAnalyzer NovaStructureAnalyzer; /* opaque */

NovaStatus nova_structure_create(NovaStructureAnalyzer** out_analyzer);
void nova_structure_destroy(NovaStructureAnalyzer* analyzer);
/* damage may be NULL when damage_count is 0; out_stats may be NULL. Errors:
 * NOVA_STATUS_NULL_POINTER, NOVA_STATUS_INVALID_ARGUMENT (malformed region). */
NovaStatus nova_structure_analyze(NovaStructureAnalyzer* analyzer, const NovaStructureRegion* region,
                                  const NovaStructureSettings* settings, const NovaStructureDamage* damage,
                                  size_t damage_count, NovaStructureStats* out_stats);
size_t nova_structure_cluster_count(const NovaStructureAnalyzer* analyzer);
NovaStatus nova_structure_cluster(const NovaStructureAnalyzer* analyzer, size_t index, NovaStructureCluster* out_cluster);
/* out_xyz holds len = 3 * voxel_count int32 values (x, y, z per voxel). */
NovaStatus nova_structure_cluster_voxels(const NovaStructureAnalyzer* analyzer, size_t index, int32_t* out_xyz,
                                         size_t len);

/* ---- Voxel models (crate voxel_model) -----------------------------------------------------
 * Load (runs a .rhai modelling script or reads a .nvm file) or create from C++ data, query, save,
 * destroy. The caller owns the handle until nova_model_destroy. Different handles may be used on
 * different threads at the same time. Names are NUL-terminated UTF-8. */
#define NOVA_MODEL_NAME_LEN 48

typedef struct NovaModelEnvironment {
    float sun_elevation; /* degrees */
    float sun_azimuth;
    float sun_intensity;
    float sky_intensity;
    float fog; /* per meter */
    float exposure;
    float bloom;
    uint8_t horizon[3]; /* sRGB */
    uint8_t zenith[3];
    uint8_t reserved[2];
} NovaModelEnvironment;

typedef struct NovaModelInfo {
    uint32_t size[3]; /* voxels; y is up */
    uint32_t palette_count;
    uint32_t view_count;
    NovaModelEnvironment environment;
} NovaModelInfo;

typedef struct NovaModelColor {
    char name[NOVA_MODEL_NAME_LEN];
    char base[NOVA_MODEL_NAME_LEN]; /* engine material it behaves like */
    float emissive;
    float gloss;
    float grain;
    uint8_t rgb[3]; /* sRGB */
    uint8_t reserved;
} NovaModelColor;

typedef struct NovaModelView {
    char name[NOVA_MODEL_NAME_LEN];
    float position[3]; /* voxels */
    float target[3];
} NovaModelView;

typedef struct NovaModel NovaModel; /* opaque */

/* NOVA_STATUS_CORRUPT_DATA: the script or file has a mistake; *out_model then only holds the
 * explanation (nova_model_message) and must still be destroyed. */
NovaStatus nova_model_load(const char* path, NovaModel** out_model);
/* voxels: size x * y * z bytes, x + size.x * (z + size.z * y); 0 = empty, else palette index + 1. */
NovaStatus nova_model_create(const NovaModelInfo* info, const NovaModelColor* palette, const NovaModelView* views,
                             const uint8_t* voxels, NovaModel** out_model);
void nova_model_destroy(NovaModel* model);
const char* nova_model_message(const NovaModel* model);
NovaStatus nova_model_info(const NovaModel* model, NovaModelInfo* out_info);
NovaStatus nova_model_color(const NovaModel* model, uint32_t index, NovaModelColor* out_color);
NovaStatus nova_model_view(const NovaModel* model, uint32_t index, NovaModelView* out_view);
const uint8_t* nova_model_voxels(const NovaModel* model); /* valid until destroy */
NovaStatus nova_model_save(NovaModel* model, const char* path); /* .nvm; errors: IO_ERROR + message */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* NOVA_FFI_H */
