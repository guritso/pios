#pragma once
#include <stdint.h>
#include "vita_sensor.h"

/* Isolated VITA board diagnostic. Never call from the normal kernel.
 * All callbacks use the physical board addresses; failures are explicit. */
struct camera_io {
    uint32_t (*read)(void *,uint32_t);
    void (*write)(void *,uint32_t,uint32_t);
    int (*adi_read)(void *,uint32_t,uint32_t *);
    int (*adi_write)(void *,uint32_t,uint32_t);
    void (*delay)(void *,unsigned);
    void *ctx;
};
struct camera_candidate {
    int result;
    unsigned reads;
    uint8_t last_reg,last_value;
};
struct camera_probe_result {
    struct camera_candidate candidate[2];
    uint32_t initial_ctrl, initial_rails[4], gpio52, pads[4], apb, clock, enable, sf;
    unsigned stage,restore_bits;
    uint32_t final_rails[4], gpio_before[4], gpio_after[4];
    uint32_t bus_before[4],bus_after[4],final_apb,final_clock,final_enable;
    int matched; /* 0 = no ID; SP0821+1 / GC6153+1 = match */
    int restore;
};
int vita_camera_probe(const struct camera_io *,struct camera_probe_result *);
