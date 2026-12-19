#ifndef FALLOUT_PLATFORM_RGDS_DUALSCREEN_H_
#define FALLOUT_PLATFORM_RGDS_DUALSCREEN_H_

#include <SDL.h>
#include <stdint.h>

namespace fallout {

// Initialize secondary DRM scanout (top screen) and start background presenter thread.
// Call after SDL_CreateRenderer / first present so SDL2 already holds the primary CRTC.
void rgds_dualscreen_init();

// Cleanly stop presenter thread and restore saved CRTC on exit.
void rgds_dualscreen_shutdown();

// Push a message line from display_print() to the top screen's combat/message log.
void rgds_top_push_log(const char* line);

// Trigger Motion Sensor scanner on the top screen automap (bound to X / KEY_TAB).
void rgds_top_trigger_scanner();

void rgds_on_frame_present(SDL_Surface* bottomRgbSurface);

enum class RgdsTouchAction { None, WorldTap, WorldHold, UiTap, UiHold, UiDrag, Cancel };

bool rgds_touch_handle_event(const SDL_Event* e);
void rgds_touch_cancel();
bool rgds_touch_get_mouse(int* outAbsX, int* outAbsY, int* outButtons, int* outWheelX, int* outWheelY);
RgdsTouchAction rgds_touch_action();
bool rgds_touch_is_down();

} // namespace fallout

#endif // FALLOUT_PLATFORM_RGDS_DUALSCREEN_H_
