/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2025 Georgy Dyuldin aka R2RFE
 */

#pragma once

#include "aether_radio/x6200_control/api.h"

#include <stddef.h>
#include <stdint.h>

AETHER_X6200CTRL_NO_EXPORT uint16_t crc16(const void *buf, size_t len);
