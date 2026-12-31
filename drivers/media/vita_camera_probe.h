#pragma once
#include <stdint.h>
#include "vita_sensor.h"

/* Exclusive VITA camera board control. The diagnostic and resident driver
 * share the same allowlisted physical addresses and restoration. */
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

/* A persistent, exclusive GC6153 board session. One step per scheduler
 * pass: timed power delays and at most one sensor register transaction. */
struct camera_board_session {
    const struct camera_io *io;
    struct camera_candidate *report;
    uint32_t gate,clock,en,gpio[4],ctrl,div0,div1,buf,rail[4];
    unsigned bus_saved,gpio_saved,rails_saved;
    unsigned active,phase,index,retries;
    uint32_t deadline;
    struct camera_probe_result *all;
    const uint8_t (*pairs)[2];
};
int vita_camera_board_begin(struct camera_board_session *,const struct camera_io *,struct camera_probe_result *,const uint8_t (*)[2],unsigned count,uint32_t now);
int vita_camera_board_poll(struct camera_board_session *,uint32_t now);
int vita_camera_board_stop(struct camera_board_session *);
