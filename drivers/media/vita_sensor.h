#pragma once
#include <stdint.h>

/* Caller owns power, reset and a 100 kHz bus. Return negative errors
 * separately from ID mismatch (0) and confirmed match (1). */
typedef int (*sensor_read)(void *bus,uint8_t addr7,uint8_t reg,uint8_t *value);
enum vita_sensor { SP0821, GC6153 };
int vita_sensor_match(enum vita_sensor sensor,sensor_read read,void *bus);
