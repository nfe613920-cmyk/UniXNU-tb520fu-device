// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <sys/errno.h>
#include <sys/sysctl.h>
#include "Tb520fuStream.h"

static int tb520fu_cam_uvc_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    char buf[1024];
    size_t len = tb520fu_cam_report(buf, sizeof(buf));
    return SYSCTL_OUT(req, buf, len + 1);
}

SYSCTL_PROC(_hw, OID_AUTO, tb520fu_cam_uvc,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_uvc_sysctl, "A", "TB520FU camera stream and Virtual UVC status");
