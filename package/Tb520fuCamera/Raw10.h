// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <stdint.h>

namespace lapis_camera {
// CSI-2 RAW10 packed by CSID RDI0. Four high bytes followed by four
// 2-bit tails. Skip WM line padding and never expose page rounding.
struct Raw10 {
    unsigned width, height;
    static constexpr Raw10 mode(unsigned slot) {
        return slot<2 ? Raw10{2104,1560} : slot==2 ? Raw10{1600,1200} : Raw10{};
    }
    constexpr unsigned stride() const { return (width*5/4+15)&~15u; }
    constexpr unsigned bytes() const { return (stride()*height+255)&~255u; }
    // Detect untouched blocks even when WM reports matching DONE and geometry.
    // Include both ends of each active row, never the optional stride padding.
    // A coincidental full marker match rejects a frame conservatively.
    bool markers(void *buffer, bool seed) const {
        if (!buffer || !((width==2104 && height==1560) || (width==1600 && height==1200))) return false;
        auto base=static_cast<uint8_t *>(buffer);
        const unsigned active=width/4*5;
        for (unsigned y=0;y<height;++y) {
            auto row=base+y*stride();
            for (unsigned x=0;;x+=64) {
                unsigned at=x>=active-16 ? active-16 : x;
                unsigned j=0;
                for (;j<16;++j) {
                    uint8_t value=uint8_t(0x69u+37*y+13*(at>>4)+97*j);
                    if (seed) row[at+j]=value;
                    else if (row[at+j]!=value) break;
                }
                if (!seed && j==16) return false;
                if (at==active-16) break;
            }
        }
        return true;
    }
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
