// The Jacdac line over a CODAL DMASingleWireSerial: timer, start pulse, DMA transfers, break.
// Ported from hw.cpp of pxt-jacdac (MIT, Copyright (c) Microsoft Corporation): same sequence
// and same timings as on the micro:bit, without the MakeCode runtime.

#include "CodalJacdac.h"
#include "ErrorNo.h"
#include "EventModel.h"
#include "Timer.h"
#include "codal_target_hal.h"
#include "jdlow.h"

using namespace codal;

#define DEVICE_ID   DEVICE_ID_JACDAC_PHYS

#define LOG(msg, ...) DMESG("JD: " msg, ##__VA_ARGS__)

#define STATUS_IN_RX 0x01
#define STATUS_IN_TX 0x02

// Waits (µs) that make the low pulses around a frame: 11 to 15 µs in the specification. Switching
// the pin adds to them: measured on a STeaMi V1c, a wait of 11 µs gave a start pulse of 15.25 µs
// and an end pulse of 14.5 to 14.75 µs. These waits aim at 12.5 µs.
#define JD_START_PULSE_WAIT_US 8
#define JD_END_PULSE_WAIT_US   9
// Wait (µs) between the start pulse and the transfer. On the line the first byte comes about 21 µs
// later (the USART opens with an idle frame): measured 71 µs for a wait of 50 on a STeaMi V1c.
// The specification asks for 40 µs at least, and the KittenBot modules were seen to restart on a
// silence of 60 µs or more: this wait aims at 51 µs.
#define JD_PULSE_GAP_US 30

static DMASingleWireSerial* sws;
static cb_t tim_cb;
static volatile uint8_t status;
static uint16_t currEvent;
static uint16_t rxSize;
// The line stayed low after an error (a module without power, a short): edges are ignored
// until it is high again. Without it, every attempt would wait 1 ms with interrupts masked.
static volatile bool lineStuck;

// Timer event that ends a transmission whose end the USART never reported.
#define TX_WATCHDOG_EVENT 0xFFFF
// Margin (µs) of the watchdog over the time of the bytes.
#define TX_WATCHDOG_MARGIN_US 2000

static void setup_exti();
static void release_line();

void codal::jd_hw_set_serial(DMASingleWireSerial* serial)
{
    sws = serial;
}

extern "C" void log_pin_set(int, int) {}

extern "C" void jd_panic(void)
{
    target_panic(DEVICE_JACDAC_ERROR);
}

static void tx_watchdog()
{
    target_disable_irq();
    if (status & STATUS_IN_TX) {
        LOG("tx lost");
        status &= ~STATUS_IN_TX;
        sws->abortDMA();
        jd_tx_completed(-1);
        release_line();
    }
    target_enable_irq();
}

static void tim_callback(Event e)
{
    if (e.value == TX_WATCHDOG_EVENT) {
        tx_watchdog();
        return;
    }

    cb_t f = tim_cb;
    if (f && e.value == currEvent) {
        tim_cb = NULL;
        f();
    }
}

extern "C" void tim_init()
{
    EventModel::defaultEventBus->listen(DEVICE_ID, 0, tim_callback, MESSAGE_BUS_LISTENER_IMMEDIATE);
}

extern "C" uint64_t tim_get_micros(void)
{
    return system_timer_current_time_us();
}

extern "C" void tim_set_timer(int delta, cb_t cb)
{
    // compensate for overheads
    delta -= JD_TIM_OVERHEAD;
    if (delta < 20) delta = 20;
    target_disable_irq();
    uint16_t prev = currEvent;
    currEvent++;
    if (currEvent == 0 || currEvent == TX_WATCHDOG_EVENT) currEvent = 1;
    tim_cb = cb;
    system_timer_event_after_us(delta, DEVICE_ID, currEvent);
    system_timer_cancel_event(DEVICE_ID, prev);  // make sure we don't get the same slot
    target_enable_irq();
}

// The line back to an input that calls line_falling() on an edge. Unlike the micro:bit, it never
// drives the line high here: after a reception, another device may already send its start pulse.
static void setup_exti()
{
    sws->setMode(SingleWireDisconnected);
    sws->p.getDigitalValue(PullMode::Up);
    sws->p.eventOn(DEVICE_PIN_INTERRUPT_ON_EDGE);
}

// The same after an error, without driving the line: something may hold it low.
static void release_line()
{
    sws->setMode(SingleWireDisconnected);
    if (sws->p.getDigitalValue(PullMode::Up) == 0) lineStuck = true;
    sws->p.eventOn(DEVICE_PIN_INTERRUPT_ON_EDGE);
}

static void line_falling(int lineV)
{
    if (lineStuck) {
        // nothing until the line is back high
        if (lineV) lineStuck = false;
        return;
    }
    // The line was high when the interrupt was armed, and stale edges were dropped: this edge is
    // the start pulse, even when it is read here after its end (it lasts 11 to 15 µs, and the
    // level is then high again). Its rising edge never comes here: the interrupt is masked below.

    if (sws->p.isOutput()) return;  // our own pulse

    // jdlow expects to run here above every other interrupt of the stack
    target_disable_irq();
    if (status & (STATUS_IN_RX | STATUS_IN_TX)) {
        target_enable_irq();
        return;
    }
    sws->p.eventOn(DEVICE_PIN_EVENT_NONE);
    jd_line_falling();
    target_enable_irq();
}

static void sws_done(uint16_t errCode)
{
    switch (errCode) {
        case SWS_EVT_DATA_SENT:
            if (status & STATUS_IN_TX) {
                status &= ~STATUS_IN_TX;
                sws->setMode(SingleWireDisconnected);
                // force reconfigure
                sws->p.getDigitalValue();
                system_timer_cancel_event(DEVICE_ID, TX_WATCHDOG_EVENT);
                // send break signal; no other interrupt may stretch it
                target_disable_irq();
                sws->p.setDigitalValue(0);
                target_wait_us(JD_END_PULSE_WAIT_US);
                sws->p.setDigitalValue(1);
                sws->p.getDigitalValue(PullMode::Up);  // released at once: the line is shared
                target_enable_irq();
                jd_get_diagnostics()->packets_sent++;
                jd_tx_completed(0);
            }
            break;
        case SWS_EVT_ERROR:  // brk condition
            if (!(status & STATUS_IN_RX)) {
                LOG("SWS error");
                jd_panic();
            }
            else {
                return;
            }
            break;
        case SWS_EVT_DATA_RECEIVED:
            if (status & STATUS_IN_RX) {
                status &= ~STATUS_IN_RX;
                int left = (int)rxSize - sws->getBytesReceived();
                if (left < 0 || left > (int)rxSize) left = 0;
                sws->setMode(SingleWireDisconnected);
                jd_rx_completed(left);
            }
            else {
                LOG("double complete");
            }
            sws->abortDMA();
            break;
    }
    setup_exti();
}

extern "C" void uart_init_()
{
    if (!sws) {
        DMESG("Jacdac SWS disabled");
        return;
    }

    sws->setBaud(1'000'000);

    sws->p.setIRQ(line_falling);
    sws->setIRQ(sws_done);
    setup_exti();
}

extern "C" int uart_start_tx(const void* data, uint32_t numbytes)
{
    if (!sws) {
        jd_tx_completed(0);
        return 0;
    }

    if (status & STATUS_IN_TX) jd_panic();

    target_disable_irq();
    if (status & STATUS_IN_RX) {
        target_enable_irq();
        return -1;
    }
    if (lineStuck) {
        if (sws->p.getDigitalValue() == 0) {
            target_enable_irq();
            return -1;
        }
        lineStuck = false;
    }
    sws->p.eventOn(DEVICE_PIN_EVENT_NONE);
    int val = sws->p.getDigitalValue();
    // try to pull the line low, provided it currently reads as high
    if (val == 0 || sws->p.getAndSetDigitalValue(0)) {
        // we failed - the line was low - start reception
        // jd_line_falling() would normally execute from EXTI, which has high
        // priority - we simulate this by completely disabling IRQs
        jd_line_falling();
        target_enable_irq();
        return -1;
    }

    target_wait_us(JD_START_PULSE_WAIT_US);
    status |= STATUS_IN_TX;
    sws->p.setDigitalValue(1);

    target_wait_us(JD_PULSE_GAP_US);

    sws->sendDMA((uint8_t*)data, numbytes);
    // 10 µs a byte at 1 Mbaud
    system_timer_event_after_us(numbytes * 10 + TX_WATCHDOG_MARGIN_US, DEVICE_ID, TX_WATCHDOG_EVENT);
    target_enable_irq();

    return 0;
}

extern "C" void uart_flush_rx(void)
{
    // nothing to do
}

extern "C" void uart_start_rx(void* data, uint32_t maxbytes)
{
    if (status & STATUS_IN_RX) jd_panic();
    status |= STATUS_IN_RX;
    rxSize = (uint16_t)maxbytes;
    sws->receiveDMA((uint8_t*)data, maxbytes);
}

extern "C" void uart_disable()
{
    sws->abortDMA();
    status = 0;
    system_timer_cancel_event(DEVICE_ID, TX_WATCHDOG_EVENT);
    release_line();
}

extern "C" int uart_wait_high()
{
    int timeout = 1'000;  // should be around 100-1000us
    while (timeout-- > 0 && sws->p.getDigitalValue() == 0)
        ;
    if (timeout <= 0) return -1;
    return 0;
}
