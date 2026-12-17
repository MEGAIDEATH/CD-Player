/*
 * UHD Player - libdvdcss CSS commands for the PS5.
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * Each function builds the same MMC command block as libdvdcss's raw-SCSI
 * (Solaris uscsi) backend and sends it to the external USB drive through the
 * application's CAM pass-through layer. The file descriptor argument is
 * unused: the app opens the disc through dvdcss_open_stream() and there is
 * only one drive.
 */

#include "config.h"

#include <stdint.h>
#include <string.h>

#include "dvdcss/dvdcss.h"
#include "common.h"
#include "css.h"
#include "ioctl.h"

#define DVD_CHALLENGE_SIZE 10

/* Provided by the application. Return 0 on success. */
extern void *uhd_mmc_open(void);
extern int uhd_mmc_command(void *drive, const uint8_t *cdb, uint8_t *buf, size_t tx, size_t rx);
extern void uhd_mmc_close(void *drive);

enum {
    STRUCT_COPYRIGHT = 0x01,
    STRUCT_DISCKEY = 0x02,
    REPORT_AGID = 0x00,
    REPORT_CHALLENGE = 0x01,
    REPORT_KEY1 = 0x02,
    REPORT_TITLE_KEY = 0x04,
    REPORT_ASF = 0x05,
    REPORT_RPC = 0x08,
    SEND_CHALLENGE = 0x01,
    SEND_KEY2 = 0x03,
    INVALIDATE_AGID = 0x3f,
};

/* Sends a 12-byte command with allocation/parameter length in bytes 8-9. */
static int send(uint8_t opcode, uint8_t *cdb, uint8_t *buf, size_t len, int write)
{
    cdb[0] = opcode;
    cdb[8] = (len >> 8) & 0xff;
    cdb[9] = len & 0xff;
    void *drive = uhd_mmc_open();
    if (!drive)
        return -1;
    const int ret = uhd_mmc_command(drive, cdb, buf, write ? len : 0, write ? 0 : len);
    uhd_mmc_close(drive);
    return ret == 0 ? 0 : -1;
}

int ioctl_ReadCopyright(int i_fd, int i_layer, int *pi_copyright)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[8] = {0};
    cdb[6] = i_layer;
    cdb[7] = STRUCT_COPYRIGHT;
    const int ret = send(GPCMD_READ_DVD_STRUCTURE, cdb, buf, sizeof(buf), 0);
    *pi_copyright = buf[4];
    return ret;
}

int ioctl_ReadDiscKey(int i_fd, const int *pi_agid, uint8_t *p_key)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[DVD_DISCKEY_SIZE + 4];
    memset(buf, 0, sizeof(buf));
    cdb[7] = STRUCT_DISCKEY;
    cdb[10] = *pi_agid << 6;
    if (send(GPCMD_READ_DVD_STRUCTURE, cdb, buf, sizeof(buf), 0) < 0)
        return -1;
    memcpy(p_key, buf + 4, DVD_DISCKEY_SIZE);
    return 0;
}

int ioctl_ReadTitleKey(int i_fd, const int *pi_agid, int i_pos, uint8_t *p_key)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[12] = {0};
    cdb[2] = (i_pos >> 24) & 0xff;
    cdb[3] = (i_pos >> 16) & 0xff;
    cdb[4] = (i_pos >> 8) & 0xff;
    cdb[5] = i_pos & 0xff;
    cdb[10] = REPORT_TITLE_KEY | (*pi_agid << 6);
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    memcpy(p_key, buf + 5, DVD_KEY_SIZE);
    return ret;
}

int ioctl_ReportAgid(int i_fd, int *pi_agid)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[8] = {0};
    cdb[10] = REPORT_AGID | (*pi_agid << 6);
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    *pi_agid = buf[7] >> 6;
    return ret;
}

int ioctl_ReportChallenge(int i_fd, const int *pi_agid, uint8_t *p_challenge)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[16] = {0};
    cdb[10] = REPORT_CHALLENGE | (*pi_agid << 6);
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    memcpy(p_challenge, buf + 4, DVD_CHALLENGE_SIZE);
    return ret;
}

int ioctl_ReportASF(int i_fd, int *pi_asf)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[8] = {0};
    cdb[10] = REPORT_ASF;
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    *pi_asf = buf[7] & 1;
    return ret;
}

int ioctl_ReportKey1(int i_fd, const int *pi_agid, uint8_t *p_key)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[12] = {0};
    cdb[10] = REPORT_KEY1 | (*pi_agid << 6);
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    memcpy(p_key, buf + 4, DVD_KEY_SIZE);
    return ret;
}

int ioctl_InvalidateAgid(int i_fd, int *pi_agid)
{
    (void)i_fd;
    uint8_t cdb[12] = {0};
    cdb[10] = INVALIDATE_AGID | (*pi_agid << 6);
    return send(GPCMD_REPORT_KEY, cdb, NULL, 0, 0);
}

int ioctl_SendChallenge(int i_fd, const int *pi_agid, const uint8_t *p_challenge)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[16] = {0};
    cdb[10] = SEND_CHALLENGE | (*pi_agid << 6);
    buf[1] = 0xe;
    memcpy(buf + 4, p_challenge, DVD_CHALLENGE_SIZE);
    return send(GPCMD_SEND_KEY, cdb, buf, sizeof(buf), 1);
}

int ioctl_SendKey2(int i_fd, const int *pi_agid, const uint8_t *p_key)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[12] = {0};
    cdb[10] = SEND_KEY2 | (*pi_agid << 6);
    buf[1] = 0xa;
    memcpy(buf + 4, p_key, DVD_KEY_SIZE);
    return send(GPCMD_SEND_KEY, cdb, buf, sizeof(buf), 1);
}

int ioctl_ReportRPC(int i_fd, int *p_type, int *p_mask, int *p_scheme)
{
    (void)i_fd;
    uint8_t cdb[12] = {0}, buf[8] = {0};
    cdb[10] = REPORT_RPC;
    const int ret = send(GPCMD_REPORT_KEY, cdb, buf, sizeof(buf), 0);
    *p_type = buf[4] >> 6;
    *p_mask = buf[5];
    *p_scheme = buf[6];
    return ret;
}
