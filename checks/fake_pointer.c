// Real compositor pointer for a private KWin (org_kde_kwin_fake_input; KWin offers it to clients of a
// private virtual session). Reads commands from stdin, answers "ok t=SECONDS COMMAND" per line.
// Built by checks/menu_pointer.py with wayland-scanner and plasma-wayland-protocols.
//   move X Y   absolute logical position     click   left press+release
//   down / up  left button                    key N   evdev key press+release
//   sleep MS
#include "fake-input-client.h"
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <wayland-client.h>
#include <time.h>
static double now(void){struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);return t.tv_sec+t.tv_nsec*1e-9;}

static struct org_kde_kwin_fake_input* fake;
static void global(void* d, struct wl_registry* r, uint32_t name, const char* iface, uint32_t version) {
    (void)d;
    if (!strcmp(iface, org_kde_kwin_fake_input_interface.name))
        fake = wl_registry_bind(r, name, &org_kde_kwin_fake_input_interface, version < 4 ? version : 4);
}
static void global_remove(void* d, struct wl_registry* r, uint32_t n) { (void)d; (void)r; (void)n; }
static const struct wl_registry_listener listener = {global, global_remove};

int main(void) {
    struct wl_display* display = wl_display_connect(NULL);
    if (!display) { fprintf(stderr, "fakeptr: no wayland display\n"); return 1; }
    struct wl_registry* registry = wl_display_get_registry(display);
    wl_registry_add_listener(registry, &listener, NULL);
    wl_display_roundtrip(display);
    if (!fake) { fprintf(stderr, "fakeptr: org_kde_kwin_fake_input not offered\n"); return 1; }
    org_kde_kwin_fake_input_authenticate(fake, "pusu-check", "menu pointer test");
    wl_display_roundtrip(display);
    char line[128];
    while (fgets(line, sizeof line, stdin)) {
        double x, y; int n;
        if (sscanf(line, "move %lf %lf", &x, &y) == 2)
            org_kde_kwin_fake_input_pointer_motion_absolute(fake, wl_fixed_from_double(x), wl_fixed_from_double(y));
        else if (!strncmp(line, "down", 4)) org_kde_kwin_fake_input_button(fake, 0x110, 1);
        else if (!strncmp(line, "up", 2)) org_kde_kwin_fake_input_button(fake, 0x110, 0);
        else if (!strncmp(line, "click", 5)) {
            org_kde_kwin_fake_input_button(fake, 0x110, 1); wl_display_roundtrip(display); usleep(60000);
            org_kde_kwin_fake_input_button(fake, 0x110, 0);
        } else if (sscanf(line, "key %d", &n) == 1) {
            org_kde_kwin_fake_input_keyboard_key(fake, (uint32_t)n, 1); wl_display_roundtrip(display); usleep(60000);
            org_kde_kwin_fake_input_keyboard_key(fake, (uint32_t)n, 0);
        } else if (sscanf(line, "sleep %d", &n) == 1) { wl_display_roundtrip(display); usleep((useconds_t)n * 1000); }
        if (wl_display_roundtrip(display) < 0) { fprintf(stderr, "fakeptr: connection lost\n"); return 1; }
        printf("ok t=%.3f %s", now(), line); fflush(stdout);
    }
    wl_display_disconnect(display);
    return 0;
}
