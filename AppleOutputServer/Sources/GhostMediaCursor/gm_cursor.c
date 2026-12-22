#include "gm_cursor.h"

#include <CoreGraphics/CoreGraphics.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

bool gm_cursor_is_visible(void) { return CGCursorIsVisible() != 0; }
