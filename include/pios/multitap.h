#pragma once
enum { TAP_LOWER, TAP_UPPER, TAP_DIGITS, TAP_MODES };

static inline const char *tap_label(unsigned mode)
{
    return mode == TAP_DIGITS ? "123" : mode == TAP_UPPER ? "ABC" : "abc";
}

/* Return the next character and wrap the cycle for this digit. */
static inline char tap_char(unsigned mode, int key, unsigned *pos)
{
    static const char *const map[] = {
        " 0", "./-1_:=@+#*,!?$%&()[]{}<>|~^;'\"\\", "abc2", "def3", "ghi4",
        "jkl5", "mno6", "pqrs7", "tuv8", "wxyz9"
    };
    if (mode == TAP_DIGITS) return key;
    const char *set = map[key - '0'];
    if (!set[*pos]) *pos = 0;
    char c = set[*pos];
    return mode == TAP_UPPER && c >= 'a' && c <= 'z' ? c - 'a' + 'A' : c;
}
