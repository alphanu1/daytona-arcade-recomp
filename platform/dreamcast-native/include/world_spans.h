#ifndef DAYTONA_NATIVE_WORLD_SPANS_H
#define DAYTONA_NATIVE_WORLD_SPANS_H
#include <stddef.h>
#include <stdint.h>
#include "far_direct.h"

/* World spans (make NATIVE_WORLD_SPANS=1, render only): the cell meshes of the arcade's 5x5 window from one
 * precomputed file per course (tools/world_spans.py), drawn by the far direct path's writers
 * (render/models/far_direct_emit.h) instead of as stream batches. The scene still makes the window's cell instances
 * (the window is the arcade's; gameplay reads it); the renderer takes a cell instance whose mesh the file holds as
 * that mesh's spans: no batch, point cache, face queue or stream record. Every per-face decision is taken offline:
 * the side (one-sided faces under a header with PVR culling, two-luma faces as two culled faces), the header, the
 * strips; per frame only: the cell kept or not (today's instance test), a level-of-detail group's level (today's
 * rule and state), a span's bounds against the view, and its cone ("the camera is behind every triangle": skipped).
 * A live specular face (its bindings change per frame) is a span a side, drawn with the frame's binding.
 * Meshes the file does not hold stay on today's paths: world objects, clocks, reels.
 *
 * DNWS (courseN-world.dws, world.dws for course 0), little-endian, every table 32-byte aligned (from the file start):
 *   header: u32 magic 'DNWS', size, slot, stage, flags (NM_FD_INDEXED), pack meshes, pack faces, cells, headers,
 *           spans, lods, strips, vertices, stream bytes, pack vertices, clusters
 *   u16 per world pack mesh: its cell record (NM_WS_NONE: not in the file)
 *   nm_ws_cell_t cells; nm_ws_lod_t lods; nm_fd_header_t headers; nm_ws_cluster_t clusters; nm_ws_span_t spans; the
 *   stream: far direct's strips
 *   (nm_fd_strip_t, then nm_fd_vertex_t each, or with NM_FD_INDEXED a u16 each: the mesh-local vertex of the world
 *   pack, the strip padded to 4 bytes).
 * A cell's spans: its opaque ones, then its punch-through ones, each sorted by header; then, per level-of-detail
 * group with a face, per level, the level's opaque and punch-through spans. The opaque and punch-through ones
 * ("plain") are tested against the view by cluster: neighbouring spans of one header that share their bounds (a
 * cluster by position, cut into spans by normal direction); a plain span without NM_WS_SAME takes the cell's next
 * cluster record. */
#define NM_WS_MAGIC 0x53574e44u
#define NM_WS_NONE 0xffffu
#define NM_WS_CONE 1u
#define NM_WS_SAME 2u       /* the bounds are those of the span before it (a cluster's spans: one test) */
#define NM_WS_LIVE 4u       /* one side of a live specular face: its binding (header, colour) is the frame's */
#define NM_WS_CELL_SHIFT 3 /* the span's cell record, in the flags above the three bits */
typedef struct {
    uint32_t span_first;
    uint16_t op_spans, pt_spans;
    uint32_t lod_first;
    uint16_t lod_count, mesh;
    uint32_t vertex_first;      /* the mesh's first vertex in the world pack (checked at attach) */
    uint32_t faces;             /* the mesh's faces (after the scenery stage selection: checked at attach) */
    uint32_t vertices;          /* TA vertices of all its spans, a group at its largest level */
    uint32_t cluster_first;     /* its plain spans' clusters, in span order */
} nm_ws_cell_t;
typedef struct {
    uint32_t span_first;
    uint8_t count[3][2];        /* per level: opaque spans, punch-through spans */
    uint16_t group;             /* the mesh's level-of-detail group (mesh-local, as the pack numbers them) */
    uint32_t zero;
} nm_ws_lod_t;
typedef struct { float bounds[6]; } nm_ws_cluster_t; /* min x, y, z, max x, y, z (world space; rounded outwards) */
/* One cache line. NM_WS_CONE: with a = axis (units of 1/32767; not exactly a unit vector) and v = apex - eye,
 * v.a > 0 and (v.a)^2 >= (cutoff/32767)^2 |a|^2 |v|^2 says every triangle of the span shows its back. */
typedef struct {
    union {
        float apex[3];
        struct { uint32_t face, side, zero; } live; /* NM_WS_LIVE: the face in its mesh; 0 its front, 1 its back */
    };
    int16_t axis[3], cutoff;
    uint32_t offset;            /* its first strip in the stream */
    uint16_t header, vertices, strips, flags; /* NM_WS_CONE, NM_WS_SAME, NM_WS_LIVE, cell << NM_WS_CELL_SHIFT */
} nm_ws_span_t;
_Static_assert(sizeof(nm_ws_cell_t)==32 && sizeof(nm_ws_lod_t)==16 && sizeof(nm_ws_span_t)==32 && sizeof(nm_ws_cluster_t)==24,
    "DNWS record sizes");
typedef struct {
    void *storage;
    unsigned slot, stage, flags, pack_meshes, pack_faces, pack_vertices, cells, headers, spans, lods, strips, vertices, clusters;
    uint32_t stream_bytes;
    const uint16_t *mesh_cell;
    const nm_ws_cell_t *cell;
    const nm_ws_lod_t *lod;
    const nm_fd_header_t *header;
    const nm_ws_cluster_t *cluster;
    const nm_ws_span_t *span;
    uint8_t *stream;
    int attached;               /* the stream's colours are written (once a load) */
} nm_ws_pack_t;
static inline uint32_t nm_ws_strip_bytes(const nm_ws_pack_t *pack,unsigned count) {
    return pack->flags&NM_FD_INDEXED ? 8u+2u*((count+1u)&~1u) : 8u+16u*count;
}
#ifdef __cplusplus
extern "C" {
#endif
/* 1 loaded; 0 when the file is missing or wrong (the world then takes today's paths). */
int nm_ws_load(nm_ws_pack_t *pack,const char *path,unsigned slot,unsigned stage);
int nm_ws_open(nm_ws_pack_t *pack,void *storage,size_t size,unsigned slot,unsigned stage);
void nm_ws_unload(nm_ws_pack_t *pack);
#ifdef __cplusplus
}
#endif
#endif
