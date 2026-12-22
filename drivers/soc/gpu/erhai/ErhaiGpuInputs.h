// SPDX-License-Identifier: BSD-2-Clause-Patent
// Origin: https://github.com/lenzhang/UniXNU-xiaomipad8pro 2438556c77c90c22c7b76e57eb8b40c44b35f1af (table generator)
// OnePlus Pad 2 Pro GPU. Android C.34 DT and Linux erhai-v0.12.2.
// Interrupts are GIC INTIDs (SPI + 32). Level tables are ascending (GMU level = index + 1, level 0 is off);
// SM8750_GPU_BIN_INITIAL is qcom,initial-pwrlevel, the DT index (0 = fastest), as KGSL reads it.
#pragma once
#define SM8750_GPU_INPUTS_DIGEST "3af4f34279596f3d59772f9b7869bcbfe4f14674817bb355f80c2cfc0b3cadbf"
#define SM8750_GPU_RUNTIME_DT_DIGEST "70c988517d419f478e628d55826e1239e99a9ee7ce346db2c0785203c51a8186"
#define SM8750_GPU_WINDOW_GPU {0x3d00000ULL, 0x40000ULL}  // live DT kgsl_3d0_reg_memory (the boot DT has 0x3d00000+0x6d000)
#define SM8750_GPU_WINDOW_RSCC {0x3d50000ULL, 0x10000ULL}  // live DT gpu reg rscc
#define SM8750_GPU_WINDOW_CX_DBGC {0x3d61000ULL, 0x3000ULL}  // live DT gpu reg cx_dbgc
#define SM8750_GPU_WINDOW_CX_MISC {0x3d9e000ULL, 0x2000ULL}  // boot DT gpu reg cx_mem (KGSL cx_misc)
#define SM8750_GPU_WINDOW_GMU {0x3d37000ULL, 0x68000ULL}  // live DT gmu reg gmu (KGSL base; the boot DT's 0x3d6c000+0x32000 is inside)
#define SM8750_GPU_WINDOW_GMU_AO {0x3d40000ULL, 0x10000ULL}  // live DT gmu reg gmu_ao_blk_dec0
#define SM8750_GPU_WINDOW_GPUCC {0x3d90000ULL, 0x9800ULL}  // boot DT gpucc reg
#define SM8750_GPU_WINDOW_GCC {0x100000ULL, 0x1f4200ULL}  // boot DT gcc reg
#define SM8750_GPU_WINDOW_SMMU {0x3da0000ULL, 0x40000ULL}  // boot DT adreno smmu reg
#define SM8750_GPU_WINDOW_CMD_DB {0x81c60000ULL, 0x20000ULL}  // boot DT /reserved-memory/aop-cmd-db@81c60000 reg, no-map
#define SM8750_GPU_WINDOW_SMEM {0x81d00000ULL, 0x200000ULL}  // boot DT /reserved-memory/smem@81d00000 reg, no-map
#define SM8750_GPU_WINDOW_ZAP {0x9b09a000ULL, 0x2000ULL}  // boot DT gpu zap-shader memory-region /reserved-memory/gpu-micro-code@9b09a000, no-map
#define SM8750_GPU_WINDOW_QFPROM {0x221c8000ULL, 0x1000ULL}  // boot DT qfprom reg
#define SM8750_GPU_WINDOW_LLCC_COUNT 6u
#define SM8750_GPU_WINDOW_LLCC {{0x24800000ULL, 0x200000ULL}, {0x25800000ULL, 0x200000ULL}, {0x24c00000ULL, 0x200000ULL}, {0x25c00000ULL, 0x200000ULL}, {0x26800000ULL, 0x200000ULL}, {0x26c00000ULL, 0x200000ULL}}  // boot DT llcc reg llcc0_base, llcc1_base, llcc2_base, llcc3_base, llcc_broadcast_base, llcc_broadcast_and_base
#define SM8750_GPU_CHIP_ID 0x44050001u  // boot DT gpu compatible "qcom,adreno-44050001"
#define SM8750_GPU_IRQ_GPU 332u  // boot DT gpu interrupt (INTID)
#define SM8750_GPU_IRQ_CX_HOST 112u  // live DT gpu interrupt cx_host_irq (INTID)
#define SM8750_GPU_IRQ_HFI 336u  // boot DT gmu interrupt hfi (INTID)
#define SM8750_GPU_IRQ_GMU 337u  // boot DT gmu interrupt gmu (INTID)
#define SM8750_GPU_IRQ_SMMU_GLOBAL 706u  // boot DT adreno smmu global interrupt (INTID)
#define SM8750_GPU_IRQ_SMMU_CB_COUNT 4u
#define SM8750_GPU_IRQ_SMMU_CB {710u, 711u, 712u, 713u}  // boot DT adreno smmu context banks 0..3 (INTID)
#define SM8750_GPU_SID_GPU 0u  // boot DT gpu iommus 0
#define SM8750_GPU_SID_LPAC 1u  // boot DT gpu iommus 1
#define SM8750_GPU_SID_GMU 5u  // boot DT gmu iommus
#define SM8750_GPU_QFPROM_SPEEDBIN_OFFSET 0x138u  // boot DT qfprom gpu-speed-bin reg
#define SM8750_GPU_SPEEDBIN_BITS 9u  // boot DT qfprom gpu-speed-bin bits
#define SM8750_GPU_SOC_ID 639u  // boot DT qcom,msm-id 0x100027f (C.34 selected base); OPD2413 C.28 live DT also lists 618
#define SM8750_GPU_SOC_IDS {618u, 639u}  // live DT qcom,msm-id SoCs
#define SM8750_GPU_SOC_IDS_TEXT "618/639"
#define SM8750_GPU_ZAP_FIRMWARE "qcom/sm8750/erhai/gen80000_zap.mbn"  // boot DT zap-shader firmware-name
#define SM8750_GPU_WINDOW_RSC_DRV2 {0x16520000ULL, 0x10000ULL}  // live DT apps_rsc reg drv-2
#define SM8750_GPU_WINDOW_AOSS_MSGRAM {0xc300000ULL, 0x400ULL}  // live DT aoss_qmp reg (message RAM)
#define SM8750_GPU_WINDOW_IPCC {0x406000ULL, 0x1000ULL}  // live DT ipcc_mproc reg
#define SM8750_GPU_WINDOW_TSENS_TM {0xc22a000ULL, 0x1ffULL}  // live DT tsens2@c22a000 TM region (sensors of gpuss-0..7)
#define SM8750_GPU_IRQ_SCM_WAITQ 0u  // SCM reports the wait-queue interrupt; no DT fallback
#define SM8750_GPU_SMMU_ACTLR_DT 0x32bu  // live DT kgsl-smmu qcom,actlr value (KGSL); KGSL setting
#define SM8750_GPU_UBWC_MODE 5u  // live DT qcom,ubwc-mode
#define SM8750_GPU_MIN_ACCESS_LENGTH 32u  // live DT qcom,min-access-length
#define SM8750_GPU_DDR_KBPS_COUNT 12u
#define SM8750_GPU_DDR_KBPS {0u, 781250u, 2136718u, 5285156u, 6074218u, 6671875u, 8171875u, 10687500u, 12449218u, 14398437u, 16500000u, 18597656u}  // live DT qcom,bus-table-ddr
#define SM8750_GPU_CNOC_LEVELS_COUNT 2u
#define SM8750_GPU_CNOC_LEVELS {0u, 100u}  // live DT qcom,bus-table-cnoc
#define SM8750_GPU_GMU_KHZ_COUNT 2u
#define SM8750_GPU_GMU_KHZ {500000u, 650000u}  // live DT qcom,gmu-freq-table (Hz / 1000) = the boot DT GMU OPPs
#define SM8750_GPU_GMU_VLVL_COUNT 2u
#define SM8750_GPU_GMU_VLVL {0x40u, 0x80u}  // live DT qcom,gmu-freq-table levels = the boot DT GMU opp-level
#define SM8750_GPU_BIN_COUNT 6u  // live DT qcom,gpu-pwrlevel-bins, DT order (bin 0 = the boot DT OPPs)
#define SM8750_GPU_BIN0_COUNT 11u  // qcom,gpu-pwrlevels-0
#define SM8750_GPU_BIN0_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 11u, 11u, 11u, 0u, 0x882a5ffdu}}
#define SM8750_GPU_BIN1_COUNT 14u  // qcom,gpu-pwrlevels-1
#define SM8750_GPU_BIN1_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {967000u, 0x140u, 11u, 11u, 11u, 0u, 0x882a5ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}}
#define SM8750_GPU_BIN2_COUNT 14u  // qcom,gpu-pwrlevels-2
#define SM8750_GPU_BIN2_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {967000u, 0x140u, 11u, 11u, 11u, 0u, 0x882a5ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}, {1100000u, 0x1c0u, 11u, 11u, 11u, 0u, 0x88295ffdu}}
#define SM8750_GPU_BIN3_COUNT 14u  // qcom,gpu-pwrlevels-3
#define SM8750_GPU_BIN3_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {967000u, 0x140u, 11u, 11u, 11u, 0u, 0x882a5ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}, {1100000u, 0x1c0u, 11u, 11u, 11u, 0u, 0x88295ffdu}}
#define SM8750_GPU_BIN4_COUNT 14u  // qcom,gpu-pwrlevels-4
#define SM8750_GPU_BIN4_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {967000u, 0x140u, 11u, 11u, 11u, 0u, 0x882a5ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}, {1150000u, 0x1c0u, 11u, 11u, 11u, 0u, 0x88295ffdu}}
#define SM8750_GPU_BIN5_COUNT 15u  // qcom,gpu-pwrlevels-5
#define SM8750_GPU_BIN5_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {967000u, 0x140u, 10u, 10u, 11u, 0u, 0x882a5ffdu}, {1050000u, 0x1a0u, 11u, 11u, 11u, 0u, 0xa8295ffdu}, {1100000u, 0x1c0u, 11u, 11u, 11u, 0u, 0x88295ffdu}, {1200000u, 0x1c4u, 11u, 11u, 11u, 0u, 0x88295ffdu}}
#define SM8750_GPU_BIN_SPEED {0xbeu, 0xddu, 0xe8u, 0x0u, 0xf2u, 0x0u}  // qcom,speed-bin (0: SKU bin)
#define SM8750_GPU_BIN_SKU_COUNT {0u, 0u, 0u, 2u, 0u, 2u}  // qcom,sku-codes count
#define SM8750_GPU_BIN_SKU {{0u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u}, {0u, 0u, 0u, 0u}, {1u, 2u, 0u, 0u}, {0u, 0u, 0u, 0u}, {3u, 0u, 0u, 0u}}  // qcom,sku-codes
#define SM8750_GPU_BIN_INITIAL {9u, 11u, 12u, 12u, 12u, 13u}  // qcom,initial-pwrlevel
#define SM8750_GPU_COMMON_LEVEL_COUNT 11u  // the <= 900 MHz levels every bin shares
#define SM8750_GPU_COMMON_LEVELS {{160000u, 0x32u, 2u, 2u, 2u, 0u, 0x00000000u}, {222000u, 0x34u, 2u, 2u, 2u, 0u, 0x00000000u}, {342000u, 0x38u, 2u, 3u, 3u, 0u, 0x00000000u}, {389000u, 0x3cu, 2u, 4u, 6u, 0u, 0xc8285ffdu}, {443000u, 0x40u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {525000u, 0x50u, 2u, 4u, 6u, 0u, 0xc02e5ffdu}, {607000u, 0x80u, 4u, 6u, 8u, 0u, 0xa82e5ffdu}, {660000u, 0x90u, 4u, 6u, 8u, 0u, 0x882c5ffdu}, {734000u, 0xc0u, 6u, 8u, 10u, 0u, 0xa82a5ffdu}, {832000u, 0xe0u, 7u, 10u, 10u, 0u, 0x882a5ffdu}, {900000u, 0x100u, 7u, 10u, 10u, 0u, 0x882a5ffdu}}
