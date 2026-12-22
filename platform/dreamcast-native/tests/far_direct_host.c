/* Host check of the far direct path (include/far_direct.h, include/render/models/far_direct_emit.h): the loader and
 * the writers the renderer uses, run over the poses of build/pvs (tools/far_visibility.c's race views), writing the
 * TA words to a file for tools/far_direct.py --host (pixels against today's far blocks and against the offline
 * model) and printing TA vertices, headers and spans a frame.
 *
 * usage: far_direct_host FILE.dfd COURSE POSES.txt OUT.bin BUDGET [POSE ...]   (WORLD=world.dnm for an indexed file)
 *   BUDGET: the TA vertices of the blocks a frame (0: none); POSE: line numbers (from 0) whose words OUT.bin gets
 *   (the numbers are over every pose).
 *   The colours are the bindings' indices (argb = binding) and the mappings the identity (u, v words = the vertex
 *   table's integers), the depth factor 1 + layer/1024 (tools/far_lod.py's raster bias): the check maps them.
 *   The view: far_visibility's projection (centre 248, 176; focus 310, 320 logical pixels), near 0.01, the guard
 *   band 2048 logical pixels, the renderer's far plane.
 * OUT.bin: per dumped pose u32 'POSE', index, section, vertices, headers, words; then the records: a header
 *   (u32 0xffffffff, header index, list, cull) or a vertex (eight words, pvr_vertex_t order).
 * Build: cc -std=c11 -O1 -Wall -Wextra -Werror -fsanitize=address,undefined -DNM_FAR_DIRECT=1 -Iinclude
 *   tests/far_direct_host.c code/far_direct.c -lm */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "far_direct.h"
#include "nm_mem.h"

static FILE *out_file;
static uint32_t *words;
static unsigned word_count,word_capacity;
static unsigned frame_vertices;
static void put_word(uint32_t w) {
    if(word_count==word_capacity) {
        word_capacity=word_capacity ? 2u*word_capacity : 65536u;
        words=realloc(words,word_capacity*sizeof(*words));
        if(!words) { puts("FAIL: memory"); exit(1); }
    }
    words[word_count++]=w;
}
static uint32_t fbits(float f) { uint32_t b; memcpy(&b,&f,4); return b; }
static void put_vertex(uint32_t flags,float x,float y,float z,float u,float v,uint32_t argb) {
    if(!isfinite(x) || !isfinite(y) || !isfinite(z) || !(z>0)) { printf("FAIL: vertex %g %g %g\n",x,y,z); exit(1); }
    put_word(flags); put_word(fbits(x)); put_word(fbits(y)); put_word(fbits(z));
    put_word(fbits(u)); put_word(fbits(v)); put_word(argb); put_word(0);
    ++frame_vertices;
}
#define FD_PUT(flags,x,y,z,u,v,argb) put_vertex((flags),(x),(y),(z),(u),(v),(argb))
#include "render/models/far_direct_emit.h"

static float hex_float(const char *s) { uint32_t b=(uint32_t)strtoul(s,NULL,16); float f; memcpy(&f,&b,4); return f; }

int main(int argc,char **argv) {
    if(argc<6) { fprintf(stderr,"usage: far_direct_host FILE.dfd COURSE POSES.txt OUT.bin BUDGET [POSE ...]\n"); return 2; }
    const unsigned course=(unsigned)atoi(argv[2]),budget=argc>5 ? (unsigned)atoi(argv[5]) : 0u;
    nm_fd_pack_t pack={0};
    if(!nm_fd_load(&pack,argv[1],course,5)) { puts("FAIL: load"); return 1; }
    /* indexed: the world pack's vertex table (DNM6: 64-byte header, mesh table, then the vertices, 32-byte aligned) */
    nm_fd_vertex_t *world_vertices=NULL;
    uint32_t *world_meshes=NULL;
    unsigned world_mesh_count=0;
    if(pack.flags&NM_FD_INDEXED) {
        const char *path=getenv("WORLD");
        FILE *w=path ? fopen(path,"rb") : NULL;
        if(!w) { puts("FAIL: WORLD"); return 1; }
        uint32_t h[8];
        if(fread(h,4,8,w)!=8) { puts("FAIL: WORLD header"); return 1; }
        world_mesh_count=h[2];
        const size_t mesh_at=64,vertex_at=(mesh_at+64u*h[2]+31u)&~(size_t)31u;
        world_meshes=malloc(64u*h[2]); world_vertices=malloc(16u*h[3]);
        if(fseek(w,(long)mesh_at,SEEK_SET) || fread(world_meshes,64,h[2],w)!=h[2] ||
           fseek(w,(long)vertex_at,SEEK_SET) || fread(world_vertices,16,h[3],w)!=h[3]) { puts("FAIL: WORLD tables"); return 1; }
        fclose(w);
        for(unsigned b=0;b<pack.blocks;++b)
            if(pack.block[b].mesh>=world_mesh_count || world_meshes[16u*pack.block[b].mesh]!=pack.block[b].vertex_first) { puts("FAIL: block mesh"); return 1; }
        for(unsigned k=0;k<pack.spans;++k) {
            const nm_fd_span_t *span=pack.span+k;
            const unsigned count=world_meshes[16u*pack.block[span->block].mesh+1u];
            uint32_t offset=span->offset;
            for(unsigned n=0;n<span->strips;++n) {
                const nm_fd_strip_t *strip=(const nm_fd_strip_t *)(const void *)(pack.stream+offset);
                const uint16_t *index=(const uint16_t *)(const void *)(strip+1);
                for(unsigned v=0;v<strip->count;++v) if(index[v]>=count) { puts("FAIL: index"); return 1; }
                offset+=nm_fd_strip_bytes(&pack,strip->count);
            }
        }
    }
    /* the fake attach: colour = binding, mapping = identity, depth = the raster's layer bias */
    for(uint32_t offset=0;offset<pack.stream_bytes;) {
        nm_fd_strip_t *strip=(nm_fd_strip_t *)(void *)(pack.stream+offset);
        strip->argb=strip->binding;
        offset+=nm_fd_strip_bytes(&pack,strip->count);
    }
    nm_fd_mapping_t *maps=calloc(pack.headers,sizeof(*maps));
    for(unsigned h=0;h<pack.headers;++h) maps[h]=(nm_fd_mapping_t){1.0f+pack.header[h].layer/1024.0f,{0,0},{1,1}};
    /* a corrupted copy must be refused: every table checked */
    {
        unsigned refused=0,tries=0;
        for(size_t at=64;at<pack.stream_bytes+(size_t)(pack.stream-(uint8_t *)pack.storage);at+=997u) {
            const size_t size=(size_t)((const uint32_t *)pack.storage)[1];
            uint8_t *copy=nm_alloc(size);
            memcpy(copy,pack.storage,size);
            /* the original before attach: argb words back to 0 */
            for(uint32_t offset=0;offset<pack.stream_bytes;) {
                nm_fd_strip_t *strip=(nm_fd_strip_t *)(void *)(copy+(pack.stream-(uint8_t *)pack.storage)+offset);
                strip->argb=0; offset+=nm_fd_strip_bytes(&pack,strip->count);
            }
            if(at<(size_t)(pack.stream-(uint8_t *)pack.storage)) copy[at]^=0x80u; else copy[at|2u]^=0x40u; /* a table byte, or a strip count / vertex byte */
            nm_fd_pack_t check={0};
            ++tries; refused+=!nm_fd_open(&check,copy,size,course,5);
            nm_fd_unload(&check);
        }
        printf("corrupted copies: %u of %u refused (a flipped position or u, v bit is not detectable)\n",refused,tries);
    }
    FILE *poses=fopen(argv[3],"r");
    out_file=fopen(argv[4],"wb");
    if(!poses || !out_file) { puts("FAIL: files"); return 1; }
    char line[4096];
    unsigned index=0,frames=0,clipped_frames=0,cut_frames=0;
    static unsigned hist_vertices[1<<16],hist_headers[1<<12];
    uint64_t sum_vertices=0,sum_headers=0,sum_spans=0;
    unsigned max_vertices=0,max_headers=0;
    uint8_t *state=calloc(pack.blocks,1);
    while(fgets(line,sizeof(line),poses)) {
        char *tok[64]; unsigned n=0;
        for(char *t=strtok(line," \n");t && n<64;t=strtok(NULL," \n")) tok[n++]=t;
        unsigned at_view=0,at_cells=0;
        for(unsigned k=0;k<n;++k) { if(!strcmp(tok[k],"view")) at_view=k+1; if(!strcmp(tok[k],"cells")) at_cells=k+1; }
        if(!at_view || !at_cells || at_cells+8>n) { puts("FAIL: pose line"); return 1; }
        nm_fd_view_t view={0};
        for(unsigned k=0;k<12;++k) view.m[k]=hex_float(tok[at_view+k]);
        uint32_t window[8];
        for(unsigned k=0;k<8;++k) window[k]=(uint32_t)strtoul(tok[at_cells+k],NULL,16);
        const float fx=640.0f/496.0f,fy=480.0f/384.0f;
        view.sx=310.0f*fx; view.sy=320.0f*fy; view.cx=248.0f*fx; view.cy=176.0f*fy;
        view.near_z=0.01f; view.far_z=(0.5f/0.0001f-1.0f)/1.0625f;
        view.guard[0]=-2048.0f*fx; view.guard[1]=(496.0f+2048.0f)*fx; view.guard[2]=-2048.0f*fy; view.guard[3]=(384.0f+2048.0f)*fy;
        view.screen[0]=0; view.screen[1]=496.0f*fx; view.screen[2]=0; view.screen[3]=384.0f*fy;
        nm_fd_view_project(&view);
        const float *v=view.m;
        float camera[3];
        for(unsigned j=0;j<3;++j) camera[j]=-(v[3*j]*v[9]+v[3*j+1]*v[10]+v[3*j+2]*v[11]);
        const unsigned section=nm_fd_section(&pack,camera);
        const nm_fd_section_t *sec=pack.section+section;
        unsigned used=0,clipped=0,cut=0;
        for(unsigned e=sec->block_first;e<sec->block_first+sec->block_count;++e) {
            const nm_fd_entry_t *entry=pack.entry+e;
            const nm_fd_block_t *block=pack.block+entry->block;
            unsigned s=0;
            if(!(window[block->cell>>5]>>(block->cell&31u)&1u)) s=nm_fd_classify(&view,block->bounds);
            if(s && budget && used+entry->vertices>budget) { s=0; ++cut; }
            if(s) { used+=entry->vertices; clipped+=s==1; }
            state[entry->block]=(uint8_t)s;
        }
        word_count=0; frame_vertices=0;
        unsigned headers=0,spans=0;
        for(unsigned list=0;list<2;++list) {
            const unsigned first=sec->span_first+(list ? sec->op_spans : 0u),end=first+(list ? sec->pt_spans : sec->op_spans);
            unsigned previous=UINT32_MAX;
            for(unsigned k=first;k<end;++k) {
                const nm_fd_span_t *span=pack.span+pack.ref[k];
                const unsigned s=state[span->block];
                if(!s) continue;
                if(span->header!=previous) {
                    put_word(0xffffffffu); put_word(span->header); put_word(pack.header[span->header].list); put_word(pack.header[span->header].cull);
                    previous=span->header; ++headers;
                }
                const unsigned before=frame_vertices;
                const nm_fd_strip_t *strip=(const nm_fd_strip_t *)(const void *)(pack.stream+span->offset);
                const nm_fd_vertex_t *base=world_vertices ? world_vertices+pack.block[span->block].vertex_first : NULL;
                unsigned vertices=0,triangles=0;
                for(unsigned j=0;j<span->strips;++j)
                    strip=s==2 ? nm_fd_put_strip(strip,&view,maps+span->header,base) : nm_fd_put_strip_clipped(strip,&view,maps+span->header,base,&vertices,&triangles);
                if(s==2 && frame_vertices-before!=span->vertices) { puts("FAIL: span vertices"); return 1; }
                ++spans;
            }
        }
        int dump=0;
        for(int a=6;a<argc;++a) dump|=(unsigned)atoi(argv[a])==index;
        const uint32_t head[6]={0x45534f50u,index,section,frame_vertices,headers,word_count};
        if(dump && (fwrite(head,4,6,out_file)!=6 || fwrite(words,4,word_count,out_file)!=word_count)) { puts("FAIL: write"); return 1; }
        ++frames; sum_vertices+=frame_vertices; sum_headers+=headers; sum_spans+=spans;
        if(frame_vertices>max_vertices) max_vertices=frame_vertices;
        if(headers>max_headers) max_headers=headers;
        ++hist_vertices[frame_vertices<65535u ? frame_vertices : 65535u]; ++hist_headers[headers<4095u ? headers : 4095u];
        clipped_frames+=clipped!=0; cut_frames+=cut!=0;
        ++index;
    }
    unsigned p95v=0,p95h=0;
    for(unsigned k=0,c=0;k<65536u;++k) { c+=hist_vertices[k]; if(c*100u>=frames*95u) { p95v=k; break; } }
    for(unsigned k=0,c=0;k<4096u;++k) { c+=hist_headers[k]; if(c*100u>=frames*95u) { p95h=k; break; } }
    printf("course %u: %u poses; TA vertices mean %.0f p95 %u max %u; headers mean %.1f p95 %u max %u; spans mean %.0f; "
        "poses with clipped blocks %u, with blocks cut by the budget (%u) %u\n",course,frames,(double)sum_vertices/frames,p95v,
        max_vertices,(double)sum_headers/frames,p95h,max_headers,(double)sum_spans/frames,clipped_frames,budget,cut_frames);
    fclose(out_file); fclose(poses);
    free(state); free(maps); free(words); free(world_vertices); free(world_meshes);
    nm_fd_unload(&pack);
    puts("PASS");
    return 0;
}
