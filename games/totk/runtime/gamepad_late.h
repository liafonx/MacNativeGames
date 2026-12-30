/* Tears of the Kingdom's (and Breath of the Wild's, Donkey Kong Bananza's and Pokopia's) code that needs the state of
   gamepad_core.h: the report of the button icons (tilt mode is in the shared runtime/gamepad.m). Included once, by the shared runtime/gamepad.m, after
   gamepad_core.h (GAMEPAD_GAME_LATE, gamepad_game.h). */
#ifndef TOTK_GAMEPAD_LATE_H
#define TOTK_GAMEPAD_LATE_H

/* The button icons app/launcher.m loaded for this start (TOTK_BUTTON_ICONS: xbox-position, playstation-label, switch-label,
   none, or mod when the player's mods hold their own; unset: the launcher picks none, as in a Tears of the Kingdom app), at
   the size TOTK_BUTTON_ICONS_SCALE (switch only at 2 or more: gamepad_icon_style). They change only
   at the next start (runtime/romfs.c reads them once), so a new type or controller is logged for then. Main thread. */
static void button_icons_report(const char *why) {
    const char *loaded = getenv("TOTK_BUTTON_ICONS");
    if (!loaded || !strcmp(loaded, "mod")) return;
    int detected = -1, type = runtime_gamepad_type(&detected), by_position = 1;
    if (type == GAMEPAD_TYPE_AUTO && detected < 0) return;   /* no controller now: the launcher takes the last one seen */
    const char *scale = getenv("TOTK_BUTTON_ICONS_SCALE");
    int style = gamepad_icon_style(type, detected, scale ? atoi(scale) : 1, &by_position);
    char wanted[40];
    snprintf(wanted, sizeof wanted, "%s%s%s", style < 0 ? "none" : gamepad_type_name(style), style < 0 ? "" : "-", style < 0 ? "" : by_position ? "position" : "label");
    if (strcmp(wanted, loaded)) fprintf(stderr, "[totk-input] button icons: %s now, %s from the next start (%s)\n", loaded, wanted, why);
}
static void gamepad_game_pad_attached(int type) {
    if (getenv("TOTK_BUTTON_ICONS")) {   /* the launcher's pick for auto at the next start, when no controller is on yet (a HID pad is Switch-style) */
        setting_write("controller-detected.txt", gamepad_type_name(type), "connected controller");
        button_icons_report("controller connected");
    }
}
static void gamepad_game_type_picked(void) { button_icons_report("key 6"); }

#endif
