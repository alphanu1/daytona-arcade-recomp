#ifndef DAYTONA_NATIVE_FAR_DIRECT_EMIT_H
#define DAYTONA_NATIVE_FAR_DIRECT_EMIT_H
/* The far direct path's writers (include/far_direct.h), shared by the renderer (model_submission.h, NM_FAR_DIRECT:
 * store queues to the TA) and the host check (tests/far_direct_host.c: a buffer). The includer defines
 *   FD_PUT(flags, x, y, z, u, v, argb): one TA vertex (eight words; oargb 0; u, v floats).
 * The whole path's SH-4 form is nm_fd_put_strip_sh4 (bench C20's FTRV + FSRRA, both stream forms), checked against
 * the C form before the first frame (sq_fd_strip_check); the clip path stays C. Render only: nothing here is word-exact with the stream path (the far blocks are not the arcade's). */
#include <stddef.h>
#include <stdint.h>
#include "far_direct.h"
#ifdef __DREAMCAST__
#include <sh4zam/shz_sh4zam.h>
#endif

/* Host tools name the strip triangle a vertex closes (tests/stream_sim: the pack face it draws). */
#ifndef FD_TRIANGLE
#define FD_TRIANGLE(strip,triangle) ((void)0)
#endif
#ifndef FD_VERTEX
#define FD_VERTEX 0xe0000000u     /* PVR_CMD_VERTEX */
#define FD_VERTEX_EOL 0xf0000000u /* PVR_CMD_VERTEX_EOL */
#endif

/* A frame's view of the world: TA x = cx + X*sx/Z, TA y = cy - Y*sy/Z, z = depth/Z for the view-space point
 * (X, Y, Z) = m * p (column-major 3x4, as the world instance's matrix); sx, sy the focus times the screen factors
 * (640/496 and 480/384, as the stream path's writers), cx, cy the centre in TA pixels. The clip path keeps
 * near <= Z <= far and TA x, y inside the guard box. The whole path (blocks inside the guard box) takes the same
 * projection as one 4x4 (`project`): rows X*sx + Z*cx, Z*cy - Y*sy, Z, Z, so that TA x, y are row 0, 1 times
 * 1/Z: one FTRV and FSRRA a vertex on the SH4. */
typedef struct {
    _Alignas(32) float project[16]; /* nm_fd_view_project: the whole path's 4x4 (column-major, XMTRX on the SH4) */
    float m[12];
    float sx, sy, cx, cy;
    float near_z, far_z;
    float guard[4];           /* left, right, top, bottom (TA pixels): the clip path's box */
    float screen[4];          /* the same of the view itself: a block wholly beyond one of its sides is not drawn */
    float clip[6][4];         /* nm_fd_view_project: the clip path's planes, a.(X, Y, Z, 1) >= 0 inside (view space) */
} nm_fd_view_t;

static inline void nm_fd_transform(const nm_fd_view_t *view,const float p[3],float out[3]) {
    const float *const m=view->m;
#ifdef __DREAMCAST__
    out[0]=shz_dot8f(p[0],p[1],p[2],1.0f,m[0],m[3],m[6],m[9]);
    out[1]=shz_dot8f(p[0],p[1],p[2],1.0f,m[1],m[4],m[7],m[10]);
    out[2]=shz_dot8f(p[0],p[1],p[2],1.0f,m[2],m[5],m[8],m[11]);
#else
    out[0]=p[0]*m[0]+p[1]*m[3]+p[2]*m[6]+m[9];
    out[1]=p[0]*m[1]+p[1]*m[4]+p[2]*m[7]+m[10];
    out[2]=p[0]*m[2]+p[1]*m[5]+p[2]*m[8]+m[11];
#endif
}
static inline void nm_fd_view_project(nm_fd_view_t *view) {
    for(unsigned j=0;j<4;++j) {
        const float X=view->m[3*j],Y=view->m[3*j+1],Z=view->m[3*j+2];
        view->project[4*j]=X*view->sx+Z*view->cx;
        view->project[4*j+1]=Z*view->cy-Y*view->sy;
        view->project[4*j+2]=Z;
        view->project[4*j+3]=Z;
    }
    /* near, far, then the guard box's left, right, top, bottom: Z - near, far - Z, X sx - (left - cx) Z, ... */
    const float planes[6][4]={{0,0,1.0f,-view->near_z},{0,0,-1.0f,view->far_z},
        {view->sx,0,-(view->guard[0]-view->cx),0},{-view->sx,0,view->guard[1]-view->cx,0},
        {0,-view->sy,-(view->guard[2]-view->cy),0},{0,view->sy,view->guard[3]-view->cy,0}};
    for(unsigned k=0;k<6;++k) for(unsigned j=0;j<4;++j) view->clip[k][j]=planes[k][j];
}
static inline float nm_fd_inverse(float z) {
#ifdef __DREAMCAST__
    return shz_invf_fsrra(z);
#else
    return 1.0f/z;
#endif
}

/* 0 outside the view (every corner beyond one side of the screen, the near or the far plane), 1 a corner beyond the
 * near plane, the far plane or the guard box (the clip path), 2 inside: the eight corners of the bounds. */
static inline unsigned nm_fd_classify(const nm_fd_view_t *view,const float b[6]) {
    unsigned all_out=0x3fu,any_out=0;
    for(unsigned c=0;c<8;++c) {
        const float p[3]={b[c&1u ? 3 : 0],b[c&2u ? 4 : 1],b[c&4u ? 5 : 2]};
        float q[3];
        nm_fd_transform(view,p,q);
        const float X=q[0]*view->sx,Y=-q[1]*view->sy,Z=q[2];
        const unsigned screen=(Z<view->near_z ? 1u : 0u)|(Z>view->far_z ? 2u : 0u)|
            (X<(view->screen[0]-view->cx)*Z ? 4u : 0u)|(X>(view->screen[1]-view->cx)*Z ? 8u : 0u)|
            (Y<(view->screen[2]-view->cy)*Z ? 16u : 0u)|(Y>(view->screen[3]-view->cy)*Z ? 32u : 0u);
        const unsigned guard=(Z<view->near_z || Z>view->far_z || X<(view->guard[0]-view->cx)*Z ||
            X>(view->guard[1]-view->cx)*Z || Y<(view->guard[2]-view->cy)*Z || Y>(view->guard[3]-view->cy)*Z);
        all_out&=screen; any_out|=guard;
    }
    return all_out ? 0u : any_out ? 1u : 2u;
}

/* A header's drawing constants: its depth factor and its class's UV mapping (u word = (u - origin) * scale, as the
 * game's corner writer forms it from the vertex table's integers). */
typedef struct { float depth, origin[2], scale[2]; } nm_fd_mapping_t;
static inline float nm_fd_u(const nm_fd_mapping_t *map,unsigned u) { return ((float)u-map->origin[0])*map->scale[0]; }
static inline float nm_fd_v(const nm_fd_mapping_t *map,unsigned v) { return ((float)v-map->origin[1])*map->scale[1]; }

/* A strip's vertex n: linear (base NULL: the stream's own) or indexed (the block's world pack vertices). */
static inline const nm_fd_vertex_t *nm_fd_vertex(const nm_fd_strip_t *strip,const nm_fd_vertex_t *base,unsigned n) {
    return base ? base+((const uint16_t *)(const void *)(strip+1))[n] : (const nm_fd_vertex_t *)(const void *)(strip+1)+n;
}
static inline const nm_fd_strip_t *nm_fd_next(const nm_fd_strip_t *strip,const nm_fd_vertex_t *base) {
    const unsigned count=strip->count;
    return (const nm_fd_strip_t *)(const void *)((const uint8_t *)(strip+1)+(base ? 2u*((count+1u)&~1u) : 16u*count));
}

/* A vertex of a block the view holds whole: x, y, z, u, v words. On the SH4 XMTRX holds view->project (the caller
 * loads it: sq_fd_submit, the check) and the forms are FTRV of (p, 1), FSRRA of W*W, the products: the operations
 * of nm_fd_put_strip_sh4, in the same order on the same values (every word equal: sq_fd_strip_check). */
static inline void nm_fd_vertex_words(const nm_fd_view_t *view,const nm_fd_mapping_t *map,const nm_fd_vertex_t *vertex,
        float out[5]) {
#ifdef __DREAMCAST__
    (void)view;
    const shz_vec4_t r=shz_xmtrx_transform_vec4(shz_vec4_init(vertex->x,vertex->y,vertex->z,1.0f));
    const float X=r.x,Y=r.y,W=r.w;
    const float w=shz_inv_sqrtf_fsrra(W*W);
#else
    const float *const P=view->project;
    const float X=P[0]*vertex->x+P[4]*vertex->y+P[8]*vertex->z+P[12];
    const float Y=P[1]*vertex->x+P[5]*vertex->y+P[9]*vertex->z+P[13];
    const float W=P[3]*vertex->x+P[7]*vertex->y+P[11]*vertex->z+P[15];
    const float w=1.0f/W;
#endif
    out[0]=X*w; out[1]=Y*w; out[2]=w*map->depth;
    out[3]=nm_fd_u(map,vertex->u); out[4]=nm_fd_v(map,vertex->v);
}
/* One strip of a block the view holds whole: every vertex transformed, projected and written (the C form; the
 * console's renderer takes nm_fd_put_strip_sh4). */
static inline const nm_fd_strip_t *nm_fd_put_strip(const nm_fd_strip_t *strip,const nm_fd_view_t *view,
        const nm_fd_mapping_t *map,const nm_fd_vertex_t *base) {
    const unsigned count=strip->count;
    const uint32_t argb=strip->argb;
    for(unsigned v=0;v<count;++v) {
        float words[5];
        nm_fd_vertex_words(view,map,nm_fd_vertex(strip,base,v),words);
        FD_TRIANGLE(strip,v>=2u ? v-2u : 0u);
        FD_PUT(v+1u==count ? FD_VERTEX_EOL : FD_VERTEX,words[0],words[1],words[2],words[3],words[4],argb);
    }
    return nm_fd_next(strip,base);
}
#ifdef __DREAMCAST__
/* The SH-4 form of nm_fd_put_strip: vertex k to the store queue ending at a (k even) or b (k odd), the two the
 * caller's target alternates between; a, b are the queues' end addresses (target + 32). XMTRX holds view->project.
 * Per vertex 33 instructions: three position loads and the u, v word, FTRV, u and v through FPUL ((u - origin) *
 * scale), FSRRA of W*W, x = X*w, y = Y*w, z = w*depth, the eight words stored backwards and the queue flushed.
 * NM_FD_PUT_LINEAR: the stream's 16-byte vertices (%[p] runs through them); NM_FD_PUT_INDEXED: %[p] from the next
 * u16 index (base + 16 * index). Clobbers r1-r3, fr0-fr11, fpul. */
#define NM_FD_VERTEX_ASM(load,flags_setup,flags) \
    load \
    "fmov.s @%[p]+,fr8\n\t" \
    "fmov.s @%[p]+,fr9\n\t" \
    "fmov.s @%[p]+,fr10\n\t" \
    "fldi1 fr11\n\t" \
    "mov.l @%[p]+,r2\n\t" \
    "ftrv xmtrx,fv8\n\t" \
    "extu.w r2,r3\n\t" \
    "lds r3,fpul\n\t" \
    "shlr16 r2\n\t" \
    "float fpul,fr0\n\t" \
    "lds r2,fpul\n\t" \
    "fsub fr4,fr0\n\t" \
    "float fpul,fr1\n\t" \
    "fmul fr6,fr0\n\t" \
    "fsub fr5,fr1\n\t" \
    "mov %[a],r1\n\t" \
    "fmul fr7,fr1\n\t" \
    "mov %[b],%[a]\n\t" \
    "mov r1,%[b]\n\t" \
    "mov.l %[zero],@-r1\n\t" \
    "mov.l %[argb],@-r1\n\t" \
    "fmul fr11,fr11\n\t" \
    "fmov.s fr1,@-r1\n\t" \
    "fsrra fr11\n\t" \
    "fmov.s fr0,@-r1\n\t" \
    "fmul fr11,fr8\n\t" \
    "fmul fr11,fr9\n\t" \
    "fmul fr2,fr11\n\t" \
    "fmov.s fr11,@-r1\n\t" \
    "fmov.s fr9,@-r1\n\t" \
    flags_setup \
    "fmov.s fr8,@-r1\n\t" \
    "mov.l " flags ",@-r1\n\t" \
    "pref @r1\n\t"
#define NM_FD_LINEAR ""
#define NM_FD_INDEXED_LOAD \
    "mov.w @%[idx]+,%[p]\n\t" \
    "extu.w %[p],%[p]\n\t" \
    "shll2 %[p]\n\t" \
    "shll2 %[p]\n\t" \
    "add %[base],%[p]\n\t"
#define NM_FD_STRINGIFY_(x) #x
#define NM_FD_STRINGIFY(x) NM_FD_STRINGIFY_(x)
/* the span writer's: the mapping pointer's register (%[p] there) becomes the vertex pointer. (W2: a prefetch of
 * the vertex three indices on, eight instructions more, measured no gain on the console and is not here.) */
#define NM_FD_SPAN_INDEXED_LOAD \
    "mov.w @%[idx]+,%[p]\n\t" \
    "extu.w %[p],%[p]\n\t" \
    "shll2 %[p]\n\t" \
    "shll2 %[p]\n\t" \
    "add %[base],%[p]\n\t"
#define NM_FD_EOL_ASM "mov #-16,r2\n\tshll16 r2\n\tshll8 r2\n\t" /* PVR_CMD_VERTEX_EOL in r2 */
#define NM_FD_MAP_ASM \
    "fmov.s @%[m]+,fr2\n\t" \
    "fmov.s @%[m]+,fr4\n\t" \
    "fmov.s @%[m]+,fr5\n\t" \
    "fmov.s @%[m]+,fr6\n\t" \
    "fmov.s @%[m],fr7\n\t"
#define NM_FD_CLOBBERS "r1","r2","r3","fr0","fr1","fr2","fr3","fr4","fr5","fr6","fr7","fr8","fr9","fr10","fr11", \
    "fpul","t","memory"
static inline __attribute__((always_inline)) const nm_fd_strip_t *nm_fd_put_strip_sh4(const nm_fd_strip_t *strip,
        const nm_fd_vertex_t *base,const nm_fd_mapping_t *map,uintptr_t a,uintptr_t b) {
    _Static_assert(offsetof(nm_fd_vertex_t,u)==12 && offsetof(nm_fd_vertex_t,v)==14 && sizeof(nm_fd_vertex_t)==16,
        "the vertex loads");
    _Static_assert(offsetof(nm_fd_mapping_t,origin)==4 && offsetof(nm_fd_mapping_t,scale)==12,"the mapping loads");
    _Static_assert(FD_VERTEX_EOL==0xf0000000u,"NM_FD_EOL_ASM");
    unsigned middle=strip->count-1u; /* count >= 3: the loop runs at least twice */
    const uint32_t argb=strip->argb,vertex=FD_VERTEX,zero=0;
    const float *m=&map->depth;
    if(!base) {
        const nm_fd_vertex_t *p=(const nm_fd_vertex_t *)(const void *)(strip+1);
        asm volatile(
            NM_FD_MAP_ASM
            "1:\n\t"
            NM_FD_VERTEX_ASM(NM_FD_LINEAR,"","%[vertex]")
            "dt %[n]\n\t"
            "bf 1b\n\t"
            NM_FD_VERTEX_ASM(NM_FD_LINEAR,NM_FD_EOL_ASM,"r2")
            : [p] "+r" (p), [n] "+r" (middle), [m] "+r" (m), [a] "+r" (a), [b] "+r" (b)
            : [argb] "r" (argb), [vertex] "r" (vertex), [zero] "r" (zero)
            : NM_FD_CLOBBERS);
        return (const nm_fd_strip_t *)(const void *)p;
    }
    const uint16_t *idx=(const uint16_t *)(const void *)(strip+1);
    uintptr_t p;
    asm volatile(
        NM_FD_MAP_ASM
        "1:\n\t"
        NM_FD_VERTEX_ASM(NM_FD_INDEXED_LOAD,"","%[vertex]")
        "dt %[n]\n\t"
        "bf 1b\n\t"
        NM_FD_VERTEX_ASM(NM_FD_INDEXED_LOAD,NM_FD_EOL_ASM,"r2")
        : [p] "=&r" (p), [idx] "+r" (idx), [n] "+r" (middle), [m] "+r" (m), [a] "+r" (a), [b] "+r" (b)
        : [base] "r" (base), [argb] "r" (argb), [vertex] "r" (vertex), [zero] "r" (zero)
        : NM_FD_CLOBBERS);
    (void)p;
    return nm_fd_next(strip,base);
}
/* Every strip of a span the view holds whole, in one loop (W2: the strip-by-strip form above left the compiler a
 * prologue of stack traffic a strip, at 3.7 vertices a strip). The vertex is NM_FD_VERTEX_ASM's with the zero word
 * from r3; a strip costs seven instructions (its count and colour, the loop ends); the mapping is loaded once a
 * span. Linear: the stream is prefetched NM_FD_SPAN_AHEAD bytes past the vertex being read. `target` is the store
 * queue written last (pvr_dr_addr); returns the one written last by the span. *next: the strip after the span.
 * XMTRX holds view->project. */
#define NM_FD_SPAN_AHEAD 120
#define NM_FD_SPAN_VERTEX_ASM(load,flags_setup,flags) \
    load \
    "fmov.s @%[p]+,fr8\n\t" \
    "fmov.s @%[p]+,fr9\n\t" \
    "fmov.s @%[p]+,fr10\n\t" \
    "fldi1 fr11\n\t" \
    "mov.l @%[p]+,r2\n\t" \
    "ftrv xmtrx,fv8\n\t" \
    "extu.w r2,r3\n\t" \
    "lds r3,fpul\n\t" \
    "shlr16 r2\n\t" \
    "float fpul,fr0\n\t" \
    "lds r2,fpul\n\t" \
    "fsub fr4,fr0\n\t" \
    "float fpul,fr1\n\t" \
    "fmul fr6,fr0\n\t" \
    "fsub fr5,fr1\n\t" \
    "mov %[a],r1\n\t" \
    "fmul fr7,fr1\n\t" \
    "mov %[b],%[a]\n\t" \
    "mov #0,r3\n\t" \
    "mov r1,%[b]\n\t" \
    "mov.l r3,@-r1\n\t" \
    "mov.l %[argb],@-r1\n\t" \
    "fmul fr11,fr11\n\t" \
    "fmov.s fr1,@-r1\n\t" \
    "fsrra fr11\n\t" \
    "fmov.s fr0,@-r1\n\t" \
    "fmul fr11,fr8\n\t" \
    "fmul fr11,fr9\n\t" \
    "fmul fr2,fr11\n\t" \
    "fmov.s fr11,@-r1\n\t" \
    "fmov.s fr9,@-r1\n\t" \
    flags_setup \
    "fmov.s fr8,@-r1\n\t" \
    "mov.l " flags ",@-r1\n\t" \
    "pref @r1\n\t"
#define NM_FD_SPAN_CLOBBERS "r1","r2","r3","fr0","fr1","fr2","fr4","fr5","fr6","fr7","fr8","fr9","fr10","fr11", \
    "fpul","t","memory"
#define NM_FD_SPAN_PREFETCH "pref @%[m]\n\t" "add #16,%[m]\n\t"
static __attribute__((noinline)) uint32_t nm_fd_put_span_sh4(const nm_fd_strip_t *strip,unsigned strips,
        const nm_fd_vertex_t *base,const nm_fd_mapping_t *map,uint32_t target,const nm_fd_strip_t **next) {
    uintptr_t a=(uintptr_t)(target^32u)+32u,b=(uintptr_t)target+32u;
    uintptr_t m=(uintptr_t)&map->depth; /* the mapping; then the linear stream's prefetch address, or the vertex */
    const uint32_t vertex=FD_VERTEX;
    uint32_t argb,n;
    if(!base) {
        const uint8_t *p=(const uint8_t *)(const void *)strip;
        asm volatile(
            NM_FD_MAP_ASM
            "mov %[p],%[m]\n\t"
            "add #" NM_FD_STRINGIFY(NM_FD_SPAN_AHEAD) ",%[m]\n\t"
            "0:\n\t"
            "mov.l @%[p]+,%[n]\n\t"
            "mov.l @%[p]+,%[argb]\n\t"
            "extu.w %[n],%[n]\n\t"
            "add #8,%[m]\n\t"
            "add #-1,%[n]\n\t"
            "1:\n\t"
            NM_FD_SPAN_PREFETCH
            NM_FD_SPAN_VERTEX_ASM(NM_FD_LINEAR,"","%[vertex]")
            "dt %[n]\n\t"
            "bf 1b\n\t"
            NM_FD_SPAN_PREFETCH
            NM_FD_SPAN_VERTEX_ASM(NM_FD_LINEAR,NM_FD_EOL_ASM,"r2")
            "dt %[s]\n\t"
            "bf 0b\n\t"
            : [p] "+r" (p), [s] "+r" (strips), [m] "+r" (m), [a] "+r" (a), [b] "+r" (b), [n] "=&r" (n), [argb] "=&r" (argb)
            : [vertex] "r" (vertex)
            : NM_FD_SPAN_CLOBBERS);
        *next=(const nm_fd_strip_t *)(const void *)p;
        return (uint32_t)b-32u;
    }
    const uint8_t *idx=(const uint8_t *)(const void *)strip;
    asm volatile(
        "fmov.s @%[p]+,fr2\n\t"
        "fmov.s @%[p]+,fr4\n\t"
        "fmov.s @%[p]+,fr5\n\t"
        "fmov.s @%[p]+,fr6\n\t"
        "fmov.s @%[p],fr7\n\t"
        "0:\n\t"
        "mov.l @%[idx]+,%[n]\n\t"
        "mov.l @%[idx]+,%[argb]\n\t"
        "extu.w %[n],%[n]\n\t"
        "add #-1,%[n]\n\t"
        "1:\n\t"
        NM_FD_SPAN_VERTEX_ASM(NM_FD_SPAN_INDEXED_LOAD,"","%[vertex]")
        "dt %[n]\n\t"
        "bf 1b\n\t"
        NM_FD_SPAN_VERTEX_ASM(NM_FD_SPAN_INDEXED_LOAD,NM_FD_EOL_ASM,"r2")
        "add #3,%[idx]\n\t"
        "mov #-4,r2\n\t"
        "and r2,%[idx]\n\t"
        "dt %[s]\n\t"
        "bf 0b\n\t"
        : [idx] "+r" (idx), [s] "+r" (strips), [p] "+r" (m), [a] "+r" (a), [b] "+r" (b), [n] "=&r" (n), [argb] "=&r" (argb)
        : [base] "r" (base), [vertex] "r" (vertex)
        : NM_FD_SPAN_CLOBBERS);
    *next=(const nm_fd_strip_t *)(const void *)idx;
    return (uint32_t)b-32u;
}
#endif

/* One strip of a block across the near plane, the far plane or the guard box: each triangle (the strip's winding,
 * odd ones swapped) clipped in view space against the six planes (u, v interpolated: they are linear in the vertex
 * table's integers) and written as a strip of its own in the same winding. Returns the
 * next strip; *vertices and *triangles count what was written. On the SH4 XMTRX holds view->project (the corners
 * that are strip vertices take nm_fd_vertex_words). */
/* source: the strip vertex a corner is (written with the whole path's arithmetic, nm_fd_vertex_words: a vertex two
 * triangles share gets the same words on either path, so no pixel falls between them); NULL: a cut. */
typedef struct { float X, Y, Z, u, v; const nm_fd_vertex_t *source; } nm_fd_clip_t;
/* The clip path's code is called a few dozen times a frame between the span writer's runs: kept small and out of
 * line on the console (W2: inlined and unrolled, each of its two functions was 4 KB; the instruction cache is 8). */
#ifdef __DREAMCAST__
#define NM_FD_COMPACT __attribute__((noinline))
#else
#define NM_FD_COMPACT inline
#endif
/* One triangle (view space, the strip's winding) clipped against the planes of `planes` (bit k: view->clip[k]; a
 * plane no corner lies beyond cuts nothing) and written as a strip of its own. */
static NM_FD_COMPACT void nm_fd_clip_triangle(const nm_fd_view_t *view,const nm_fd_mapping_t *map,uint32_t argb,nm_fd_clip_t poly[2][12],
        unsigned planes,unsigned *vertices,unsigned *triangles) {
    const float depth=map->depth;
    unsigned n=3,in=0;
    for(unsigned k=0;k<6 && n>=3;++k) {
        if(!(planes>>k&1u)) continue;
        const float *const plane=view->clip[k];
        const nm_fd_clip_t *const src=poly[in];
        nm_fd_clip_t *const dst=poly[in^1u];
        float d[12];
        for(unsigned i=0;i<n;++i) d[i]=plane[0]*src[i].X+plane[1]*src[i].Y+plane[2]*src[i].Z+plane[3];
        unsigned m=0;
        for(unsigned i=0;i<n;++i) {
            const unsigned j=i+1u==n ? 0u : i+1u;
            const nm_fd_clip_t *const a=src+i,*const b=src+j;
            const float da=d[i],db=d[j];
            if(da>=0) dst[m++]=*a;
            if((da>=0)!=(db>=0)) {
                /* from the corner inside to the one outside: the two triangles of an edge cut it to the same words */
                const nm_fd_clip_t *const from=da>=0 ? a : b,*const to=da>=0 ? b : a;
                const float s=da>=0 ? da/(da-db) : db/(db-da);
                dst[m++]=(nm_fd_clip_t){from->X+s*(to->X-from->X),from->Y+s*(to->Y-from->Y),from->Z+s*(to->Z-from->Z),
                                        from->u+s*(to->u-from->u),from->v+s*(to->v-from->v),NULL};
            }
        }
        n=m; in^=1u;
    }
    if(n<3) return;
    /* the polygon as a zig-zag strip: p0, p1, p(n-1), p2, p(n-2), ... keeps every triangle's winding */
    const nm_fd_clip_t *const p=poly[in];
    for(unsigned k=0,lo=1,hi=n-1;k<n;++k) {
        const nm_fd_clip_t *const c=k==0 ? p : (k&1u) ? p+lo++ : p+hi--;
        if(c->source) {
            float words[5];
            nm_fd_vertex_words(view,map,c->source,words);
            FD_PUT(k+1u==n ? FD_VERTEX_EOL : FD_VERTEX,words[0],words[1],words[2],words[3],words[4],argb);
            continue;
        }
        const float w=nm_fd_inverse(c->Z);
        FD_PUT(k+1u==n ? FD_VERTEX_EOL : FD_VERTEX,view->cx+c->X*view->sx*w,view->cy-c->Y*view->sy*w,w*depth,c->u,c->v,argb);
    }
    *vertices+=n; *triangles+=n-2u;
}
static NM_FD_COMPACT const nm_fd_strip_t *nm_fd_put_strip_clipped(const nm_fd_strip_t *strip,const nm_fd_view_t *view,
        const nm_fd_mapping_t *map,const nm_fd_vertex_t *base,unsigned *vertices,unsigned *triangles) {
    const unsigned count=strip->count;
    for(unsigned t=0;t+2<count;++t) {
        nm_fd_clip_t poly[2][12];
        const unsigned corner[3]={t&1u ? t+1u : t,t&1u ? t : t+1u,t+2u};
        for(unsigned k=0;k<3;++k) {
            const nm_fd_vertex_t *const p=nm_fd_vertex(strip,base,corner[k]);
            const float position[3]={p->x,p->y,p->z};
            float q[3];
            nm_fd_transform(view,position,q);
            poly[0][k]=(nm_fd_clip_t){q[0],q[1],q[2],nm_fd_u(map,p->u),nm_fd_v(map,p->v),p};
        }
        FD_TRIANGLE(strip,t);
        nm_fd_clip_triangle(view,map,strip->argb,poly,0x3fu,vertices,triangles);
    }
    return nm_fd_next(strip,base);
}
/* The planes a strip vertex lies beyond (bit k: beyond view->clip[k]), from the whole path's projection (one
 * FTRV on the SH4; XMTRX holds view->project): TA x = X'/Z and y = Y'/Z, so x < left is X' < left * Z. The same
 * planes as view->clip's in another arithmetic: a corner within rounding of a plane may be taken for either side,
 * which the clip leaves as it is. */
static inline unsigned nm_fd_vertex_outcode(const nm_fd_view_t *view,const nm_fd_vertex_t *vertex) {
#ifdef __DREAMCAST__
    const shz_vec4_t r=shz_xmtrx_transform_vec4(shz_vec4_init(vertex->x,vertex->y,vertex->z,1.0f));
    const float X=r.x,Y=r.y,Z=r.w;
#else
    const float *const P=view->project;
    const float X=P[0]*vertex->x+P[4]*vertex->y+P[8]*vertex->z+P[12];
    const float Y=P[1]*vertex->x+P[5]*vertex->y+P[9]*vertex->z+P[13];
    const float Z=P[3]*vertex->x+P[7]*vertex->y+P[11]*vertex->z+P[15];
#endif
    return (Z<view->near_z ? 1u : 0u)|(Z>view->far_z ? 2u : 0u)|
        (X<view->guard[0]*Z ? 4u : 0u)|(X>view->guard[1]*Z ? 8u : 0u)|
        (Y<view->guard[2]*Z ? 16u : 0u)|(Y>view->guard[3]*Z ? 32u : 0u);
}
/* A strip of a span across the near plane, the far plane or the guard box (the world spans' clip path: most strips
 * of such a span lie wholly on one side). Its vertices are tested once (nm_fd_vertex_outcode): 2 every one inside
 * (the caller writes the strip whole), 0 all beyond one plane (not drawn); else 1: its triangles one by one, a
 * triangle with every corner inside as it is, one with all three beyond a plane not at all, the rest clipped
 * against the planes a corner lies beyond (nm_fd_clip_triangle). Strips longer than NM_FD_TESTED take
 * nm_fd_put_strip_clipped. counts: [0] vertices tested, [1] triangles clipped. */
#define NM_FD_TESTED 32u
static NM_FD_COMPACT unsigned nm_fd_put_strip_tested(const nm_fd_strip_t *strip,const nm_fd_view_t *view,
        const nm_fd_mapping_t *map,const nm_fd_vertex_t *base,unsigned *vertices,unsigned *triangles,unsigned counts[2]) {
    const unsigned count=strip->count;
    if(count>NM_FD_TESTED) { counts[1]+=count-2u; (void)nm_fd_put_strip_clipped(strip,view,map,base,vertices,triangles); return 1; }
    uint8_t out[NM_FD_TESTED];
    unsigned any=0,all=0x3fu;
    for(unsigned v=0;v<count;++v) {
        const unsigned code=nm_fd_vertex_outcode(view,nm_fd_vertex(strip,base,v));
        out[v]=(uint8_t)code; any|=code; all&=code;
    }
    counts[0]+=count;
    if(!any) return 2;
    if(all) return 0;
    for(unsigned t=0;t+2<count;++t) {
        const unsigned corner[3]={t&1u ? t+1u : t,t&1u ? t : t+1u,t+2u};
        if(out[corner[0]]&out[corner[1]]&out[corner[2]]) continue;
        FD_TRIANGLE(strip,t);
        const unsigned beyond=out[corner[0]]|out[corner[1]]|out[corner[2]];
        if(!beyond) {
            for(unsigned k=0;k<3;++k) {
                float words[5];
                nm_fd_vertex_words(view,map,nm_fd_vertex(strip,base,corner[k]),words);
                FD_PUT(k==2u ? FD_VERTEX_EOL : FD_VERTEX,words[0],words[1],words[2],words[3],words[4],strip->argb);
            }
            *vertices+=3u; ++*triangles;
            continue;
        }
        nm_fd_clip_t poly[2][12];
        for(unsigned k=0;k<3;++k) {
            const nm_fd_vertex_t *const p=nm_fd_vertex(strip,base,corner[k]);
            const float position[3]={p->x,p->y,p->z};
            float q[3];
            nm_fd_transform(view,position,q);
            poly[0][k]=(nm_fd_clip_t){q[0],q[1],q[2],nm_fd_u(map,p->u),nm_fd_v(map,p->v),p};
        }
        ++counts[1];
        nm_fd_clip_triangle(view,map,strip->argb,poly,beyond,vertices,triangles);
    }
    return 1;
}
#endif
