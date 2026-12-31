// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include "../Tb520fuPower/QcomUcsi.h"

namespace tb520fu_otg {
enum OtgRole : int {
    kRoleDevice = 0,
    kRoleHost = 1,
    kRoleBlocked = 2,
};

// On lapis the stock charger also reports UFP (0x400b0800), but without the USB
// flag. Do not yield CDC or start xHCI for power alone.
// On SM8650 TB520FU PMIC GLINK UCSI (tb520fu-linux UCSI_PRESERVE_ALTMODE_MUX),
// some USB peripherals while sourcing power (PWR_DIR=1 / TYPEC_SOURCE) report
// partner type DFP (1) or 0 instead of UFP (2): treat connected + usb=1 +
// pwrDir=1 + partner in {0, 1, 2, 4} as Host.
// A transient change of flags must not tear down a live peripheral: keep the
// existing worker's disconnect and port-idle checks.
inline int requestedRole(int current, int connected, int usb, int partner, int pwrDir = 0)
{
    if (current == kRoleBlocked || !connected) return current;
    if (usb && pwrDir == 1 && (partner == 0 || partner == kUcsiPartnerDfp))
        return kRoleHost;
    if (partner == kUcsiPartnerDfp) return kRoleDevice;
    if (usb && (partner == kUcsiPartnerUfp || partner == kUcsiPartnerCableUfp))
        return kRoleHost;
    return current;
}
} // namespace tb520fu_otg
