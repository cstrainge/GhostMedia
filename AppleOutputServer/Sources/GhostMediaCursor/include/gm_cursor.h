#ifndef GM_CURSOR_H
#define GM_CURSOR_H

#include <stdbool.h>
#include <stdint.h>

/* Whether the pointer is shown, no matter which app hid it. Games hide it while they hold it.
 * macOS deprecates the call behind this without offering another, and Swift cannot make it. */
bool gm_cursor_is_visible(void);

/* Moves the pointer as a mouse does, by counts and not to a place, so that a pointer locked by
 * an app stays where it is. Needs Accessibility. Returns whether macOS took the event. */
bool gm_pointer_move_relative(int32_t dx, int32_t dy);

/* Lets this app hide the pointer while another one is in front. macOS has no documented way.
 * Returns whether it worked. */
bool gm_pointer_allow_hiding_in_background(void);

#endif
