// SPDX-License-Identifier: BSD-2-Clause-Patent
// sm8750-erhai.dts and drivers/input/touchscreen/nt36536 at linux-sm8750
// 658c139dd9f3f51acd019545febb65f7a7956be2. GPIO SPI uses the SE4 pins in mode 0.
#pragma once
#include <stdint.h>
#include "TouchBoard.h"
namespace erhai {
constexpr uint32_t tlmm = erhaitouchboard::tlmm, stride = 0x1000;
constexpr unsigned miso = erhaitouchboard::miso, mosi = erhaitouchboard::mosi,
                   clk = erhaitouchboard::clk, cs = erhaitouchboard::cs, irq = erhaitouchboard::irq;
constexpr unsigned panelReset = 98, spiMaxHz = erhaitouchboard::spi_max_hz;
constexpr int width = erhaitouchboard::panel_height, height = erhaitouchboard::panel_width;
constexpr char firmwarePath[] = "/Library/Firmware/novatek/nt36536-xn242.bin";
constexpr unsigned imageSize = 258048;
constexpr uint8_t digest[] = {
    0x3e,0x35,0x96,0x89,0x59,0x75,0xb2,0x84,0x59,0xb1,0x93,0x7e,0xa3,0x5c,0x81,0x9b,
    0x96,0x38,0x6b,0x82,0xcb,0xdc,0xc9,0xc6,0x15,0x92,0xaf,0x84,0x88,0xdb,0x70,0x2b
};
}
