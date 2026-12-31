/* SPDX-License-Identifier: BSD-2-Clause-Patent */
/* SM8750 DSP reserved memory and stage-1 IOVA contract.
 *
 * Historically, before stage-1 Apps SMMU translation was wired up for DSP streams, Sm8750Sensors
 * and ErhaiAudio carved out slices of cdsp@9d200000 (25 MiB) below 4 GiB because XNU's DRAM
 * lies above 4 GiB (0x880000000 and up) and the DSP takes 32-bit DMA addresses.
 *
 * Both drivers now allocate normal XNU memory and map it through their own Apps SMMU stage-1
 * context bank:
 *   - ErhaiAudio (drivers/soc/audio/PcmDma.cpp): normal XNU memory at IOVA 0x40000000;
 *   - Sm8750Sensors (drivers/soc/sensors/Sm8750Sensors/Sm8750Sensors.cpp): normal XNU memory
 *     mapped coherently for compute-cb@3 (dma-coherent in sm8750.dtsi) at IOVA 0x40000000.
 *
 * Consequently, the entire cdsp@9d200000 carveout (25 MiB) is now exclusively reserved for the
 * compute DSP PIL image (remoteproc@32300000) and must never be allocated or reused by other
 * DSP clients. */
#ifndef SM8750_DSP_MEMORY_H
#define SM8750_DSP_MEMORY_H

#define SM8750_CDSP_CARVEOUT_BASE 0x9d200000ull   /* live DT reserved-memory cdsp@9d200000 */
#define SM8750_CDSP_CARVEOUT_BYTES 0x1900000ull   /* 25 MiB, exclusive to CDSP PIL */

#define SM8750_DSP_MEMORY_BASE SM8750_CDSP_CARVEOUT_BASE
#define SM8750_DSP_MEMORY_BYTES SM8750_CDSP_CARVEOUT_BYTES

/* 32-bit stage-1 IOVA window used by Sm8750Sensors for its FastRPC arena (SSR_ARENA_BYTES). */
#define SM8750_SENSORS_ARENA_IOVA 0x40000000ull
#define SM8750_SENSORS_ARENA_BYTES 0x800000ull

#endif
