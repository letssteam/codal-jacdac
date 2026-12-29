# codal-jacdac

[Jacdac](https://microsoft.github.io/jacdac-docs/) for CODAL targets, with the physical layer
of the micro:bit: the board joins the bus as a client (a "brain"), lists the modules and talks
to their services.

## Content

- [`jacdac/`](jacdac/): `jdlow.c`, `jdutil.c`, `jdlow.h` and `jdprotocol.h`, taken unchanged
  from [pxt-jacdac](https://github.com/microsoft/pxt-jacdac) (commit `16120bb`), the Jacdac
  extension of MakeCode. They hold the frame timings, the checksum and the collision handling.
- [`source/jd_hw.cpp`](source/jd_hw.cpp): the line (start pulse, DMA transfers, break) over
  any CODAL `DMASingleWireSerial`. Ported from `hw.cpp` of pxt-jacdac, without the MakeCode
  runtime.
- [`source/CodalJacdac.cpp`](source/CodalJacdac.cpp): the frame queues (from `app.cpp` of
  pxt-jacdac) and the class `codal::Jacdac`.
- [`source/JacdacBridge.cpp`](source/JacdacBridge.cpp): the frames shown to a web page.

## Use

```cpp
#include "CodalJacdac.h"

codal::STM32SingleWireSerial line(steami.io.jacdacTx);
line.setBreakAfterDMA(true);           // the modules want the end pulse right after the last byte
codal::Jacdac jacdac(line, deviceId);  // deviceId: 64 bits, unique to the board

jacdac.start();  // from now on the board announces itself every 500 ms

while (true) {
    steami.sleep(1000);  // packets are handled while the program sleeps
    for (int i = 0; i < jacdac.deviceCount(); i++) {
        const codal::JacdacDevice* device = jacdac.device(i);
        // device->id, device->services[1 .. serviceCount - 1]
    }
}
```

- `onPacket(handler)`: a function called for every packet received (events, reports).
- `sendCommand()`, `setRegister()`, `requestRegister()`: packets for a service of a device.
- `readRegister()`: asks for a register and waits for the answer.
- `findService(serviceClass)`: the first device with a service of that class.
- `diagnostics()`: the counters of the physical layer.

A complete program: `samples/communication/jacdac-modules` in
[codal-steami-samples](https://github.com/steamicc/codal-steami-samples).

## Frames shown to a web page

On the STM32WB55, once `start()` has run, the
[Jacdac dashboard](https://wiki.steami.cc/docs/software/preparer/tableau-de-bord-jacdac) of the
STeaMi wiki shows the modules plugged on the board and the values that the program reads or writes.
Nothing to add to the program. The page reads the frames in the RAM of the board through the debug
probe, and sends nothing to the modules.

The buffer takes 3 KB of SRAM2A (section `MB_MEM1`, beside the tables of the radio) and none of the
RAM of the program. The page raises the interrupt of the segment LCD: the library defines
`LCD_IRQHandler()`. The configuration flag `JACDAC_USB_BRIDGE` set to `0` leaves all this out.

## Requirements on the target

- A `DMASingleWireSerial` at 1 Mbaud that reports `SWS_EVT_DATA_SENT` after the last stop bit
  and `SWS_EVT_DATA_RECEIVED` on a break (`STM32SingleWireSerial` on STM32WB,
  `ZSingleWireSerial` elsewhere).
- A pin with `eventOn(DEVICE_PIN_INTERRUPT_ON_EDGE)`, `setIRQ()` and an atomic
  `getAndSetDigitalValue()`.
- `target_wait_us()` accurate to a couple of microseconds, and a system timer with events in
  microseconds.

The library builds its files with `-O2` whatever the flags of the target: at `-O0` the
checksum of a long frame would take longer than the gap between two frames.

## License

[GPL-3.0-or-later](LICENSE), with an [additional permission](LICENSE-EXCEPTION.md) to link with the
software of STMicroelectronics under SLA0044 (Bluetooth and USB). The files that come from
pxt-jacdac stay under the MIT license, Copyright (c) Microsoft Corporation: its notice is in
[LICENSES/MIT.txt](LICENSES/MIT.txt).
