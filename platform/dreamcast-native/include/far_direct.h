#ifndef DAYTONA_NATIVE_FAR_DIRECT_H
#define DAYTONA_NATIVE_FAR_DIRECT_H
#include <stddef.h>
#include <stdint.h>

/* Far direct (make NATIVE_FAR_DIRECT=1, render only): what a section of road sees past the arcade's 5x5 cell window,
 * as one precomputed file per course (tools/far_direct.py), drawn by a path of its own instead of as world instances
 * (NATIVE_FAR_LISTS). The asset set keeps the unsplit world pack and scenery file (the window and everything gameplay
 * reads are the arcade's); the file holds its own copy of the far faces: per block (a cell's faces some section sees
 * past the window) its strips in emission order, every face decision taken offline per section (which faces, the
 * side: back faces of the whole section left out, the rest under a header with PVR culling; the level of detail; one
 * binding a strip). Per frame the renderer takes the camera's section, tests each block it lists (its cell in the
 * window: drawn by the window; its bounds against the view), and writes the spans of the blocks it keeps.
 *
 * DNFD (courseN-far.dfd, far.dfd for course 0), little-endian, every table 32-byte aligned (from the file start):
 *   header: u32 magic 'DNFD', size, slot, sections, section_records, records, blocks, headers, spans, strips,
 *           vertices, entries, stage, flags (NM_FD_INDEXED), stream bytes, span references
 *   f32 x, y, z of each route-0 record (records)
 *   nm_fd_section_t per section; nm_fd_entry_t entries; nm_fd_block_t blocks; nm_fd_header_t headers;
 *   nm_fd_span_t spans (each distinct span once); u16 span references (per section its spans: the opaque ones,
 *   then the punch-through ones, each sorted by header); the stream: per strip nm_fd_strip_t then its vertices: nm_fd_vertex_t each (linear), or
 *   with NM_FD_INDEXED a u16 each, the block's mesh-local vertex of the world pack (whose nm_vertex_t has the same
 *   16 bytes), the strip padded to 4 bytes: no copy of the far faces' vertices.
 * The loader checks every index and offset; the renderer (model_submission.h, nm_render_far_direct_attach) writes
 * each strip's colour from the world's material bindings, once, and maps u, v with the header's class (its UV
 * mapping) as it writes them. */
#define NM_FD_MAGIC 0x44464e44u
#define NM_FD_INDEXED 1u
/* NM_FD_OBJECTS: after the stream, per section 8 u32: the scenery cells (a bit a cell) whose world objects the
 * section sees past the window. The scene draws those objects as if their cell were in the draw and near bitmaps
 * (render only: cones and every counter of the objects stay with the arcade's bitmaps). */
#define NM_FD_OBJECTS 2u
typedef struct {
    uint32_t block_first;       /* first entry: the section's blocks, most far pixels a face first */
    uint16_t block_count, op_spans;
    uint32_t span_first;        /* first span reference: the opaque spans, then the punch-through ones, by header */
    uint16_t pt_spans, zero;
} nm_fd_section_t;
typedef struct { uint16_t block, vertices; } nm_fd_entry_t; /* TA vertices of the block's spans in this section */
typedef struct {
    float bounds[6];            /* min x, y, z, max x, y, z of its faces (world space) */
    uint16_t cell, mesh;        /* NM_FD_INDEXED: the world pack's mesh of its faces, and that mesh's first vertex */
    uint32_t vertex_first;
} nm_fd_block_t;
typedef struct {
    uint16_t binding;           /* a world material binding of the header's class (header, UV mapping, depth class) */
    uint8_t list, cull, layer;  /* 0 opaque / 1 punch-through; 1: PVR culling of back faces; depth layer (DNM6) */
    uint8_t zero;
    uint16_t zero2;
} nm_fd_header_t;
typedef struct {
    uint32_t offset;            /* byte offset of its first strip in the stream */
    uint16_t block, header, strips, vertices;
} nm_fd_span_t;
typedef struct {
    uint16_t count, binding;    /* vertices (3 or more), the binding of its colour */
    uint32_t argb;              /* written at attach */
} nm_fd_strip_t;
typedef struct {
    float x, y, z;
    uint16_t u, v;              /* the vertex table's integers: mapped by the header's class when written */
} nm_fd_vertex_t;
_Static_assert(sizeof(nm_fd_section_t)==16 && sizeof(nm_fd_entry_t)==4 && sizeof(nm_fd_block_t)==32 &&
    sizeof(nm_fd_header_t)==8 && sizeof(nm_fd_span_t)==12 && sizeof(nm_fd_strip_t)==8 && sizeof(nm_fd_vertex_t)==16,
    "DNFD record sizes");
typedef struct {
    void *storage;
    unsigned slot, sections, section_records, records, blocks, headers, spans, strips, vertices, entries, stage, flags, refs;
    uint32_t stream_bytes;
    const float (*points)[3];
    const nm_fd_section_t *section;
    const nm_fd_entry_t *entry;
    const nm_fd_block_t *block;
    const nm_fd_header_t *header;
    const nm_fd_span_t *span;
    const uint16_t *ref;        /* span references */
    uint8_t *stream;
    const uint32_t (*object_cells)[8]; /* NM_FD_OBJECTS, else NULL */
    int attached;               /* the stream's colours are written (once a load) */
} nm_fd_pack_t;
/* Bytes of a strip of `count` vertices in the stream. */
static inline uint32_t nm_fd_strip_bytes(const nm_fd_pack_t *pack,unsigned count) {
    return pack->flags&NM_FD_INDEXED ? 8u+2u*((count+1u)&~1u) : 8u+16u*count;
}

#ifdef __cplusplus
extern "C" {
#endif
/* 1 loaded; 0 when the file is missing or wrong (the caller draws the window alone). slot: the course; stage: the
 * build's scenery material stage (the faces were chosen for it). */
int nm_fd_load(nm_fd_pack_t *pack,const char *path,unsigned slot,unsigned stage);
/* The same checks on a file already in memory (storage taken over: freed by nm_fd_unload). */
int nm_fd_open(nm_fd_pack_t *pack,void *storage,size_t size,unsigned slot,unsigned stage);
void nm_fd_unload(nm_fd_pack_t *pack);
#ifdef __cplusplus
}
#endif

/* The section of the route record nearest the camera (3D: a bridge and the road under it differ), as
 * include/far_lists.h. */
static inline unsigned nm_fd_section(const nm_fd_pack_t *pack,const float camera[3]) {
    unsigned best=0;
    float best_distance=3.0e38f;
    for(unsigned i=0;i<pack->records;++i) {
        const float dx=pack->points[i][0]-camera[0],dy=pack->points[i][1]-camera[1],dz=pack->points[i][2]-camera[2];
        const float d=dx*dx+dy*dy+dz*dz;
        if(d<best_distance) { best_distance=d; best=i; }
    }
    return best/pack->section_records;
}
#endif
