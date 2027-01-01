/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#ifndef SM8750_DSP_MEMORY_H
#define SM8750_DSP_MEMORY_H

/* Device addresses only. The sensor window uses WifiSmmuWindow.h's first-GiB
 * layout. PCM has a separate domain (audio/Hardware.h). Neither owns low DRAM. */
#define SM8750_DSP_SENSOR_IOVA 0x20000000u

#endif
