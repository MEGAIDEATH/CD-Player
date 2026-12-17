/*
 * UHD Player - libaacs MMC backend for the PS5.
 * SPDX-License-Identifier: LGPL-2.1-or-later
 *
 * Commands go to the external USB drive the app has open, through the app's
 * CAM pass-through layer (src/disc/drive_hooks.cpp). The path is ignored:
 * there is only one drive, and libbluray opens discs through its own
 * filesystem callbacks rather than a mount point.
 */

#if HAVE_CONFIG_H
#include "config.h"
#endif

#include "mmc_device.h"
#include "util/logging.h"
#include "util/macro.h"

#include <stdlib.h>

/* Provided by the application. Return 0 on success. */
extern void *uhd_mmc_open(void);
extern int uhd_mmc_command(void *drive, const uint8_t *cdb, uint8_t *buf, size_t tx, size_t rx);
extern void uhd_mmc_close(void *drive);

struct mmcdev {
    void *drive;
};

MMCDEV *device_open(const char *path)
{
    (void)path;
    void *drive = uhd_mmc_open();
    if (!drive) {
        BD_DEBUG(DBG_MMC | DBG_CRIT, "No optical drive is open\n");
        return NULL;
    }
    MMCDEV *dev = calloc(1, sizeof(*dev));
    if (!dev) {
        uhd_mmc_close(drive);
        return NULL;
    }
    dev->drive = drive;
    return dev;
}

void device_close(MMCDEV **pp)
{
    if (pp && *pp) {
        uhd_mmc_close((*pp)->drive);
        X_FREE(*pp);
    }
}

int device_send_cmd(MMCDEV *dev, const uint8_t *cmd, uint8_t *buf, size_t tx, size_t rx)
{
    /* libaacs expects 1 on success, 0 on failure. */
    return dev && uhd_mmc_command(dev->drive, cmd, buf, tx, rx) == 0;
}
