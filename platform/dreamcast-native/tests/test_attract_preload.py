"""The attract's start after a preload: taken when it loaded, released and loaded again when it failed."""
import os
from pathlib import Path
import subprocess
import tempfile

root = Path(__file__).resolve().parents[1]
game = (root / "code/practice.c").read_text()
body = game.split("static int practice_attract_preloaded;", 1)[1]
_, body = body.split("int nm_practice_attract_preload(void) {", 1)
body = "int nm_practice_attract_preload(void) {" + body.split("/* The cinematic attract's ticks", 1)[0]
source = r'''
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stddef.h>
typedef struct { int unused; } nm_frame_clock_t;
static struct {
    int failed,inspect_paused;
    uint64_t last_us,update_max_us,frame_window_us,work_last_us,work_window_us,render_window_us;
    unsigned intervals,frame_tenths_ms,work_tenths_ms,render_tenths_ms,late_frames;
    size_t late_flip,late_vblank;
    nm_frame_clock_t frame_clock;
    unsigned course;
    struct { uint32_t object_clock,phase_clock; } intro;
} practice;
static struct { int view; } practice_pool;
static const char *practice_root="/pc";
static const char *practice_attract_stage="attract";
static int practice_attract_ready,practice_attract_preloaded,practice_credit_pending;
static int practice_mode;
/* The renderer: a load onto loaded materials fails (materials.c's guard), a release frees them. */
static int loaded,releases,prepares,fail_next,modes;
static void nm_practice_render_release(void) { loaded=0;++releases; }
static int practice_attract_prepare(void *unused) {
    (void)unused;++prepares;practice_attract_ready=0;
    if(loaded) return 0;
    loaded=1;
    if(fail_next) { fail_next=0;return 0; }
    practice_attract_ready=1;return 1;
}
/* scene_loader.h: a job started runs in the title's frames; here at once or at the finish. */
typedef int (*nm_loader_job_t)(void *);
static nm_loader_job_t job;
static int state,result,job_late;
static int nm_loader_start(nm_loader_job_t j,void *arg,const char *name) {
    (void)arg;(void)name;
    if(state==1) return 0;
    job=j;
    if(job_late) state=1; else { result=j(NULL);state=2; }
    return 1;
}
static int nm_loader_busy(void) { return state==1; }
static int nm_loader_finish(void) { if(state==1) { result=job(NULL);state=2; } return state==2 ? result : 0; }
static void nm_loader_report(void) {}
static void nm_palette_ram_defer(void) {}
static int nm_palette_ram_flush(void) { return 1; }
static uint32_t nm_frontend_counter(void) { return 7; }
static void *nm_game_records(unsigned course) { (void)course;return NULL; }
static void nm_attract_2d_phase2(unsigned course,void *records,int view) { (void)course;(void)records;(void)view; }
static void nm_attract_2d_cinematic(unsigned phase,uint32_t clock,int x) { (void)phase;(void)clock;(void)x; }
static void enj_mode_set(int *mode) { (void)mode;++modes; }
''' + body + r'''
int main(void) {
    /* No preload (the boot): loaded at the start. */
    assert(nm_practice_attract_start() && prepares==1 && !releases && modes==1);
    loaded=0;
    /* A preload done in the title: taken as it is. */
    assert(nm_practice_attract_preload() && practice_attract_ready);
    assert(nm_practice_attract_start() && prepares==2 && !releases && modes==2);
    loaded=0;
    /* A preload still running at the start: finished there, taken. */
    job_late=1;assert(nm_practice_attract_preload() && nm_practice_attract_loading());
    assert(nm_practice_attract_start() && prepares==3 && !releases && modes==3);
    loaded=0;
    /* A preload that failed in the title's frames: released, loaded again. */
    job_late=0;fail_next=1;assert(nm_practice_attract_preload() && !practice_attract_ready && loaded);
    assert(nm_practice_attract_start() && prepares==5 && releases==1 && modes==4);
    loaded=0;
    /* The same, still running at the start. */
    job_late=1;fail_next=1;assert(nm_practice_attract_preload());
    assert(nm_practice_attract_start() && prepares==7 && releases==2 && modes==5);
    loaded=0;
    /* A preload given up (a credit in the title) leaves nothing for the next start to release. */
    job_late=0;assert(nm_practice_attract_preload());
    nm_practice_attract_abandon();assert(releases==3 && !practice_attract_ready);
    assert(nm_practice_attract_start() && prepares==9 && releases==3 && modes==6);
    return 0;
}
'''
with tempfile.TemporaryDirectory(prefix="daytona-attract-preload-") as tmp:
    path = Path(tmp)
    (path / "check.c").write_text(source)
    subprocess.run([os.environ.get("HOST_CC", "cc"), "-std=c11", "-Wall", "-Wextra", "-Werror",
                    "-fsanitize=address,undefined", str(path / "check.c"), "-o", str(path / "check")], check=True)
    subprocess.run([str(path / "check")], check=True)
print("PASS: the attract starts after a preload that loaded, ran late, failed or was given up")
