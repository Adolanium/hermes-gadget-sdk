// NV3031A 240x320 IPS panel initialization sequence for OpenGND S1 (SKU-01).
// Register table from components/opengnd_lcd_hil in OpenGND/s1-firmware (Apache-2.0,
// Copyright 2026 OpenGND Contributors), with MADCTL (0x36) changed, at commit
// a9048f3130e4983c10187c7548e28ca31036255a:
//   https://github.com/OpenGND/s1-firmware/tree/a9048f3130e4983c10187c7548e28ca31036255a
#pragma once

#include <cstddef>
#include <cstdint>

namespace hgp {

struct Nv3031aCmd {
  uint8_t cmd;
  const uint8_t* data;
  size_t len;
  uint16_t delay_ms;
};

static const uint8_t kNv3031aD_FD_0[] = {0x06, 0x08};
static const uint8_t kNv3031aD_61[] = {0x07, 0x07};
static const uint8_t kNv3031aD_73_0[] = {0x70};
static const uint8_t kNv3031aD_73_1[] = {0x00};
static const uint8_t kNv3031aD_62[] = {0x00, 0x44, 0x40};
static const uint8_t kNv3031aD_63[] = {0x41, 0x07, 0x12, 0x12};
static const uint8_t kNv3031aD_65[] = {0x09, 0x17, 0x21};
static const uint8_t kNv3031aD_66[] = {0x09, 0x17, 0x21};
static const uint8_t kNv3031aD_67[] = {0x21, 0x40};
static const uint8_t kNv3031aD_68[] = {0x90, 0x30, 0x27, 0x21};
static const uint8_t kNv3031aD_B1[] = {0x0F, 0x02, 0x01};
static const uint8_t kNv3031aD_B4[] = {0x01};
static const uint8_t kNv3031aD_B5[] = {0x02, 0x02, 0x0A, 0x14};
static const uint8_t kNv3031aD_B6[] = {0x44, 0x01, 0x9F, 0x00, 0x02};
static const uint8_t kNv3031aD_DF[] = {0x11};
static const uint8_t kNv3031aD_E0[] = {0x06, 0x05, 0x0D, 0x10, 0x10, 0x0F, 0x11, 0x16};
static const uint8_t kNv3031aD_E3[] = {0x16, 0x11, 0x0F, 0x10, 0x10, 0x0D, 0x05, 0x06};
static const uint8_t kNv3031aD_E1[] = {0x28, 0x6B};
static const uint8_t kNv3031aD_E4[] = {0x6B, 0x27};
static const uint8_t kNv3031aD_E2[] = {0x10, 0x20, 0x1F, 0x30, 0x33, 0x3A};
static const uint8_t kNv3031aD_E5[] = {0x3C, 0x33, 0x30, 0x1F, 0x21, 0x10};
static const uint8_t kNv3031aD_E6[] = {0x00, 0xFF};
static const uint8_t kNv3031aD_E7[] = {0x01, 0x04, 0x03, 0x03, 0x00, 0x12};
static const uint8_t kNv3031aD_E8[] = {0x00, 0x70, 0x00};
static const uint8_t kNv3031aD_EC[] = {0x52};
static const uint8_t kNv3031aD_F1[] = {0x01, 0x01, 0x02};
static const uint8_t kNv3031aD_F6[] = {0x01, 0x30, 0x00, 0x00};
static const uint8_t kNv3031aD_FD_1[] = {0xFA, 0xFC};
static const uint8_t kNv3031aD_3A[] = {0x55};
static const uint8_t kNv3031aD_35[] = {0x00};
static const uint8_t kNv3031aD_36[] = {0x00};

static const Nv3031aCmd kNv3031aPanelInit[] = {
    {0xFD, kNv3031aD_FD_0, sizeof(kNv3031aD_FD_0), 0},
    {0x61, kNv3031aD_61, sizeof(kNv3031aD_61), 0},
    {0x73, kNv3031aD_73_0, sizeof(kNv3031aD_73_0), 0},
    {0x73, kNv3031aD_73_1, sizeof(kNv3031aD_73_1), 0},
    {0x62, kNv3031aD_62, sizeof(kNv3031aD_62), 0},
    {0x63, kNv3031aD_63, sizeof(kNv3031aD_63), 0},
    {0x65, kNv3031aD_65, sizeof(kNv3031aD_65), 0},
    {0x66, kNv3031aD_66, sizeof(kNv3031aD_66), 0},
    {0x67, kNv3031aD_67, sizeof(kNv3031aD_67), 0},
    {0x68, kNv3031aD_68, sizeof(kNv3031aD_68), 0},
    {0xB1, kNv3031aD_B1, sizeof(kNv3031aD_B1), 0},
    {0xB4, kNv3031aD_B4, sizeof(kNv3031aD_B4), 0},
    {0xB5, kNv3031aD_B5, sizeof(kNv3031aD_B5), 0},
    {0xB6, kNv3031aD_B6, sizeof(kNv3031aD_B6), 0},
    {0xDF, kNv3031aD_DF, sizeof(kNv3031aD_DF), 0},
    {0xE0, kNv3031aD_E0, sizeof(kNv3031aD_E0), 0},
    {0xE3, kNv3031aD_E3, sizeof(kNv3031aD_E3), 0},
    {0xE1, kNv3031aD_E1, sizeof(kNv3031aD_E1), 0},
    {0xE4, kNv3031aD_E4, sizeof(kNv3031aD_E4), 0},
    {0xE2, kNv3031aD_E2, sizeof(kNv3031aD_E2), 0},
    {0xE5, kNv3031aD_E5, sizeof(kNv3031aD_E5), 0},
    {0xE6, kNv3031aD_E6, sizeof(kNv3031aD_E6), 0},
    {0xE7, kNv3031aD_E7, sizeof(kNv3031aD_E7), 0},
    {0xE8, kNv3031aD_E8, sizeof(kNv3031aD_E8), 0},
    {0xEC, kNv3031aD_EC, sizeof(kNv3031aD_EC), 0},
    {0xF1, kNv3031aD_F1, sizeof(kNv3031aD_F1), 0},
    {0xF6, kNv3031aD_F6, sizeof(kNv3031aD_F6), 0},
    {0xFD, kNv3031aD_FD_1, sizeof(kNv3031aD_FD_1), 0},
    {0x3A, kNv3031aD_3A, sizeof(kNv3031aD_3A), 0},
    {0x35, kNv3031aD_35, sizeof(kNv3031aD_35), 0},
    {0x36, kNv3031aD_36, sizeof(kNv3031aD_36), 120},
    {0x11, nullptr, 0, 120},
    {0x29, nullptr, 0, 0},
};

}  // namespace hgp
