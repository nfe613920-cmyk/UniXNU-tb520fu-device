// SPDX-License-Identifier: BSD-2-Clause-Patent
#include "Session.h"

namespace lapis_camera {
Session::Session(const Services &services)
    : owner(machine,services), hardware(machine,owner), board(hardware), sensor(board) {}

Result Session::probe(unsigned slot, Identity *out)
{
    owner.setProbe(true);
    return sensor.probe(slot,out);
}

Result Session::capture(unsigned slot, const void *&raw)
{
    raw=nullptr;
    owner.setProbe(false);
    Result status=sensor.capture(slot);
    if (status!=Result::ok) return status;
    raw=hardware.data();
    return raw ? Result::ok : Result::fault;
}

bool Session::readRow(unsigned row,uint16_t *dst,unsigned pixels) const
{
    return hardware.readRow(row,dst,pixels);
}

Result Session::close()
{
    Result status=sensor.stop();
    if (status==Result::ok) hardware.discard();
    return status;
}
}
