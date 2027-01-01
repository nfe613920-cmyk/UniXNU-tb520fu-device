// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// camIdx:
//   0 = Rear Main GC13A0  (2104x1560 GRBG -> 1280x720 YUY2, GT9772B VCM AF)
//   1 = Front     GC13A2  (2104x1560 GRBG -> 1280x720 YUY2)
//   2 = Rear Macro SC202CS (1600x1200 BGGR -> 1280x720 YUY2)
enum {
    kLapisCamRear         = 0u,
    kLapisCamFront        = 1u,
    kLapisCamMacro        = 2u,
    kLapisCamCount        = 3u,
    kLapisCamOutWidth     = 1280u,
    kLapisCamOutHeight    = 720u,
    kLapisCamOutYuy2Bytes = kLapisCamOutWidth * kLapisCamOutHeight * 2u,
};

void   tb520fu_cam_uvc_boot(void);
bool   tb520fu_cam_is_present(uint32_t camIdx);
int    tb520fu_cam_stream_open(uint32_t camIdx);
int    tb520fu_cam_stream_grab_yuy2(uint32_t camIdx, uint8_t *dstYuy2, uint32_t *outSeq);
int    tb520fu_cam_stream_close(uint32_t camIdx);
size_t tb520fu_cam_report(char *dst, size_t cap);

// Pure-kernel Virtual UVC 1.1 controller entry & status
void   tb520fu_uvc_start(void);
size_t tb520fu_uvc_report(char *dst, size_t cap);

#ifdef __cplusplus
}
#endif
