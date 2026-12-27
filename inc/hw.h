// Settings of the Jacdac physical layer (jacdac/jdlow.c) for a plain CODAL target.
// Adapted from hw.h of pxt-jacdac (MIT, Copyright (c) Microsoft Corporation).
#ifndef __JD_HW_H
#define __JD_HW_H

#include "CodalDmesg.h"

// Time (µs) between the moment a timer is asked for and the moment its function runs, taken
// off every delay. A target sets its own measure with the configuration flag JD_TIM_OVERHEAD.
#ifndef JD_TIM_OVERHEAD
#define JD_TIM_OVERHEAD 12
#endif

// The functions that run in interrupts. Left empty: the whole library is built with -O2.
#ifndef REAL_TIME_FUNC
#define REAL_TIME_FUNC /* */
#endif

#endif
