#include "JacdacBridge.h"

#if JACDAC_USB_BRIDGE

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "codal_target_hal.h"
#include "stm32wbxx.h"

// End of the shared memory that the linker script fills, on the scripts that have one.
extern "C" uint8_t _eMB_MEM2 __attribute__((weak));

namespace {

constexpr uint8_t MAGIC[8] = {0x4A, 0x44, 0x6D, 0x78, 0xE9, 0xC0, 0xA6, 0xB0};
constexpr uint8_t NOBODY   = 0xFF;  // the size before the first read of a page
constexpr uint8_t QUEUE    = 10;
constexpr size_t WORDS     = 63;  // 252 bytes: a header of 12, 240 of packets

// The word where the page finds the address of the buffer: the last one of the 10 KB of SRAM2A
// open to the program. The same in every firmware of the board.
constexpr uint32_t ADDRESS_WORD = 0x200327FC;

struct Bridge {
    // What the page reads and writes.
    uint8_t magic[8];
    uint8_t irqn;  // the interrupt that the page raises
    uint8_t padding[3];
    volatile uint32_t toHost[64];
    volatile uint32_t toBoard[64];  // not read by this version

    // The frames that wait for the page.
    uint32_t queue[QUEUE][WORDS];
    uint8_t first;
    uint8_t count;
};

static_assert(offsetof(Bridge, toHost) == 12 && offsetof(Bridge, toBoard) == 268, "layout read by the page");

// In SRAM2A, with the tables of the radio: no RAM taken from the program. Nothing clears it at
// the start.
__attribute__((section("MB_MEM1"), aligned(4))) Bridge bridge;
bool started = false;

// Size of the data, in the first word of a frame. 0: the place is free.
uint8_t dataSize(uint32_t word)
{
    return (uint8_t)(word >> 16);
}

// Gives the next frame of the queue, if the page has taken the last one. Interrupts masked.
void next()
{
    if (bridge.count == 0 || dataSize(bridge.toHost[0]) != 0) return;

    const uint32_t* words = bridge.queue[bridge.first];
    const size_t n        = (JD_SERIAL_FULL_HEADER_SIZE - 4 + dataSize(words[0]) + 3) / 4;
    for (size_t i = 1; i < n; i++) bridge.toHost[i] = words[i];
    bridge.toHost[0] = words[0];  // last: it says that the frame is there

    bridge.first = (uint8_t)((bridge.first + 1) % QUEUE);
    bridge.count = (uint8_t)(bridge.count - 1);
}

}  // namespace

void codal::jacdacBridgeStart()
{
    if ((uint32_t)&_eMB_MEM2 > ADDRESS_WORD) return;  // the word is taken

    memset(&bridge, 0, sizeof(bridge));
    bridge.irqn      = LCD_IRQn;  // the STeaMi has no segment LCD
    bridge.toHost[0] = (uint32_t)NOBODY << 16;
    memcpy(bridge.magic, MAGIC, sizeof(MAGIC));
    *(volatile uint32_t*)ADDRESS_WORD = (uint32_t)&bridge;

    DBGMCU->CR |= DBGMCU_CR_DBG_SLEEP;  // the probe reads the RAM while the core sleeps too
    // after the timer and the DMA of the line, which must not wait
    NVIC_SetPriority(LCD_IRQn, (1 << __NVIC_PRIO_BITS) - 1);
    NVIC_ClearPendingIRQ(LCD_IRQn);
    NVIC_EnableIRQ(LCD_IRQn);
    started = true;
}

void codal::jacdacBridgeLog(const jd_frame_t* frame)
{
    const size_t n = JD_FRAME_SIZE(frame);
    if (!started || frame->size == 0 || n > WORDS * 4) return;

    target_disable_irq();
    if (dataSize(bridge.toHost[0]) != NOBODY && bridge.count < QUEUE) {
        memcpy(bridge.queue[(bridge.first + bridge.count) % QUEUE], frame, n);
        bridge.count = (uint8_t)(bridge.count + 1);
        next();
    }
    target_enable_irq();
}

// Raised by the page: it has taken a frame.
extern "C" void LCD_IRQHandler()
{
    target_disable_irq();
    next();
    target_enable_irq();
}

#endif
