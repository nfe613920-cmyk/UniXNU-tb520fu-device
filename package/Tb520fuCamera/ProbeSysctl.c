// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifdef LAPIS_CAMERA_DIAGNOSTIC
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/sysctl.h>

extern int lapis_probe_request(int, char *, size_t);
extern int lapis_probe_copy_frame(void *, int (*)(void *, const void *, size_t));

static int camera_status SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    char buf[512];
    int error = lapis_probe_request(0, buf, sizeof(buf));
    return error ? error : SYSCTL_OUT(req, buf, strlen(buf)+1);
}

static int camera_command SYSCTL_HANDLER_ARGS
{
    (void)arg1; (void)arg2;
    int value = 0;
    if (req->newptr && req->newlen != sizeof(value)) return EINVAL;
    int error = sysctl_handle_int(oidp, &value, 0, req);
    if (error || !req->newptr) return error;
    return lapis_probe_request(value, NULL, 0);
}

static int frame_copyout(void *ctx, const void *ptr, size_t len)
{
    struct sysctl_req *r = (struct sysctl_req *)ctx;
    return SYSCTL_OUT(r, ptr, len);
}

static int camera_frame SYSCTL_HANDLER_ARGS
{
    (void)oidp; (void)arg1; (void)arg2;
    return lapis_probe_copy_frame(req, frame_copyout);
}

SYSCTL_PROC(_hw, OID_AUTO, tb520fu_camera_status,
    CTLTYPE_STRING | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, camera_status, "A", "Camera probe status");
SYSCTL_PROC(_hw, OID_AUTO, tb520fu_camera_frame,
    CTLTYPE_OPAQUE | CTLFLAG_RD | CTLFLAG_LOCKED,
    NULL, 0, camera_frame, "", "Captured RAW10 diagnostic frame");
SYSCTL_PROC(_kern, OID_AUTO, tb520fu_camera_probe,
    CTLTYPE_INT | CTLFLAG_RW | CTLFLAG_LOCKED,
    NULL, 0, camera_command, "I", "Development camera ID & RAW10 capture");
#endif
