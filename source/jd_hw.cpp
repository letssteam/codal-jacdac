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

// Length (µs) of the low pulses around a frame: 11 to 15 µs in the specification.
#define JD_PULSE_US 11
// Time (µs) between the start pulse and the first byte: 40 µs at least in the specification.
#define JD_PULSE_GAP_US 50

static DMASingleWireSerial* sws;
static cb_t tim_cb;
static volatile uint8_t status;
static uint16_t currEvent;
static uint16_t rxSize;

void codal::jd_hw_set_serial(DMASingleWireSerial* serial)
{
    sws = serial;
}

extern "C" void log_pin_set(int, int) {}

extern "C" void jd_panic(void)
{
    target_panic(DEVICE_JACDAC_ERROR);
}

static void tim_callback(Event e)
{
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
    if (currEvent == 0) currEvent = 1;
    tim_cb = cb;
    system_timer_event_after_us(delta, DEVICE_ID, currEvent);
    system_timer_cancel_event(DEVICE_ID, prev);  // make sure we don't get the same slot
    target_enable_irq();
}

// The line back to an input that calls line_falling() on an edge.
static void setup_exti()
{
    sws->setMode(SingleWireDisconnected);
    // force transition to output so that the pin is reconfigured.
    // also drive the bus high for a little bit.
    sws->p.setDigitalValue(1);
    sws->p.getDigitalValue(PullMode::Up);
    sws->p.eventOn(DEVICE_PIN_INTERRUPT_ON_EDGE);
}

static void line_falling(int lineV)
{
    if (lineV) return;  // rising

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
                // send break signal
                sws->p.setDigitalValue(0);
                target_wait_us(JD_PULSE_US);
                sws->p.setDigitalValue(1);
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

    target_wait_us(JD_PULSE_US);
    status |= STATUS_IN_TX;
    sws->p.setDigitalValue(1);

    target_wait_us(JD_PULSE_GAP_US);

    sws->sendDMA((uint8_t*)data, numbytes);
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
    setup_exti();
}

extern "C" int uart_wait_high()
{
    int timeout = 1'000;  // should be around 100-1000us
    while (timeout-- > 0 && sws->p.getDigitalValue() == 0)
        ;
    if (timeout <= 0) return -1;
    return 0;
}
