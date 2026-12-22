/* The splashes at power-on, enDjinn's, AICAflow's, then (NATIVE_SH4ZAM_SPLASH=1) SH4ZAM's: see include/boot_splash.h.
 * Outside the LTO unit (Makefile); nothing of it is compiled without NATIVE_SPLASH=1. */
#ifdef NM_SPLASH
#include "boot_splash.h"
#include "audio/sound.h"
#include <aicaflow/splash.h>
#include <enDjinn/enj_enDjinn.h>
#include <enDjinn/enj_splash.h>
#include <enDjinn/enj_splash_aicaflow.h>
#ifdef NM_SH4ZAM_SPLASH
#include "sh4zam_splash.h"
#endif
#include <arch/timer.h>
#include <dc/maple.h>
#include <dc/maple/controller.h>
#include <dc/pvr.h>
#include <stdint.h>
#include <stdio.h>

#define FOG_TABLE_WORDS 128u

static bool load_done(void *unused) { (void)unused; return !nm_loader_busy(); }

/* The job, timed: when the load behind the splashes was done. */
static nm_loader_job_t boot_job;
static uint64_t job_end_us;
static int timed_job(void *arg) {
    const int result = boot_job(arg);
    job_end_us = timer_us_gettime64();
    return result;
}

/* START or A on any controller, pressed since the last call (as AICAflow's splash reads them). */
static bool skip_pressed(uint32_t *held) {
    uint32_t now = 0;
    MAPLE_FOREACH_BEGIN(MAPLE_FUNC_CONTROLLER, cont_state_t, st)
    now |= st->buttons & (CONT_START | CONT_A);
    MAPLE_FOREACH_END()
    const bool pressed = (now & ~*held) != 0;
    *held = now;
    return pressed;
}

static void set_bg(uint32_t rgb) {
    pvr_set_bg_color((float)(rgb >> 16) / 255.0f, (float)((rgb >> 8) & 0xffu) / 255.0f, (float)(rgb & 0xffu) / 255.0f);
}

/* enDjinn's splash in a frame loop of its own. Its update waits for the TA (pvr_wait_ready, for its presort mode)
 * before the frame's scene, every update: that is the frame's one idle wait, where the job runs, so the loop waits
 * nowhere else (a second, short wait each frame would shrink the job's budget to nothing: code/audio/idle_wait.c).
 * It holds for nothing (no .ready): AICAflow's splash after it holds for the load. A skip pressed before the load is
 * done fades out once it is. Its room and what it fades out to are AICAflow's background, which that splash starts on.
 * Returns the sound's load result. */
static int enj_splash_play(bool sound) {
    enj_splash_options_t options = ENJ_SPLASH_DEFAULTS;
    options.sound = sound ? &enj_splash_aicaflow_sound : NULL;
    /* The lit room is AICAflow's navy, which that splash starts on: no light-to-dark step between the two. The
     * dark room before it is enDjinn's default, background_to dimmed. */
    options.background_to = AFX_SPLASH_NAVY;
    options.surround = AFX_SPLASH_NAVY;
    const int refused = enj_splash_begin(&options);
    uint32_t held = 0;
    (void)skip_pressed(&held); /* a button already down does not skip */
    bool asked = false;
    uint64_t last = timer_us_gettime64();
    bool running = enj_splash_update(0.0f);
    while (running) {
        set_bg(enj_splash_screen());
        pvr_scene_begin();
        pvr_list_begin(PVR_LIST_OP_POLY);
        enj_splash_draw_opaque();
        pvr_list_finish();
        pvr_list_begin(PVR_LIST_TR_POLY);
        enj_splash_draw_translucent();
        pvr_list_finish();
        pvr_scene_finish();
        if (skip_pressed(&held)) asked = true;
        if (asked && load_done(NULL)) {
            enj_splash_skip();
            asked = false;
        }
        const uint64_t now = timer_us_gettime64();
        running = enj_splash_update((float)(now - last) * 1e-6f);
        last = now;
    }
    enj_splash_end();
    return refused;
}

int nm_boot_splash(nm_loader_job_t load, const char *asset_root) {
    /* The splash writes the fog colour, density and table: the registers as they are now come back after it. */
    uint32_t fog_table[FOG_TABLE_WORDS];
    const uint32_t fog_color = PVR_GET(PVR_FOG_TABLE_COLOR), fog_density = PVR_GET(PVR_FOG_DENSITY);
    for (unsigned i = 0; i < FOG_TABLE_WORDS; ++i) fog_table[i] = PVR_GET(PVR_FOG_TABLE_BASE + 4u * i);

    const uint64_t begin = timer_us_gettime64();
    boot_job = load;
    job_end_us = 0;
    /* Without a loader thread the job runs after the splashes. */
    const int started = nm_loader_start(timed_job, NULL, "boot");
    afx_splash_options_t options = AFX_SPLASH_DEFAULTS;
    options.sound = nm_sound_start() != 0; /* AICAflow did not start: the pictures alone */
#ifdef NM_SH4ZAM_SPLASH
    options.ready = NULL; /* AICAflow's plays its own length; SH4ZAM's, the last, holds for the load */
#else
    options.ready = load_done;
#endif
#ifdef NM_DIAG_NO_SKY
    const uint32_t game_background = 0x4f80bfu; /* about code/main.c's, for the SH4ZAM splash's fade */
#else
    const enj_color_t game_colour = enj_state_get()->video.bg_color; /* as enj_state_startup set it */
    const uint32_t game_background = (uint32_t)game_colour.r << 16 | (uint32_t)game_colour.g << 8 | game_colour.b;
#endif
    const int enj_sound = enj_splash_play(options.sound);
    const uint64_t between = timer_us_gettime64();
    const int sound = afx_splash_run(&options);
#ifdef NM_SH4ZAM_SPLASH
    /* On AICAflow's background, faded out to the game's. */
    const uint64_t shz_us = nm_sh4zam_splash_run(load_done, NULL, options.background, game_background);
#else
    const uint64_t shz_us = 0;
#endif
    /* The splash returns only once the job is done; this is the job's result (and its rest, should that change). */
    const int loaded = started ? nm_loader_finish() : timed_job(NULL);
    const uint64_t end = timer_us_gettime64();

    PVR_SET(PVR_FOG_TABLE_COLOR, fog_color);
    PVR_SET(PVR_FOG_DENSITY, fog_density);
    for (unsigned i = 0; i < FOG_TABLE_WORDS; ++i) PVR_SET(PVR_FOG_TABLE_BASE + 4u * i, fog_table[i]);
#ifdef NM_DIAG_NO_SKY
    pvr_set_bg_color(0.31f, 0.50f, 0.75f); /* as code/main.c */
#else
    set_bg(game_background);
#endif
    /* One empty frame in the game's background colour: a skipped splash leaves its last, nearly faded frame on
     * the screen, and the game's sound loads before the first scene draws. */
    pvr_wait_ready();
    pvr_scene_begin();
    pvr_list_begin(PVR_LIST_OP_POLY);
    pvr_list_finish();
    pvr_scene_finish();

    /* The splash has freed its bank, flow and DSP program: the game's sound from here. */
    (void)nm_sound_init(asset_root);
    printf("Native splash: %lu ms (enDjinn's %lu, AICAflow's %lu, SH4ZAM's %lu)%s; the load done at %lu ms; the game's "
           "sound started %lu ms after it\n", (unsigned long)((end - begin) / 1000u),
           (unsigned long)((between - begin) / 1000u), (unsigned long)((end - between - shz_us) / 1000u),
           (unsigned long)(shz_us / 1000u), !options.sound ? ", silent (AICAflow not started)" : "",
           (unsigned long)(job_end_us > begin ? (job_end_us - begin) / 1000u : 0u),
           (unsigned long)((timer_us_gettime64() - end) / 1000u));
    if (enj_sound && options.sound) printf("Native splash: enDjinn's splash was refused its sound (%d)\n", enj_sound);
    if (sound && options.sound) printf("Native splash: AICAflow refused its sound (%d)\n", sound);
    return loaded;
}
#endif
