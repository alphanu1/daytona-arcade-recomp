#ifndef DAYTONA_NATIVE_DEBUG_MENU_H
#define DAYTONA_NATIVE_DEBUG_MENU_H
/* make NATIVE_DEBUG_MENU=1 (the default): enDjinn's debug menu over the race, the attract and the V.R. demo
 * (code/debug_menu.c). Hold both triggers, then Down + X + Y (enDjinn's default since its PR #61). While it is open the scene's mode does not update: the
 * scene queues its frame again behind the menu (nm_practice_render_enqueue, as the inspector's pause does), the music
 * keeps being fed and the rumble pack stops. It closes once every button and trigger is released, so nothing held
 * reaches the race, and the scene's frame clock starts again as after a load: the time the menu was open is not caught
 * up on. Its rows: the race again from its start (in the race only, before its results), a new race on another
 * course (Beginner, Advanced, Expert; from the race, the attract or the V.R. demo), the draw distance (render only,
 * render/scene/draw_distance.h; the race never reads it) and, in a build that reads the pad, the steering curve and
 * dead zone (steer_curve.h: the stick to the wheel's ADC byte, input only), applied when the menu closes. Those three
 * are saved on the VMU with the settings (include/settings.h) and come back at power-on (nm_debug_menu_settings_boot).
 * The two races close the menu; the scene's next updater (code/practice.c practice_menu_take) releases its renderer
 * and enters the race as the title does (AUTO_START=1's power-on race too): a cold start on that course, the load
 * between (a few frames without a picture), the race's transmission kept, the attract's and the demo's the build's.
 * So it is the race a fresh start gives (checkpoints: NATIVE_DIAG_MENU_RACE). */
#ifdef NM_DEBUG_MENU
/* After the first enj_mode_push, before enj_state_run (code/practice.c nm_practice_run). Registers nothing in a
 * scripted build (NATIVE_RACE_SCRIPT, NATIVE_DRIVING_TEST): those read no pad. */
void nm_debug_menu_init(void);
/* code/practice.c: 1 when the current mode is the race (before phase 25: not its results or podium), the attract or
 * the V.R. demo, whose frame the menu can hold; it notes which. */
int nm_practice_menu_can_open(void);
/* code/practice.c, while the menu is open: 1 when it holds the race (the restart is possible). */
int nm_practice_menu_in_race(void);
/* code/practice.c: the course slot (0 Beginner, 1 Expert, 2 Advanced) of the held scene. */
unsigned nm_practice_menu_course(void);
/* code/practice.c: a race on COURSE (a slot as above; -1 the held race's own, the restart), taken when the menu has
 * closed. 0: not here (the restart outside the race) or a course this build cannot race; nothing asked. */
int nm_practice_menu_race(int course);
/* code/practice.c: once a menu frame, the held scene's frame again (and the music's feed). */
void nm_practice_menu_behind(void);
/* code/practice.c: the menu closed; the scene's frame clock and frame statistics start again. */
void nm_practice_menu_resume(void);
#if !defined(NATIVE_RACE_SCRIPT) && !defined(NATIVE_DRIVING_TEST)
/* code/practice.c: the pad's steering table again (nm_steer_table_build), from the menu's close, between frames. */
void nm_practice_menu_steer(float curve, int deadzone);
/* The rows' player settings are saved (include/settings.h; game_save.h): once at boot, after nm_game_save_boot and
 * before the first scene frame, a save loaded from the VMU sets the draw distance, the steering curve and dead zone
 * (the table rebuilt); no save, the build's power-on values stay. When the menu closes with one of them changed, the
 * save is requested through the writer. Builds that register no menu (scripted) never apply the card's values: they
 * keep their power-on values whatever the card holds, and a write keeps the card's own. */
void nm_debug_menu_settings_boot(void);
#endif
#endif
#endif
