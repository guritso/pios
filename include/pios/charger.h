#pragma once

enum { CHARGER_TEXT_CAP = 448 };
int charger_trim_init(unsigned chip);
int charger_factory_trim(void);
unsigned charger_snapshot(char *out, unsigned cap);
