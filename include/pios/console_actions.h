#pragma once

/* Only trusted physical-console gestures may emit these events.
 * No arbitrary commands, key streams, or application payloads. */
enum console_action {
    /* ID 0 was the retired remote screenshot request. */
    CONSOLE_PLAY_PAUSE = 1,
    CONSOLE_PREVIOUS,
    CONSOLE_NEXT,
    CONSOLE_VOLUME_UP,
    CONSOLE_VOLUME_DOWN
};

void console_action_emit(enum console_action action);
