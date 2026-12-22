#pragma once

/* Only trusted physical-console gestures may emit these events.
 * No arbitrary commands, key streams, or application payloads. */
enum console_action {
    CONSOLE_SHOT,
    CONSOLE_PLAY_PAUSE,
    CONSOLE_PREVIOUS,
    CONSOLE_NEXT,
    CONSOLE_VOLUME_UP,
    CONSOLE_VOLUME_DOWN
};

void console_action_emit(enum console_action action);
