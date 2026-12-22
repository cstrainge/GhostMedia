#ifndef GM_CURSOR_H
#define GM_CURSOR_H

#include <stdbool.h>

/* Whether the pointer is shown, no matter which app hid it. Games hide it while they hold it.
 * macOS deprecates the call behind this without offering another, and Swift cannot make it. */
bool gm_cursor_is_visible(void);

#endif
