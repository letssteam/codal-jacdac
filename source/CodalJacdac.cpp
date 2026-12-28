// The frame queues come from app.cpp of pxt-jacdac (MIT, Copyright (c) Microsoft Corporation).

#include "CodalJacdac.h"

#include <cstdlib>
#include <cstring>

#include "CodalFiber.h"
#include "ErrorNo.h"
#include "EventModel.h"
#include "JacdacBridge.h"
#include "Timer.h"
#include "codal_target_hal.h"

using namespace codal;

namespace {

struct LinkedFrame {
    LinkedFrame* next;
    uint32_t timestamp_ms;
    jd_frame_t frame;
};

constexpr size_t LINKED_FRAME_HEADER_SIZE = sizeof(uint32_t) + sizeof(void*);

LinkedFrame* volatile rxQ;
LinkedFrame* volatile txQ;
LinkedFrame* superFrameRX;
volatile bool dataReadyRaised;

// Appends a copy of the frame to a queue, unless it is full.
int copyAndAppend(LinkedFrame* volatile* q, jd_frame_t* frame, int max)
{
    auto buf = (LinkedFrame*)malloc(JD_FRAME_SIZE(frame) + LINKED_FRAME_HEADER_SIZE);
    if (buf == NULL) return -1;

    buf->timestamp_ms = (uint32_t)system_timer_current_time();
    memcpy(&buf->frame, frame, JD_FRAME_SIZE(frame));

    target_disable_irq();
    auto last = *q;
    int num   = 0;
    buf->next = NULL;
    while (last && last->next) {
        last = last->next;
        num++;
    }
    if (num < max) {
        if (last)
            last->next = buf;
        else
            *q = buf;
        buf = NULL;
    }
    target_enable_irq();

    if (buf == NULL) return 0;

    free(buf);
    return -1;
}

void queueCount()
{
    if (txQ == NULL) Event(DEVICE_ID_JACDAC, JACDAC_EVT_TX_EMPTY);
}

// The next packet received, or NULL. It stays valid until the next call.
jd_packet_t* nextPacket()
{
    if (superFrameRX && jd_shift_frame(&superFrameRX->frame) == 0) {
        free(superFrameRX);
        superFrameRX = NULL;
    }

    if (!superFrameRX) {
        target_disable_irq();
        if ((superFrameRX = rxQ) != NULL) rxQ = rxQ->next;
        if (!superFrameRX) dataReadyRaised = false;
        target_enable_irq();

        if (!superFrameRX) return NULL;
    }

    return (jd_packet_t*)&superFrameRX->frame;
}

}  // namespace

// Called by jdlow.c, in interrupts.
extern "C" {

jd_frame_t* app_pull_frame()
{
    target_disable_irq();
    jd_frame_t* res = NULL;
    if (txQ) {
        res = &txQ->frame;
        txQ = txQ->next;
    }
    target_enable_irq();
    return res;
}

void app_queue_annouce()
{
    queueCount();
    // The announce leaves from here, in the tick of the bus: it does not wait for a fiber.
    if (Jacdac::instance != NULL) Jacdac::instance->queueAnnounce();
    Event(DEVICE_ID_JACDAC, JACDAC_EVT_QUEUE_ANNOUNCE);
}

int app_handle_frame(jd_frame_t* frame)
{
    jacdacBridgeLog(frame);
    if (copyAndAppend(&rxQ, frame, JACDAC_QUEUE_LENGTH) < 0) return -1;

    if (!dataReadyRaised) {
        dataReadyRaised = true;
        Event(DEVICE_ID_JACDAC, JACDAC_EVT_DATA_READY);
    }
    return 0;
}

void app_frame_sent(jd_frame_t* frame)
{
    jacdacBridgeLog(frame);
    free((uint8_t*)frame - LINKED_FRAME_HEADER_SIZE);
    if (txQ) jd_packet_ready();
    queueCount();
}

}  // extern "C"

Jacdac* Jacdac::instance = NULL;

int JacdacDevice::indexOf(uint32_t serviceClass) const
{
    for (int i = 1; i < serviceCount; i++) {
        if (services[i] == serviceClass) return i;
    }
    return -1;
}

Jacdac::Jacdac(DMASingleWireSerial& serial, uint64_t deviceId, uint16_t id)
    : serial(serial),
      selfId(deviceId),
      restarts(0),
      started(false),
      processing(false),
      count(0),
      handler(NULL),
      handlerContext(NULL),
      wanted(false),
      answered(false),
      wantedDevice(0),
      wantedIndex(0),
      wantedCommand(0),
      answerSize(0)
{
    this->id = id;
    instance = this;
    memset(devices, 0, sizeof(devices));
}

void Jacdac::start()
{
    if (started) return;
    started = true;

    jd_seed_random((uint32_t)selfId ^ (uint32_t)(selfId >> 32));

    if (EventModel::defaultEventBus) {
        EventModel::defaultEventBus->listen(id, JACDAC_EVT_DATA_READY, this, &Jacdac::onDataReady);
        EventModel::defaultEventBus->listen(id, JACDAC_EVT_QUEUE_ANNOUNCE, this, &Jacdac::onAnnounce);
    }

    jacdacBridgeStart();
    jd_hw_set_serial(&serial);
    jd_init();
}

bool Jacdac::isRunning()
{
    return started && jd_is_running() != 0;
}

int Jacdac::sendPacket(uint64_t device, uint8_t flags, uint8_t serviceIndex, uint16_t command, const void* payload,
                       uint8_t size)
{
    if (!started) return DEVICE_NOT_SUPPORTED;
    if (size > JD_SERIAL_PAYLOAD_SIZE || (size > 0 && payload == NULL)) return DEVICE_INVALID_PARAMETER;

    jd_frame_t frame;
    return queueFrame(frame, device, flags, serviceIndex, command, payload, size);
}

int Jacdac::queueFrame(jd_frame_t& frame, uint64_t device, uint8_t flags, uint8_t serviceIndex, uint16_t command,
                       const void* payload, uint8_t size)
{
    memset(&frame, 0, JD_SERIAL_FULL_HEADER_SIZE);
    frame.flags             = flags;
    frame.device_identifier = device;
    jd_reset_frame(&frame);
    void* data = jd_push_in_frame(&frame, serviceIndex, command, size);
    if (data == NULL) return DEVICE_INVALID_PARAMETER;
    if (size > 0) memcpy(data, payload, size);
    // the padding of the payload is sent: keep it clean
    for (unsigned i = size + 4; i < frame.size; i++) frame.data[i] = 0;
    jd_compute_crc(&frame);

    if (copyAndAppend(&txQ, &frame, JACDAC_QUEUE_LENGTH) < 0) {
        sendFailures = sendFailures + 1;
        return DEVICE_NO_RESOURCES;
    }

    jd_packet_ready();
    return DEVICE_OK;
}

// Called from the tick of the bus (interrupt): no big frame on that stack.
void Jacdac::queueAnnounce()
{
    static jd_frame_t frame;

    if (restarts < 0x0F) restarts++;
    const uint8_t payload[] = {restarts, JACDAC_ANNOUNCE_CLIENT_FLAGS, 1, 0};  // 1: packets sent
    announces = announces + 1;
    queueFrame(frame, selfId, 0, JD_SERVICE_NUMBER_CTRL, JD_CMD_ADVERTISEMENT_DATA, payload, sizeof(payload));
}

int Jacdac::sendCommand(const JacdacDevice& device, uint8_t serviceIndex, uint16_t command, const void* payload,
                        uint8_t size)
{
    return sendPacket(device.id, JD_FRAME_FLAG_COMMAND, serviceIndex, command, payload, size);
}

int Jacdac::requestRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg)
{
    return sendCommand(device, serviceIndex, JD_CMD_GET_REG | reg);
}

int Jacdac::setRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg, const void* payload,
                        uint8_t size)
{
    return sendCommand(device, serviceIndex, JD_CMD_SET_REG | reg, payload, size);
}

int Jacdac::readRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg, void* out, uint8_t capacity,
                         uint32_t timeoutMs)
{
    if (out == NULL) return DEVICE_INVALID_PARAMETER;

    // copies: the device may leave the table while we wait
    const uint64_t target = device.id;

    for (int attempt = 0; attempt < 3; attempt++) {
        wantedDevice  = target;
        wantedIndex   = serviceIndex;
        wantedCommand = JD_CMD_GET_REG | reg;
        answered      = false;
        wanted        = true;

        if (sendPacket(target, JD_FRAME_FLAG_COMMAND, serviceIndex, wantedCommand) == DEVICE_OK) {
            const CODAL_TIMESTAMP limit = system_timer_current_time() + timeoutMs;
            while (!answered && system_timer_current_time() < limit) {
                process();
                if (!answered) fiber_sleep(1);
            }
        }
        wanted = false;

        if (answered) {
            const uint8_t n = answerSize < capacity ? answerSize : capacity;
            memcpy(out, answer, n);
            return n;
        }
    }

    return DEVICE_NO_DATA;
}

void Jacdac::onPacket(JacdacPacketHandler handler, void* context)
{
    this->handler        = handler;
    this->handlerContext = context;
}

void Jacdac::process()
{
    // A packet handler that calls back here (readRegister() does) gets nothing: see onPacket().
    if (processing) return;
    processing = true;

    jd_packet_t* packet;
    while ((packet = nextPacket()) != NULL) handlePacket(packet);

    processing = false;
}

void Jacdac::handlePacket(jd_packet_t* packet)
{
    // The first packet of a frame is not checked against the size of its frame before here.
    if (packet->service_size + 4 > packet->_size) return;

    const bool isCommand = (packet->flags & JD_FRAME_FLAG_COMMAND) != 0;

    if (!isCommand && packet->device_identifier != selfId) {
        if (packet->service_number == JD_SERVICE_NUMBER_CTRL && packet->service_command == JD_CMD_ADVERTISEMENT_DATA) {
            handleAnnounce(packet);
        }

        if (wanted && !answered && packet->device_identifier == wantedDevice &&
            packet->service_number == wantedIndex && packet->service_command == wantedCommand) {
            answerSize = packet->service_size > sizeof(answer) ? sizeof(answer) : packet->service_size;
            memcpy(answer, packet->data, answerSize);
            answered = true;
        }
    }

    if (handler != NULL) handler(packet, handlerContext);
}

void Jacdac::handleAnnounce(jd_packet_t* packet)
{
    if (packet->service_size < 4) return;

    JacdacDevice* d = NULL;
    for (int i = 0; i < count; i++) {
        if (devices[i].id == packet->device_identifier) {
            d = &devices[i];
            break;
        }
    }
    if (d == NULL) {
        if (count >= JACDAC_MAX_DEVICES) return;
        d     = &devices[count++];
        d->id = packet->device_identifier;
    }

    uint32_t words[JACDAC_MAX_SERVICES];
    int n = packet->service_size / 4;
    if (n > JACDAC_MAX_SERVICES) n = JACDAC_MAX_SERVICES;
    memcpy(words, packet->data, n * 4);

    d->flags       = (uint16_t)words[0];
    d->services[0] = JD_SERVICE_CLASS_CTRL;
    for (int i = 1; i < n; i++) d->services[i] = words[i];
    d->serviceCount = (uint8_t)n;
    d->lastSeen     = (uint32_t)system_timer_current_time();
}

void Jacdac::forgetSilent()
{
    const uint32_t now = (uint32_t)system_timer_current_time();
    int kept           = 0;
    for (int i = 0; i < count; i++) {
        if (now - devices[i].lastSeen < JACDAC_DEVICE_GONE_MS) {
            if (kept != i) devices[kept] = devices[i];
            kept++;
        }
    }
    count = kept;
}

const JacdacDevice* Jacdac::device(int i) const
{
    return (i >= 0 && i < count) ? &devices[i] : NULL;
}

const JacdacDevice* Jacdac::find(uint64_t id) const
{
    for (int i = 0; i < count; i++) {
        if (devices[i].id == id) return &devices[i];
    }
    return NULL;
}

const JacdacDevice* Jacdac::findService(uint32_t serviceClass, int nth) const
{
    for (int i = 0; i < count; i++) {
        if (devices[i].indexOf(serviceClass) > 0 && nth-- == 0) return &devices[i];
    }
    return NULL;
}

const jd_diagnostics_t& Jacdac::diagnostics()
{
    return *jd_get_diagnostics();
}

void Jacdac::onDataReady(Event)
{
    process();
}

// Every 500 ms: the announce of the board, as a client. Modules that hear none for 2 s act as
// if no brain were connected.
void Jacdac::onAnnounce(Event)
{
    // the announce itself is already queued: see queueAnnounce()
    process();
    forgetSilent();
}
