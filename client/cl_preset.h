#ifndef cl_preset_h
#define cl_preset_h

/* r_preset, in the order the Options page lists them (games/warcraft-3/common/options_controls.h). */
enum { PRESET_CUSTOM, PRESET_SPEED, PRESET_PERFORMANCE, PRESET_BALANCED, PRESET_QUALITY, PRESET_MAXIMUM, PRESET_COUNT };

void CL_PresetFrame(void); /* sets a preset's settings when it is picked, and notices when the player changes one */
void CL_ScreenRateFrame(void); /* asks the screen for as many pictures a second as com_maxfps lets through */

#endif
