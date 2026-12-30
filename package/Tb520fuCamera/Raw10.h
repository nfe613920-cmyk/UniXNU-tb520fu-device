// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_camera {
// CSI-2 RAW10 in RDI packing bypass. Four high bytes followed by four
// 2-bit tails. Skip WM line padding and never expose page rounding.
struct Raw10 {
    unsigned width, height;
    static constexpr Raw10 mode(unsigned slot) {
        return slot<2 ? Raw10{2104,1560} : slot==2 ? Raw10{1600,1200} : Raw10{};
    }
    constexpr unsigned stride() const { return (width*5/4+15)&~15u; }
    constexpr unsigned bytes() const { return (stride()*height+255)&~255u; }
    bool unpack(const void *frame, unsigned capacity, unsigned row, uint16_t *dst, unsigned pixels) const {
        if (!frame || !dst || row>=height || pixels<width ||
            !((width==2104 && height==1560) || (width==1600 && height==1200)) ||
            capacity<bytes()) return false;
        auto src=static_cast<const uint8_t *>(frame)+row*stride();
        for (unsigned x=0;x<width;x+=4,src+=5)
            for (unsigned j=0;j<4;++j)
                dst[x+j]=(unsigned(src[j])<<2)|((src[4]>>(2*j))&3);
        return true;
    }
};
}
