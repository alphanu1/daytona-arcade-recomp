/* Offline far visibility of a course (host only): what each section of road can see past the arcade's
 * cell window. Camera poses: every STEP-th record of each opponent route, the four race views (VR1..VR4), the car
 * at -20, 0 and +20 degrees to the route. Each pose rasters the whole world pack's cell faces into an id
 * buffer at the target's logical projection; a face counts for the pose's section when it covers at least
 * THRESHOLD pixels and its cell is not in the pose's window (nm_scenery_select, as the race selects it).
 * A section is SECTION consecutive route records; road profile i is route record i.
 *
 * usage: far_visibility drive.dnd world.dnm scenery.dnv course SECTION STEP THRESHOLD FIRST END out.fvs
 *        route0.dnp [route1.dnp ...]
 *   THRESHOLD is kept in the command line for the record; FVS2 keeps the pixels.
 *   FIRST..END: the sections this run computes (several runs in parallel; tools/far_blocks.py merges).
 * out.fvs: "FVS2", faces, first, end, then per section one byte a face: the most pixels it covers from a pose of
 * the section while its cell is outside that pose's window (255 or more: 255; THRESHOLD is not applied).
 * With FAR_SKY_OUT=sky.fvs in the environment, a second file of the same layout: per section and face the most
 * pixels of the face that touch the sky (a 4-neighbour where no face is drawn) from one pose, for tools/far_lod.py.
 * With FAR_OBJECTS_OUT=objects.fvo: the world objects too (the pack's instances behind the cells': meshpack.h,
 * NM_PACK_WORLD_OBJECTS; no cones; one instance a selection run, at its rest placement). They are drawn into the
 * same picture; the file holds "FVO1", first, end, then per section 256 bytes: per scenery cell the most pixels its
 * objects cover from a pose whose draw bitmap (near bitmap for a NEAR object) does not hold the cell.
 * Host build (from platform/dreamcast-native; -ffp-contract=off keeps the counts of the build/pvs/far/v2 runs):
 *   cc -O2 -ffp-contract=off -std=gnu2x -Iinclude -I<headers>/race-start-data -include include/finite.h
 *      tools/far_visibility.c code/{meshpack,visibility,path,nm_mem,drive,geometry,contact,road}.c -lm */
#include "race_view.h"
#include "visibility.h"
#include "path.h"
#include "meshpack.h"
#include "race_start_data.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W=496, H=384 };
static const float CX=248, CY=176, FX=310, FY=320, NEAR_Z=0.01f;
typedef struct { float x,y,z; } v3;
static float zbuf[W*H];
static uint32_t ids[W*H];
/* FAR_SIDES (default 1): faces as the game draws them. A one-sided face seen from behind and a face the game
 * never draws are left out (they hid what lies behind them), layers step by NM_LAYER_DEPTH_STEP, and cutout
 * faces (punch-through) are counted against the opaque depth without hiding anything. 0: every face, both sides. */
static int sides=1; static unsigned *count_only; static unsigned object_pixels[512];

static inline v3 xform(const float v[12],const float p[3]) {
    return (v3){p[0]*v[0]+p[1]*v[3]+p[2]*v[6]+v[9],p[0]*v[1]+p[1]*v[4]+p[2]*v[7]+v[10],
        p[0]*v[2]+p[1]*v[5]+p[2]*v[8]+v[11]};
}
static inline float edge(float ax,float ay,float bx,float by,float px,float py) {
    return (bx-ax)*(py-ay)-(by-ay)*(px-ax);
}
static void raster_tri(const float s[3][3],uint32_t id,float bias) {
    const float minx=fminf(s[0][0],fminf(s[1][0],s[2][0])),maxx=fmaxf(s[0][0],fmaxf(s[1][0],s[2][0]));
    const float miny=fminf(s[0][1],fminf(s[1][1],s[2][1])),maxy=fmaxf(s[0][1],fmaxf(s[1][1],s[2][1]));
    const int x0=(int)fmaxf(0,floorf(minx)),x1=(int)fminf(W-1,ceilf(maxx));
    const int y0=(int)fmaxf(0,floorf(miny)),y1=(int)fminf(H-1,ceilf(maxy));
    if(x0>x1 || y0>y1) return;
    const float area=edge(s[0][0],s[0][1],s[1][0],s[1][1],s[2][0],s[2][1]);
    if(fabsf(area)<1e-12f) return;
    for(int y=y0;y<=y1;++y) for(int x=x0;x<=x1;++x) {
        const float px=x+0.5f,py=y+0.5f;
        const float w0=edge(s[1][0],s[1][1],s[2][0],s[2][1],px,py)/area;
        const float w1=edge(s[2][0],s[2][1],s[0][0],s[0][1],px,py)/area;
        const float w2=1.0f-w0-w1;
        if(w0<0 || w1<0 || w2<0) continue;
        const float d=(w0*s[0][2]+w1*s[1][2]+w2*s[2][2])*bias;
        const int i=y*W+x;
        if(id&0x80000000u) { if(d>zbuf[i]) ++object_pixels[id&0x1ffu]; } /* objects hide nothing: they may not be drawn */
        else if(count_only) { if(d>zbuf[i]) ++count_only[id-1]; }
        else if(d>zbuf[i]) { zbuf[i]=d; ids[i]=id; }
    }
}
/* Near-clipped fan of a view-space face; depth is 1/z, larger nearer; coplanar layers as the renderer biases them. */
static void raster_face(const v3 *p,unsigned n,uint32_t id,unsigned layer) {
    v3 out[8]; unsigned m=0;
    for(unsigned i=0;i<n;++i) {
        const v3 a=p[i],b=p[(i+1)%n];
        const int ia=a.z>=NEAR_Z,ib=b.z>=NEAR_Z;
        if(ia) out[m++]=a;
        if(ia!=ib) { const float t=(NEAR_Z-a.z)/(b.z-a.z); out[m++]=(v3){a.x+t*(b.x-a.x),a.y+t*(b.y-a.y),NEAR_Z}; }
    }
    if(m<3) return;
    float s[8][3];
    for(unsigned i=0;i<m;++i) { const float iz=1.0f/out[i].z;
        s[i][0]=CX+out[i].x*FX*iz; s[i][1]=CY-out[i].y*FY*iz; s[i][2]=iz; }
    const float bias=1.0f+layer*(sides ? NM_LAYER_DEPTH_STEP : 1e-4f);
    for(unsigned i=1;i+1<m;++i) { float t[3][3];
        memcpy(t[0],s[0],12); memcpy(t[1],s[i],12); memcpy(t[2],s[i+1],12); raster_tri(t,id,bias); }
}
static int bounds_visible(const float v[12],const float b[6]) {
    int near=1,l=1,r=1,t=1,bo=1;
    for(unsigned c=0;c<8;++c) {
        const float p[3]={b[c&1?3:0],b[c&2?4:1],b[c&4?5:2]};
        const v3 q=xform(v,p);
        if(q.z>=NEAR_Z) near=0;
        if(q.x>=(0-CX)/FX*q.z) l=0;
        if(q.x<=(W-CX)/FX*q.z) r=0;
        if(q.y<=(CY-0)/FY*q.z) t=0;
        if(q.y>=(CY-H)/FY*q.z) bo=0;
    }
    return !(near||l||r||t||bo);
}

static float (*route0)[3]; static unsigned route0_count;
/* The section of the route-0 record nearest the camera of a view (as include/far_lists.h at run time). */
static unsigned camera_section(const float v[12],unsigned section) {
    float c[3];
    for(unsigned j=0;j<3;++j) c[j]=-(v[3*j]*v[9]+v[3*j+1]*v[10]+v[3*j+2]*v[11]);
    unsigned best=0; float bd=3.0e38f;
    for(unsigned i=0;i<route0_count;++i) {
        const float dx=route0[i][0]-c[0],dy=route0[i][1]-c[1],dz=route0[i][2]-c[2],d=dx*dx+dy*dy+dz*dz;
        if(d<bd) { bd=d; best=i; }
    }
    return best/section;
}
int main(int argc,char **argv) {
    if(argc<12) { fprintf(stderr,"usage: see the file\n"); return 2; }
    nm_drive_params_t *p=nm_drive_load(argv[1]);
    nm_pack_t pack={0}; nm_scenery_pack_t sc={0};
    if(!p || !nm_pack_load(&pack,argv[2]) || !nm_scenery_load(&sc,argv[3])) { fprintf(stderr,"load\n"); return 1; }
    const unsigned course=(unsigned)atoi(argv[4]),section=(unsigned)atoi(argv[5]),step=(unsigned)atoi(argv[6]);
    const unsigned first=(unsigned)atoi(argv[8]),end=(unsigned)atoi(argv[9]);
    const unsigned F=pack.header->faces,bytes=F;
    /* The faces a cell draws at level of detail 0 (outside every group, or a group's first range). */
    uint8_t *drawn=malloc(F); memset(drawn,1,F);
    for(unsigned g=0;g<nm_pack_lod_count(&pack);++g) {
        const nm_lod_group_t *l=pack.lod_groups+g; unsigned f=l->face_first+l->face_count[0];
        for(unsigned k=1;k<l->levels;++k) for(unsigned j=0;j<l->face_count[k];++j) drawn[f++]=0;
    }
    int16_t *face_cell=malloc(F*sizeof(*face_cell));
    for(unsigned f=0;f<F;++f) face_cell[f]=-1;
    for(unsigned c=0;c<256;++c) for(unsigned k=0;k<sc.cells[c].count;++k) {
        const nm_mesh_t *m=pack.meshes+pack.instances[sc.cells[c].first+k].mesh;
        for(unsigned f=m->face_first;f<m->face_first+m->face_count;++f) face_cell[f]=(int16_t)c;
    }
    unsigned *pixels=calloc(F,sizeof(*pixels));
    const char *obj_out=getenv("FAR_OBJECTS_OUT");
    uint8_t *obj_sets=obj_out ? calloc((size_t)(end-first)*256,1) : NULL;
    unsigned object_first=0;
    for(unsigned c=0;c<256;++c) if(sc.cells[c].count && sc.cells[c].first+sc.cells[c].count>object_first) object_first=sc.cells[c].first+sc.cells[c].count;
    if(getenv("FAR_SIDES")) sides=atoi(getenv("FAR_SIDES"));
    /* per face: 0 not drawn by the game, 1 opaque, 2 cutout (material stages 3 and 4) */
    uint8_t *kind=malloc(F); unsigned *cut=malloc(F*sizeof(*cut));
    for(unsigned f=0;f<F;++f) { const nm_face_t *face=pack.faces+f; const nm_material_t *mt=pack.materials+face->material;
        const unsigned stage=mt->padding[0]&0xff;
        kind[f]=(stage>5 || !(face->attribute&0x300) || (mt->header[0]&0x8000)) ? 0 : (stage==3 || stage==4) ? 2 : 1; }
    uint8_t *sets=calloc((size_t)(end-first)*bytes,1);
    const char *sky_out=getenv("FAR_SKY_OUT");
    uint8_t *sky_sets=sky_out ? calloc((size_t)(end-first)*bytes,1) : NULL;
    unsigned *sky=sky_out ? calloc(F,sizeof(*sky)) : NULL;
    v3 *tv=malloc(sizeof(v3)*pack.header->vertices);
    static const int16_t yaw_offset[3]={-3641,0,3641};
    unsigned poses=0;
    {
        nm_path_pack_t r0={0};
        /* FAR_ROUTE0: the sections' route when the pose routes given do not start with route 0 (per-route runs) */
        const char *r0_path=getenv("FAR_ROUTE0") ? getenv("FAR_ROUTE0") : argv[11];
        if(!nm_path_load(&r0,r0_path)) { fprintf(stderr,"route %s\n",r0_path); return 1; }
        route0_count=r0.count; route0=malloc(sizeof(*route0)*r0.count);
        for(unsigned i=0;i<r0.count;++i) for(unsigned j=0;j<3;++j) route0[i][j]=r0.rows[i].xyz[j];
        nm_path_unload(&r0);
    }
    for(int a=11;a<argc;++a) {
        nm_path_pack_t path={0};
        if(!nm_path_load(&path,argv[a])) { fprintf(stderr,"route %s\n",argv[a]); return 1; }
        for(unsigned i=0;i<path.count;i+=step) {
            const nm_path_row_t *row=path.rows+i,*next=path.rows+(i+1<path.count ? i+1 : 0);
            /* A route row's angle fields are a quarter of the car's: heading from travel (yaw = -atan2(dx,dz)). */
            const int16_t travel=(int16_t)lround(-atan2(next->xyz[0]-row->xyz[0],next->xyz[2]-row->xyz[2])/(2*M_PI)*65536.0);
            for(unsigned v=0;v<4;++v) for(unsigned y=0;y<3;++y) {
                const nm_race_view_preset_t *pr=nm_race_view_presets+v;
                const int pitch=row->pitch*4;
                int16_t angles[3]={(int16_t)(pitch<0 ? -((-pitch+1)/2) : pitch/2),
                    nm_yaw_angle((uint32_t)((int)travel+yaw_offset[y])),(int16_t)(row->roll*4)};
                float eye[3]={0,nm_force_float(pr->words[0]),nm_race_view_eye_z(nm_force_float(pr->words[1]),v,0)};
                (void)nm_race_view_eye_turn(p,course,v,angles[0],eye);
                const int16_t authored[3]={pr->pitch,0,0};
                float view[12];
                if(!nm_car_relative_view_spin(p,row->xyz,angles,0,eye,authored,view)) continue;
                /* the section as the renderer picks it: the route-0 record nearest the camera (far_lists.h) */
                const unsigned s=camera_section(view,section);
                if(s<first || s>=end) continue;
                uint8_t *set=sets+(size_t)(s-first)*bytes;
                const float distance=-nm_force_float(pr->words[1])+10.0f;
                const float x=nm_drive_sine(p,(uint16_t)angles[1])*distance+row->xyz[0];
                const float z=row->xyz[2]-nm_drive_sine(p,(uint16_t)(angles[1]+16384))*distance;
                uint16_t cell; nm_scenery_cells_t cells; uint32_t bits[16];
                if(!nm_contact_scenery_cell(x,z,&cell) ||
                   !nm_scenery_select(&sc,p,cell,i<sc.profiles ? i : 0,x,z,angles[1],&cells) ||
                   !nm_scenery_bitmaps(&cells,bits)) continue;
                for(unsigned k=0;k<W*H;++k) { zbuf[k]=0; ids[k]=0; }
                float cam[3]; for(unsigned j=0;j<3;++j) cam[j]=-(view[3*j]*view[9]+view[3*j+1]*view[10]+view[3*j+2]*view[11]);
                unsigned cuts=0;
                for(unsigned pass=0;pass<(sides ? 2u : 1u);++pass) { count_only=pass ? pixels : NULL;
                for(unsigned c=0;c<256;++c) for(unsigned k=0;k<sc.cells[c].count;++k) {
                    const nm_mesh_t *m=pack.meshes+pack.instances[sc.cells[c].first+k].mesh;
                    if(!bounds_visible(view,m->bounds)) continue;
                    for(unsigned q=0;q<m->vertex_count;++q) tv[m->vertex_first+q]=xform(view,pack.vertices[m->vertex_first+q].position);
                    for(unsigned f=m->face_first;f<m->face_first+m->face_count;++f) {
                        if(!drawn[f]) continue;
                        const nm_face_t *face=pack.faces+f; v3 corner[4];
                        if(sides) {
                            if(kind[f]!=pass+1) continue;
                            const float *w=pack.vertices[m->vertex_first+face->indices[2]].position;
                            const float facing=face->normal[0]*(w[0]-cam[0])+face->normal[1]*(w[1]-cam[1])+face->normal[2]*(w[2]-cam[2]);
                            if(facing<0 && !(face->attribute&(1u<<17))) continue;
                            if(pass) cut[cuts++]=f;
                        }
                        for(unsigned q=0;q<face->count;++q) corner[q]=tv[m->vertex_first+face->indices[q]];
                        raster_face(corner,face->count,f+1,face->layer);
                    }
                }
                }
                count_only=NULL;
                if(obj_out) {
                    uint32_t last_run=0xffffffffu;
                    for(unsigned k=object_first;k<pack.header->instances;++k) {
                        const nm_instance_t *in=pack.instances+k; const uint32_t word=in->padding[0];
                        if(!(word&NM_OBJECT_INSTANCE) || NM_OBJECT_KIND(word)==NM_OBJECT_CONE) continue;
                        if(NM_OBJECT_KIND(word)!=NM_OBJECT_CLOCK) { if(NM_OBJECT_RUN(word)==last_run) continue; last_run=NM_OBJECT_RUN(word); }
                        const nm_mesh_t *m=pack.meshes+in->mesh;
                        const uint32_t id=0x80000000u|NM_OBJECT_CELL(word)|(word&NM_OBJECT_NEAR);
                        for(unsigned f=m->face_first;f<m->face_first+m->face_count;++f) {
                            const nm_face_t *face=pack.faces+f; v3 corner[4]; float w2[3]={0,0,0}; float nw[3];
                            for(unsigned q=0;q<face->count;++q) {
                                const float *mp=pack.vertices[m->vertex_first+face->indices[q]].position; float wp[3]={mp[0],mp[1],mp[2]};
                                if(word&NM_OBJECT_PLACED) { const v3 t=xform(in->matrix,mp); wp[0]=t.x; wp[1]=t.y; wp[2]=t.z; }
                                if(q==2) memcpy(w2,wp,sizeof(w2));
                                corner[q]=xform(view,wp);
                            }
                            memcpy(nw,face->normal,sizeof(nw));
                            if(word&NM_OBJECT_PLACED) { const float *M=in->matrix,*n=face->normal;
                                for(unsigned j=0;j<3;++j) nw[j]=n[0]*M[j]+n[1]*M[3+j]+n[2]*M[6+j]; }
                            const float facing=nw[0]*(w2[0]-cam[0])+nw[1]*(w2[1]-cam[1])+nw[2]*(w2[2]-cam[2]);
                            if(facing<0 && !(face->attribute&(1u<<17))) continue;
                            raster_face(corner,face->count,id,face->layer);
                        }
                    }
                    unsigned *opx=object_pixels;
                    uint8_t *os=obj_sets+(size_t)(s-first)*256;
                    for(unsigned k=0;k<512;++k) if(opx[k]) { const unsigned c=k&0xffu,near=k>>8;
                        if(!((bits[(near ? 8u : 0u)+(c>>5)]>>(c&31))&1)) { const unsigned n=opx[k]>255 ? 255 : opx[k]; if(n>os[c]) os[c]=(uint8_t)n; } }
                    memset(object_pixels,0,sizeof(object_pixels));
                }
                for(unsigned k=0;k<cuts;++k) { const unsigned f=cut[k],c=(unsigned)face_cell[f];
                    if(pixels[f] && !((bits[c>>5]>>(c&31))&1)) { const unsigned n=pixels[f]>255 ? 255 : pixels[f]; if(n>set[f]) set[f]=(uint8_t)n; }
                    pixels[f]=0; }
                if(sky) {
                    uint8_t *sky_set=sky_sets+(size_t)(s-first)*bytes;
                    for(unsigned y=0;y<H;++y) for(unsigned x=0;x<W;++x) {
                        const unsigned k=y*W+x;
                        if(!ids[k]) continue;
                        if(!((x>0 && !ids[k-1]) || (x+1<W && !ids[k+1]) || (y>0 && !ids[k-W]) || (y+1<H && !ids[k+W]))) continue;
                        const unsigned f=ids[k]-1,c=(unsigned)face_cell[f];
                        if(!((bits[c>>5]>>(c&31))&1)) ++sky[f];
                    }
                    for(unsigned k=0;k<W*H;++k) if(ids[k]) {
                        const unsigned f=ids[k]-1;
                        if(sky[f]) { const unsigned n=sky[f]>255 ? 255 : sky[f]; if(n>sky_set[f]) sky_set[f]=(uint8_t)n; sky[f]=0; }
                    }
                }
                for(unsigned k=0;k<W*H;++k) if(ids[k]) ++pixels[ids[k]-1];
                for(unsigned k=0;k<W*H;++k) if(ids[k]) {
                    const unsigned f=ids[k]-1;
                    if(!pixels[f]) continue;
                    const unsigned c=(unsigned)face_cell[f];
                    if(!((bits[c>>5]>>(c&31))&1)) { const unsigned n=pixels[f]>255 ? 255 : pixels[f]; if(n>set[f]) set[f]=(uint8_t)n; }
                    pixels[f]=0;
                }
                ++poses;
            }
        }
        nm_path_unload(&path);
    }
    FILE *out=fopen(argv[10],"wb");
    const uint32_t header[4]={0x32535646u,F,first,end};
    if(!out || fwrite(header,4,4,out)!=4 || fwrite(sets,1,(size_t)(end-first)*bytes,out)!=(size_t)(end-first)*bytes || fclose(out)) return 1;
    if(obj_out) {
        FILE *o=fopen(obj_out,"wb"); const uint32_t oh[3]={0x314f5646u,first,end};
        if(!o || fwrite(oh,4,3,o)!=3 || fwrite(obj_sets,1,(size_t)(end-first)*256,o)!=(size_t)(end-first)*256 || fclose(o)) return 1;
    }
    if(sky_out) {
        FILE *o=fopen(sky_out,"wb");
        if(!o || fwrite(header,4,4,o)!=4 || fwrite(sky_sets,1,(size_t)(end-first)*bytes,o)!=(size_t)(end-first)*bytes || fclose(o)) return 1;
    }
    fprintf(stderr,"course %u sections %u..%u: %u poses\n",course,first,end,poses);
    return 0;
}
