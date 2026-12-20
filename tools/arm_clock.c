/* Host-only Unicorn hook for the GUI clock. The ARM guest is unchanged. */
#include <stdint.h>
#include <unicorn/arm.h>
#include <unicorn/unicorn.h>

struct clock_api {
    uc_err (*hook_add)(uc_engine *, uc_hook *, int, void *, void *, uint64_t, uint64_t, ...);
    uc_err (*hook_del)(uc_engine *, uc_hook);
    uc_err (*reg_read)(uc_engine *, int, void *);
    uc_err (*reg_write)(uc_engine *, int, const void *);
    uc_err (*mem_write)(uc_engine *, uint64_t, const void *, size_t);
    uc_err (*emu_stop)(uc_engine *);
};

struct arm_clock {
    const struct clock_api *api;
    uint64_t steps;
    uint32_t every;
    uc_err error;
};

static void advance_clock(uc_engine *uc, void *opaque, unsigned mode, unsigned size)
{
    struct arm_clock *clock = opaque;
    const struct clock_api *api = clock->api;
    uint32_t cpsr, pc, flags, lr, target = 0xffff0018;
    static const uint8_t irq[] = {5, 0, 0, 0};
    if (!clock->every)
        return;
    if ((clock->error = api->reg_read(uc, UC_ARM_REG_CPSR, &cpsr)))
        goto fail;
    if ((cpsr & 0x9f) != mode)
        return;
    if (mode == 0x10) {
        if (++clock->steps % clock->every)
            return;
    } else {
        uint32_t block = size / ((cpsr & 0x20) ? 2 : 4);
        uint32_t previous = clock->steps % clock->every;
        clock->steps += block;
        if (block < clock->every - previous)
            return;
    }

    /* Same timer interrupt injection as Vita.on_user / Vita.on_intr. */
    if ((clock->error = api->mem_write(uc, 0x8100000c, irq, sizeof irq)) ||
        (clock->error = api->reg_read(uc, UC_ARM_REG_PC, &pc)))
        goto fail;
    flags = (cpsr & ~0x3f) | 0x92;
    lr = pc + 4;
    if ((clock->error = api->reg_write(uc, UC_ARM_REG_CPSR, &flags)) ||
        (clock->error = api->reg_write(uc, UC_ARM_REG_SPSR, &cpsr)) ||
        (clock->error = api->reg_write(uc, UC_ARM_REG_LR, &lr)) ||
        (clock->error = api->reg_write(uc, UC_ARM_REG_PC, &target)))
        goto fail;
    return;
fail:
    api->emu_stop(uc);
}

static void on_instruction(uc_engine *uc, uint64_t address, uint32_t size, void *opaque)
{
    (void)address;
    (void)size;
    advance_clock(uc, opaque, 0x10, size);
}

static void on_service_block(uc_engine *uc, uint64_t address, uint32_t size, void *opaque)
{
    (void)address;
    (void)size;
    advance_clock(uc, opaque, 0x1f, size);
}

int pios_service_clock_attach(uc_engine *uc, uc_hook *hook, struct arm_clock *clock,
                              uint64_t begin, uint64_t end)
{
    return clock->api->hook_add(uc, hook, UC_HOOK_BLOCK, (void *)on_service_block,
                               clock, begin, end);
}

int pios_clock_attach(uc_engine *uc, uc_hook *hook, struct arm_clock *clock,
                      uint64_t begin, uint64_t end)
{
    return clock->api->hook_add(uc, hook, UC_HOOK_CODE, (void *)on_instruction,
                               clock, begin, end);
}

int pios_clock_detach(uc_engine *uc, uc_hook hook, const struct clock_api *api)
{
    return api->hook_del(uc, hook);
}
