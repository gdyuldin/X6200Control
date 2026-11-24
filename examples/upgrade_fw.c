/*
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *
 *  Aether Xiegu X6200 Control
 *
 *  Copyright (c) 2025 Georgy Dyuldin aka R2RFE
 */

#include <unistd.h>
#include <stdio.h>

#include <aether_radio/x6200_control/control.h>
#include <aether_radio/x6200_control/low/flow.h>

static void notify_cb(x6200_fw_upgrade_msg_t msg)
{
    if (msg.code >= X6200_FW_UPGRADE_ERR_FILE) {
        printf("Error during upgrade: %d\n", msg.code);
    } else if (msg.code == X6200_FW_UPGRADE_SENDING) {
        printf("Sending data: %d%%\n", msg.progress);
    } else {
        printf("FW upgrade stage: %d\n", msg.code);
    }
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        printf("firmware update path required\n");
        return 1;
    }

    const char *path = argv[1];
    if (access(path, F_OK) != 0) {
        printf("File %s doesn't exist\n", path);
        return 1;
    }

    if (x6200_control_init())
        printf("Version before: %s\n", x6200_control_get_fw_version());

    /* Opens the UART (/dev/ttyS1). The updater takes it over during the run. */
    if (!x6200_flow_init())
        return 1;

    if (!x6200_base_firmware_upgrade(path, notify_cb)) {
        printf("Can't start firmware upgrade\n");
        return 1;
    }

    x6200_fw_upgrade_wait();

    x6200_control_init();
    printf("Version after: %s\n", x6200_control_get_fw_version());
    return 0;
}
