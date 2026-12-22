#ifndef DAYTONA_NATIVE_FAR_LISTS_H
#define DAYTONA_NATIVE_FAR_LISTS_H
#include <stdint.h>

/* Far lists (make NATIVE_FAR_LISTS=1, render only): what a section of road sees past the arcade's 5x5 cell
 * window. tools/far_visibility.c rasters the course from the opponent routes in the four race views; tools/far_blocks.py
 * cuts the listed faces of each cell mesh into blocks of their own (meshes appended to the world pack, instances
 * inside their cell's range of the scenery pack) and writes, per section, the block instances it sees. The window
 * draws every instance of its cells as before; a block of a cell outside the window is drawn when the camera's
 * section lists it. Gameplay reads the window's cells only (car detail, objects, sound), never these lists.
 *
 * DNF1 (courseN-far.dnf, far.dnf for course 0), little-endian:
 *   u32 magic 'DNF1', size, slot, sections, section_records, records, entries, 0
 *   f32 x, y, z of each route-0 record (records)
 *   u32 first entry of each section, then the end (sections + 1)
 *   u16 instance of each entry (a cell instance of the world pack)
 *   zero padding to 4 bytes. */
#define NM_FAR_MAGIC 0x31464e44u
/* instance.padding[1] of a far block in the frame's world instances (model_submission.h drops it when the frame is full). */
#define NM_FAR_INSTANCE 0x31524146u
typedef struct {
    void *storage;
    unsigned slot, sections, section_records, records, entries;
    const float (*points)[3];
    const uint32_t *starts;
    const uint16_t *instances;
} nm_far_pack_t;

#ifdef __cplusplus
extern "C" {
#endif
/* 1 loaded; 0 when the file is missing or wrong (the caller draws the window alone). cell_instances: the scenery
 * pack's cell instances, which every entry must name. */
int nm_far_load(nm_far_pack_t *pack,const char *path,unsigned slot,unsigned cell_instances);
void nm_far_unload(nm_far_pack_t *pack);
#ifdef __cplusplus
}
#endif

/* The section of the route record nearest the camera (3D, so that a bridge and the road under it differ). */
static inline unsigned nm_far_section(const nm_far_pack_t *pack,const float camera[3]) {
    unsigned best=0;
    float best_distance=3.0e38f;
    for(unsigned i=0;i<pack->records;++i) {
        const float dx=pack->points[i][0]-camera[0],dy=pack->points[i][1]-camera[1],dz=pack->points[i][2]-camera[2];
        const float d=dx*dx+dy*dy+dz*dz;
        if(d<best_distance) { best_distance=d; best=i; }
    }
    return best/pack->section_records;
}

/* World position of the camera of a view matrix (world to view: p.x*v[a]+p.y*v[3+a]+p.z*v[6+a]+v[9+a]). */
static inline void nm_far_camera(const float view[12],float out[3]) {
    for(unsigned j=0;j<3;++j)
        out[j]=-(view[3*j]*view[9]+view[3*j+1]*view[10]+view[3*j+2]*view[11]);
}
#endif
