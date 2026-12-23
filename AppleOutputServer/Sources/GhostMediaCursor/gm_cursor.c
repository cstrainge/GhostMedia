#include "gm_cursor.h"

#include <CoreGraphics/CoreGraphics.h>
#include <IOKit/hidsystem/IOHIDLib.h>
#include <IOKit/hidsystem/IOHIDShared.h>
#include <dlfcn.h>
#include <pthread.h>

#pragma clang diagnostic ignored "-Wdeprecated-declarations"

bool gm_cursor_is_visible(void) { return CGCursorIsVisible() != 0; }

static io_connect_t event_system;

static void open_event_system(void) {
    io_service_t service =
        IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
    if (service == IO_OBJECT_NULL) { return; }
    IOServiceOpen(service, mach_task_self(), kIOHIDParamConnectType, &event_system);
    IOObjectRelease(service);
}

bool gm_pointer_move_relative(int32_t dx, int32_t dy) {
    static pthread_once_t once = PTHREAD_ONCE_INIT;
    pthread_once(&once, open_event_system);
    if (event_system == IO_OBJECT_NULL) { return false; }
    NXEventData data = {0};
    data.mouseMove.dx = dx;
    data.mouseMove.dy = dy;
    IOGPoint nowhere = {0, 0};
    return IOHIDPostEvent(event_system, NX_MOUSEMOVED, nowhere, &data, kNXEventDataVersion, 0,
                          kIOHIDSetRelativeCursorPosition) == KERN_SUCCESS;
}

bool gm_pointer_allow_hiding_in_background(void) {
    /* Looked up, so that the app still starts if a later macOS drops them. */
    int (*connection)(void) = (int (*)(void))dlsym(RTLD_DEFAULT, "_CGSDefaultConnection");
    int (*set_property)(int, int, CFStringRef, CFTypeRef) =
        (int (*)(int, int, CFStringRef, CFTypeRef))dlsym(RTLD_DEFAULT, "CGSSetConnectionProperty");
    if (connection == NULL || set_property == NULL) { return false; }
    int own = connection();
    return set_property(own, own, CFSTR("SetsCursorInBackground"), kCFBooleanTrue) == 0;
}
