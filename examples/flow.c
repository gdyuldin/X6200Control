/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2022 Belousov Oleg a.k.a. R1CBU
 *  Copyright (c) 2022 Rui Oliveira a.k.a. CT7ALW
 */

#include <unistd.h>
#include <stdio.h>

#include <aether_radio/x6200_control/control.h>
#include <aether_radio/x6200_control/low/flow.h>
#include <aether_radio/x6200_control/low/gpio.h>

static          x6200_flow_t pack;

int main() {
    if (!x6200_flow_init())
        return 1;

    while (true) {
        if (x6200_flow_read(&pack))
        {
            for (size_t i = 0; i < 512; i+=8)
            {
                switch (pack.samples[i])
                {
                case 0 ... 10:
                    printf(".");
                    break;

                default:
                    printf("#");
                    break;
                }
            }
            printf("\n");

        }
    }
}
