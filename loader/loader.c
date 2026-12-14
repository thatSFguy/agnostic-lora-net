// Update loader for nRF52840 boards with the stock Adafruit UF2 bootloader.
//
// The bootloader starts this as if it were the application. It finishes any firmware
// swap that is pending (lib/fwswap), then starts the real application in slot A. It has
// no radio, no USB and no settings; it cannot be updated over the air, so it stays small.
//
// Built without libc or start files: scripts/loader_image.py.
#include <stdint.h>
#include "layout.h"
#include "../lib/fwswap/fwswap.h"

#define REG(a)            (*(volatile uint32_t*)(a))
#define NVMC_READY        REG(0x4001E400)
#define NVMC_CONFIG       REG(0x4001E504)
#define NVMC_ERASEPAGE    REG(0x4001E508)
#define WDT_RR(n)         REG(0x40010600 + 4 * (n))
#define SCB_AIRCR         REG(0xE000ED0C)

extern uint32_t __stack_top;
static uint8_t page_buf[FWS_PAGE];

static void feed(void) {
    for (int i = 0; i < 8; i++) WDT_RR(i) = 0x6E524635;   // a watchdog started by the application keeps running
}
static void nvmc_wait(void) { while (!(NVMC_READY & 1)) { } }

// The loader may only change slot A, slot B, the scratch pages and the status page.
static int writable(uint32_t addr, uint32_t n) {
    return addr >= ALN_SLOT_A && addr + n <= ALN_LAYOUT_END && addr + n > addr;
}
static void f_read(uint32_t addr, void* dst, uint32_t n) {
    const uint8_t* s = (const uint8_t*)addr; uint8_t* d = (uint8_t*)dst;
    while (n--) *d++ = *s++;
}
static void f_write(uint32_t addr, const void* src, uint32_t n) {
    if (!writable(addr, n) || (addr & 3)) return;
    const uint8_t* s = (const uint8_t*)src;
    NVMC_CONFIG = 1; nvmc_wait();
    for (uint32_t i = 0; i + 4 <= n; i += 4) {
        uint32_t w = (uint32_t)s[i] | ((uint32_t)s[i + 1] << 8) | ((uint32_t)s[i + 2] << 16) | ((uint32_t)s[i + 3] << 24);
        if (w != 0xFFFFFFFFu) { *(volatile uint32_t*)(addr + i) = w; nvmc_wait(); }
    }
    NVMC_CONFIG = 0; nvmc_wait();
}
static void f_erase(uint32_t addr) {
    if (!writable(addr, FWS_PAGE) || (addr % FWS_PAGE)) return;
    NVMC_CONFIG = 2; nvmc_wait();
    NVMC_ERASEPAGE = addr; nvmc_wait();
    NVMC_CONFIG = 0; nvmc_wait();
}

static void reset(void) { SCB_AIRCR = 0x05FA0004; for (;;) { } }

// Start the image at addr. First sd_softdevice_vector_table_base_set() (SVC 0x13) tells
// the SoftDevice where the application's vector table is, as the bootloader did for us.
// One naked routine on purpose: the SVC returns its result in r0, and a compiler that
// sees an opaque assembly body assumes r0 still holds the argument afterwards.
__attribute__((naked, noreturn, noinline)) static void start(__attribute__((unused)) uint32_t addr) {
    __asm volatile(
        "mov r4, r0\n"
        "svc 0x13\n"
        "ldr r1, [r4]\n"
        "msr msp, r1\n"
        "ldr r0, [r4, #4]\n"
        "mvn lr, #0\n"
        "bx  r0\n");
}

void reset_handler(void) {
    feed();
    fws_ctx c;
    c.slot_a = ALN_SLOT_A; c.slot_b = ALN_SLOT_B; c.slot_pages = ALN_SLOT_PAGES;
    c.scratch = ALN_SCRATCH; c.scratch_pages = ALN_SCRATCH_PAGES; c.status = ALN_STATUS;
    c.read = f_read; c.write = f_write; c.erase = f_erase; c.feed = feed; c.page = page_buf;
    (void)fws_boot(&c);

    // Start slot A if it looks like an image: stack pointer in RAM, reset vector inside the slot.
    uint32_t sp = REG(ALN_SLOT_A), pc = REG(ALN_SLOT_A + 4);
    if (sp >= 0x20000000u && sp <= 0x20040000u && (pc & 1) && pc >= ALN_SLOT_A && pc < ALN_SLOT_B) {
        start(ALN_SLOT_A);
    }
    // Nothing to start. Ask the bootloader for its USB update mode and reset, so the
    // board shows up as a drive / DFU port and is not stuck in a reset loop.
    REG(0x4000051C) = 0x57;      // POWER->GPREGRET = DFU_MAGIC_UF2_RESET
    reset();
}

static void fault_handler(void) { reset(); }

__attribute__((section(".vectors"), used)) static const void* const vectors[16] = {
    &__stack_top, reset_handler,
    fault_handler, fault_handler, fault_handler, fault_handler, fault_handler, 0,
    0, 0, 0, fault_handler, fault_handler, 0, fault_handler, fault_handler,
};
