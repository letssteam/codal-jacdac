// The Jacdac frames shown to a web page, which reads the RAM of the board through the debug probe
// while the program runs. Same buffer and same address as in the MicroPython firmware and the
// Arduino library of the STeaMi. Contract: docs/superpowers/specs/2026-12-28-jacdac-usb-bridge-design.md
// of https://github.com/steamicc/micropython-steami-lib
//
// Only on the STM32WB55, and left out with the configuration flag JACDAC_USB_BRIDGE set to 0.
#pragma once

#include "jdlow.h"

#ifndef JACDAC_USB_BRIDGE
#ifdef STM32WB55xx
#define JACDAC_USB_BRIDGE 1
#else
#define JACDAC_USB_BRIDGE 0
#endif
#endif

namespace codal {

#if JACDAC_USB_BRIDGE

/** Prepares the buffer and leaves its address where the page looks for it. */
void jacdacBridgeStart();

/** Shows a frame to the page. Dropped when no page reads, or when ten frames already wait. */
void jacdacBridgeLog(const jd_frame_t* frame);

#else

inline void jacdacBridgeStart() {}
inline void jacdacBridgeLog(const jd_frame_t*) {}

#endif

}  // namespace codal
