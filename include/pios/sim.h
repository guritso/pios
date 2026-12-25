#pragma once
#include <stdint.h>

/* A bounded local-card observation, not a modem or raw APDU interface.
 * SYS_SIM(operation, &status, sizeof status), slot 1 only in version 1.
 * START queues a fresh probe (or joins the in-flight one); STATUS reads
 * the last snapshot without touching the hardware. No operation accepts
 * PINs or arbitrary card commands. */
enum { SIM_STATUS_VERSION=1, SIM_STATUS=0, SIM_PROBE=1 };
enum sim_state {
    SIM_UNPROBED=0, SIM_PROBING, SIM_UNSUPPORTED, SIM_NO_ANSWER,
    SIM_BAD_ATR, SIM_PRESENT, SIM_READY, SIM_IO_ERROR, SIM_BUSY
};
enum sim_pin_state { SIM_PIN_UNKNOWN=0, SIM_PIN_DISABLED, SIM_PIN_REQUIRED, SIM_PIN_BLOCKED };
enum { SIM_VALID_ATR=1u, SIM_VALID_ICCID=2u, SIM_POWER_OFF=4u, SIM_CLEANUP_FAILED=8u };
struct pios_sim_status {
    uint32_t version, slot, state, flags;
    uint32_t voltage_mv, atr_length, convention, pin_state;
    uint32_t last_sw, elapsed_ms, attempts;
    char iccid_suffix[5]; /* Last four decimal digits only; NUL terminated. */
    uint8_t reserved[3];
};
#ifdef PIOS_SIM_DRIVER
void sim_start(void);
void sim_poll(void);
void sim_status_read(struct pios_sim_status *);
#endif
