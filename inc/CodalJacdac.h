// Jacdac for CODAL: the physical layer of the micro:bit (pxt-jacdac) and a small client on top.
#pragma once

#include "CodalComponent.h"
#include "DMASingleWireSerial.h"
#include "Event.h"
#include "jdlow.h"

// Events of DEVICE_ID_JACDAC.
#define JACDAC_EVT_DATA_READY     1    // a frame waits in the receive queue
#define JACDAC_EVT_QUEUE_ANNOUNCE 100  // every 500 ms: time to announce
#define JACDAC_EVT_TX_EMPTY       101  // the send queue is empty

#ifndef JACDAC_MAX_DEVICES
#define JACDAC_MAX_DEVICES 16
#endif

#ifndef JACDAC_MAX_SERVICES
#define JACDAC_MAX_SERVICES 8
#endif

// Frames kept in each queue; one more is dropped.
#ifndef JACDAC_QUEUE_LENGTH
#define JACDAC_QUEUE_LENGTH 10
#endif

// A device that stays silent that long (ms) left the bus.
#define JACDAC_DEVICE_GONE_MS 2000

// Flags of the announce of the board (second byte): it is a client, it hears broadcasts and it
// understands frames of several packets. The flag of the acks is not set: the board sends none.
#define JACDAC_ANNOUNCE_CLIENT_FLAGS 0x0E
// "This packet is a command", in the high bits of a service command.
#define JACDAC_CMD_EVENT_MASK 0x8000

namespace codal {

/**
 * Gives the serial port to the physical layer. Called by Jacdac::start().
 */
void jd_hw_set_serial(DMASingleWireSerial* serial);

/**
 * A device seen in the announces of the bus.
 */
struct JacdacDevice {
    uint64_t id;
    uint32_t services[JACDAC_MAX_SERVICES];  // services[0] is the control service (class 0)
    uint8_t serviceCount;
    uint16_t flags;     // first word of its announce: restart counter and flags
    uint32_t lastSeen;  // system time (ms) of its last announce

    /** @return the index of the first service of that class, or -1. */
    int indexOf(uint32_t serviceClass) const;
};

/** Called for every packet received, from a fiber. */
typedef void (*JacdacPacketHandler)(jd_packet_t* packet, void* context);

/**
 * The Jacdac bus of the board, seen as a client (a "brain"): it announces itself, keeps the
 * list of the devices, and sends and receives packets.
 *
 * The physical layer is the one of the micro:bit: jdlow.c of pxt-jacdac. Frames arrive and
 * leave in interrupts; packets are handled in a fiber, when the program sleeps or waits.
 */
class Jacdac : public CodalComponent {
  public:
    /**
     * @param serial the single wire serial port of the Jacdac connector
     * @param deviceId the 64 bit identifier of the board on the bus
     * @param id the id of the component
     */
    Jacdac(DMASingleWireSerial& serial, uint64_t deviceId, uint16_t id = DEVICE_ID_JACDAC);

    /** Starts the bus: the board announces itself every 500 ms from now on. */
    void start();

    bool isRunning();

    uint64_t deviceId() const { return selfId; }

    /**
     * Queues one packet.
     *
     * @param device the identifier in the frame: the target of a command, or the board itself
     * @param flags JD_FRAME_FLAG_COMMAND, JD_FRAME_FLAG_ACK_REQUESTED...
     * @return DEVICE_OK, DEVICE_INVALID_PARAMETER (payload too long) or DEVICE_NO_RESOURCES
     *         (queue full)
     */
    int sendPacket(uint64_t device, uint8_t flags, uint8_t serviceIndex, uint16_t command, const void* payload = NULL,
                   uint8_t size = 0);

    /** Queues a command for a service of a device. */
    int sendCommand(const JacdacDevice& device, uint8_t serviceIndex, uint16_t command, const void* payload = NULL,
                    uint8_t size = 0);

    /** Asks for a register; the answer comes as a packet with the command JD_CMD_GET_REG | reg. */
    int requestRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg);

    /** Writes a register. */
    int setRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg, const void* payload, uint8_t size);

    /**
     * Reads a register and waits for the answer (in a fiber only).
     *
     * @param out receives the value
     * @param capacity size of `out`
     * @param timeoutMs time given to each of the three tries
     * @return the number of bytes copied, or DEVICE_NO_DATA without an answer
     */
    int readRegister(const JacdacDevice& device, uint8_t serviceIndex, uint16_t reg, void* out, uint8_t capacity,
                     uint32_t timeoutMs = 50);

    /**
     * The function called for every packet received. It must not wait for an answer
     * (readRegister(), setRegister() with a check): the packets are handled one at a time.
     */
    void onPacket(JacdacPacketHandler handler, void* context = NULL);

    /**
     * Handles the frames received since the last call. Runs by itself when the program sleeps;
     * a loop that never sleeps calls it.
     */
    void process();

    /** The devices on the bus, the board excepted. */
    int deviceCount() const { return count; }
    const JacdacDevice* device(int i) const;
    const JacdacDevice* find(uint64_t id) const;
    /** @return the nth device (from 0) that has a service of that class, or NULL. */
    const JacdacDevice* findService(uint32_t serviceClass, int nth = 0) const;

    /** Counters of the physical layer: errors, packets received and dropped. */
    const jd_diagnostics_t& diagnostics();

    /** Announces queued since start(): one every 500 ms when the bus runs. */
    uint32_t announceCount() const { return announces; }

    /** Packets that could not be queued (queue full or no memory). */
    uint32_t sendFailureCount() const { return sendFailures; }

    /** Queues the announce of the board. Called by the bus every 500 ms, from its interrupt. */
    void queueAnnounce();

    /** The Jacdac object of the program: the bus is a single line. */
    static Jacdac* instance;

  private:
    void onDataReady(Event);
    void onAnnounce(Event);
    int queueFrame(jd_frame_t& frame, uint64_t device, uint8_t flags, uint8_t serviceIndex, uint16_t command,
                   const void* payload, uint8_t size);
    void handlePacket(jd_packet_t* packet);
    void handleAnnounce(jd_packet_t* packet);
    void forgetSilent();

    DMASingleWireSerial& serial;
    uint64_t selfId;
    uint8_t restarts;
    volatile uint32_t announces    = 0;
    volatile uint32_t sendFailures = 0;
    bool started;
    bool processing;

    JacdacDevice devices[JACDAC_MAX_DEVICES];
    int count;

    JacdacPacketHandler handler;
    void* handlerContext;

    // the answer readRegister() waits for
    volatile bool wanted;
    volatile bool answered;
    uint64_t wantedDevice;
    uint8_t wantedIndex;
    uint16_t wantedCommand;
    uint8_t answer[JD_SERIAL_PAYLOAD_SIZE];
    uint8_t answerSize;
};

}  // namespace codal
