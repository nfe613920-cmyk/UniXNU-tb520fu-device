// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
// Optional camera linkage. Peer allocators already serialize via the board
// Apps SMMU lock. The reservation survives stream removal and IRQ masking.
#ifdef __cplusplus
extern "C" {
#endif
#if defined(__APPLE__) || defined(LAPIS_CAMERA_TEST)
#ifdef __APPLE__
#define LAPIS_OPTIONAL __attribute__((weak_import))
#else
#define LAPIS_OPTIONAL __attribute__((weak))
#endif
unsigned lapis_camera_reserved_bank(void) LAPIS_OPTIONAL;
static inline int lapis_camera_owns(unsigned bank)
{
    return lapis_camera_reserved_bank && lapis_camera_reserved_bank()==bank;
}
#undef LAPIS_OPTIONAL
#else
static inline int lapis_camera_owns(unsigned bank) { (void)bank; return 0; }
#endif
#ifdef __cplusplus
}
#endif
