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

static int tb520fu_cam_enable_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    int val = tb520fu_cam_is_enabled();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val != 0) return tb520fu_cam_enable();
    return 0;
}

static int tb520fu_cam_snap_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    int val = 0;
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    if (val == 0) return 0;
    return tb520fu_cam_snap_test(val);
}

static int tb520fu_cam_yuy2_out(void *ctx, const void *ptr, size_t len)
{
    struct sysctl_req *r = (struct sysctl_req *)ctx;
    return SYSCTL_OUT(r, ptr, len);
}

static int tb520fu_cam_yuy2_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    return tb520fu_cam_copy_yuy2(req, tb520fu_cam_yuy2_out);
}

static int tb520fu_cam_focus_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    int val = tb520fu_cam_get_focus();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    return tb520fu_cam_set_focus(val);
}

static int tb520fu_cam_af_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    int val = tb520fu_cam_get_af();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    return tb520fu_cam_set_af(val);
}

static int tb520fu_cam_orient_sysctl(struct sysctl_oid *oidp, void *arg1, int arg2, struct sysctl_req *req)
{
    (void)oidp; (void)arg1; (void)arg2;
    int val = tb520fu_cam_get_orient();
    int err = sysctl_handle_int(oidp, &val, 0, req);
    if (err || !req->newptr) return err;
    return tb520fu_cam_set_orient(val);
}

SYSCTL_PROC(_hw, OID_AUTO, tb520fu_cam_uvc,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_uvc_sysctl, "A", "TB520FU camera stream and Virtual UVC status");

SYSCTL_PROC(_hw, OID_AUTO, tb520fu_cam_yuy2,
    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_yuy2_sysctl, "", "TB520FU camera last 1280x720 YUY2 snapshot");

SYSCTL_PROC(_kern, OID_AUTO, tb520fu_cam_enable,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_enable_sysctl, "I", "Enable TB520FU camera and Virtual UVC");

SYSCTL_PROC(_kern, OID_AUTO, tb520fu_cam_snap,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_snap_sysctl, "I", "Run TB520FU 20-frame stream self-test (1=rear, 2=front, 3=macro)");

SYSCTL_PROC(_kern, OID_AUTO, tb520fu_cam_focus,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_focus_sysctl, "I", "TB520FU rear camera VCM focus (0..1023)");

SYSCTL_PROC(_kern, OID_AUTO, tb520fu_cam_af,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_af_sysctl, "I", "TB520FU rear camera AF mode (0=manual, 1=auto, 2=refocus)");

SYSCTL_PROC(_kern, OID_AUTO, tb520fu_cam_orient,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    0, 0, tb520fu_cam_orient_sysctl, "I", "TB520FU camera mirror/flip/Bayer bitmask");
