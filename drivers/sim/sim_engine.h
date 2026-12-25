#pragma once
#include <stdint.h>
#include "pios/sim.h"

/* Injected hardware operations; all are bounded, one scheduler poll never
 * waits for a timer/FIFO. ADI operations return false on a bus/readback error. */
struct sim_io {
    uint32_t (*read)(void *,uint32_t);
    void (*write)(void *,uint32_t,uint32_t);
    int (*adi_read)(void *,uint32_t,uint32_t *);
    int (*adi_write)(void *,uint32_t,uint32_t);
    void *ctx;
};
void sim_engine_begin(const struct sim_io *,uint32_t);
void sim_engine_tick(const struct sim_io *,uint32_t);
void sim_engine_read(struct pios_sim_status *);
void sim_engine_unsupported(void);
