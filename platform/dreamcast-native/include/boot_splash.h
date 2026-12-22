#ifndef DAYTONA_NATIVE_BOOT_SPLASH_H
#define DAYTONA_NATIVE_BOOT_SPLASH_H
/* make NATIVE_SPLASH=1 (local.cfg.mk; the default of a game build): the splashes at power-on while the first scene
 * loads. First enDjinn's lamp engine (<enDjinn/enj_splash.h>, in a frame loop of its own) with its sound on AICAflow
 * (enDjinn's addons/aicaflow, <enDjinn/enj_splash_aicaflow.h>), then AICAflow's logo and its sound, AICAflow's
 * driver/splash (libaicaflow_splash.a, <aicaflow/splash.h>). enDjinn's fades out to AICAflow's background. With
 * NATIVE_SH4ZAM_SPLASH=1 (the default with NATIVE_SPLASH=1) a third, SH4ZAM's point cloud (include/sh4zam_splash.h),
 * silent, starts on AICAflow's background and fades out to the game's; it, the last, is the one that holds for the
 * load, and AICAflow's then plays its own length.
 *
 * The load runs as the scene loader's job (scene_loader.h), as the attract's does in the title's frames: both
 * splashes wait for the PVR in pvr_wait_ready once a frame, which this build wraps (code/audio/idle_wait.c), so the
 * job gets the idle time of every splash frame and never runs while a splash draws (the store queues, the PVR and the
 * heap are each used by one thread at a time, and dcload's reads, which hold the CPU, fit the waits). The last
 * splash stays up until the job is done. START or A fades a splash out; enDjinn's and the last only once the job
 * is done (pressed before, as soon as it is).
 *
 * AICAflow is the splashes' alone while they play (their DSP programs, banks and flows, one splash after the other):
 * the caller starts AICAflow before (nm_sound_start), the job must not touch it, and the game's own sound
 * (nm_sound_init: the effects' bank and flows; the music follows from the first scene's commands) loads after the
 * splashes have freed their own. */
#include "scene_loader.h"

/* Runs LOAD behind the splashes, then starts the game's sound from ASSET_ROOT. The PVR's fog registers and
 * background colour, which the splashes set, are the game's again when it returns (enDjinn's puts its presort mode
 * back itself). Returns LOAD's result.
 * Before enj_state_run, after nm_loader_init. */
int nm_boot_splash(nm_loader_job_t load, const char *asset_root);
#endif
