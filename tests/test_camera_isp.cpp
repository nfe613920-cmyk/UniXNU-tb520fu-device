// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "../package/Tb520fuCamera/Tb520fuIsp.h"

namespace {
void packRaw10Row(uint8_t *dst, const uint16_t *px, uint32_t width)
{
    for (uint32_t x = 0; x < width; x += 4u) {
        dst[0] = uint8_t(px[x + 0] >> 2);
        dst[1] = uint8_t(px[x + 1] >> 2);
        dst[2] = uint8_t(px[x + 2] >> 2);
        dst[3] = uint8_t(px[x + 3] >> 2);
        dst[4] = uint8_t((px[x + 0] & 3u) | ((px[x + 1] & 3u) << 2) |
                         ((px[x + 2] & 3u) << 4) | ((px[x + 3] & 3u) << 6));
        dst += 5;
    }
}
} // namespace

int main()
{
    using namespace lapis_isp;

    // 1. SC202CS coarse/fine gain table verification
    assert(encodeSc202csGain(1024).coarse == 0x00 && encodeSc202csGain(1024).fine == 128);
    assert(encodeSc202csGain(2048).coarse == 0x01 && encodeSc202csGain(2048).fine == 128);
    assert(encodeSc202csGain(3072).coarse == 0x01 && encodeSc202csGain(3072).fine == 192);
    assert(encodeSc202csGain(4096).coarse == 0x03 && encodeSc202csGain(4096).fine == 128);
    assert(encodeSc202csGain(16384).coarse == 0x0f && encodeSc202csGain(16384).fine == 128);
    assert(encodeSc202csGain(512).coarse == 0x00 && encodeSc202csGain(512).fine == 128);

    // 2. Default Bayer CFA orders verified in B-200
    assert(defaultBayerForCam(0) == kBayerGRBG);
    assert(defaultBayerForCam(1) == kBayerGRBG);
    assert(defaultBayerForCam(2) == kBayerBGGR);

    // 3. Synthetic GRBG (GC13A0/GC13A2) pure-red & neutral-gray frames -> YUY2 + AE/AWB
    const uint32_t w = 2104u, h = 1560u, stride = 2640u;
    std::vector<uint8_t> raw(size_t(stride) * h, 0);
    std::vector<uint16_t> row0(w), row1(w);
    // Neutral mid-gray (64 black + 200 signal = 264 -> MSB 66)
    for (uint32_t x = 0; x < w; ++x) { row0[x] = 264u; row1[x] = 264u; }
    for (uint32_t y = 0; y < h; y += 2u) {
        packRaw10Row(raw.data() + size_t(y) * stride, row0.data(), w);
        packRaw10Row(raw.data() + size_t(y + 1u) * stride, row1.data(), w);
    }

    std::vector<uint8_t> yuy2(kOutBytes, 0);
    AeAwbState st{};
    st.expLines = 1000u;
    st.gainX1024 = 2048u;
    st.ispGain = 256u;
    st.awbRGain = 256u;
    st.awbBGain = 256u;
    debayerRaw10ToYuy2(raw.data(), w, h, stride, 0u, 0u, st, yuy2.data());
    assert(st.meanR == 50u && st.meanG == 50u && st.meanB == 50u);
    assert(st.yMin > 80u && st.yMax < 160u);
    // Neutral gray -> U and V near 128
    const uint8_t uMid = yuy2[size_t(360) * kOutWidth * 2u + 640u * 2u + 1u];
    const uint8_t vMid = yuy2[size_t(360) * kOutWidth * 2u + 640u * 2u + 3u];
    assert(uMid >= 124u && uMid <= 132u && vMid >= 124u && vMid <= 132u);

    // 4. Dim scene triggers AE exposure ramp-up; bright scene ramps down
    for (uint32_t x = 0; x < w; ++x) { row0[x] = 96u; row1[x] = 96u; } // MSB 24 -> signal 8 (<34)
    for (uint32_t y = 0; y < h; y += 2u) {
        packRaw10Row(raw.data() + size_t(y) * stride, row0.data(), w);
        packRaw10Row(raw.data() + size_t(y + 1u) * stride, row1.data(), w);
    }
    uint32_t expBefore = st.expLines;
    debayerRaw10ToYuy2(raw.data(), w, h, stride, 0u, 0u, st, yuy2.data());
    assert(st.expLines > expBefore);

    // 5. BGGR (SC202CS 1600x1200) red channel isolation check
    const uint32_t mw = 1600u, mh = 1200u, mstride = 2000u;
    std::vector<uint8_t> mraw(size_t(mstride) * mh, 0);
    std::vector<uint16_t> mr0(mw), mr1(mw);
    // BGGR: (0,0)=B (1,0)=G (0,1)=G (1,1)=R -> make only R bright (600), others black (64)
    for (uint32_t x = 0; x < mw; x += 2u) {
        mr0[x] = 64u; mr0[x + 1] = 64u;
        mr1[x] = 64u; mr1[x + 1] = 600u;
    }
    for (uint32_t y = 0; y < mh; y += 2u) {
        packRaw10Row(mraw.data() + size_t(y) * mstride, mr0.data(), mw);
        packRaw10Row(mraw.data() + size_t(y + 1u) * mstride, mr1.data(), mw);
    }
    AeAwbState mst{};
    mst.awbRGain = 256u; mst.awbBGain = 256u; mst.ispGain = 256u;
    debayerRaw10ToYuy2(mraw.data(), mw, mh, mstride, 2u, 0u, mst, yuy2.data());
    assert(mst.meanR > 120u && mst.meanG == 0u && mst.meanB == 0u);
    const uint8_t vRed = yuy2[size_t(360) * kOutWidth * 2u + 640u * 2u + 3u];
    assert(vRed > 180u); // High V confirms red decoding on BGGR!

    // 6. Sharpness metric distinguishes flat vs high-contrast vertical stripes
    uint32_t flatSharp = yuy2CenterSharpness(yuy2.data());
    for (uint32_t y = 0; y < kOutHeight; ++y)
        for (uint32_t x = 0; x < kOutWidth; ++x)
            yuy2[(size_t(y) * kOutWidth + x) * 2u] = ((x & 2u) ? 240u : 16u);
    uint32_t edgeSharp = yuy2CenterSharpness(yuy2.data());
    assert(flatSharp == 0u && edgeSharp > 10000u);

    // 7. SC202CS: the first two output sites used to share one Bayer quad.
    // A narrow vertical stroke must now be visible within the YUY2 pair.
    for (unsigned x = 0; x < mw; ++x) mr0[x] = (x & 3u) == 1u ? 840 : 160;
    for (unsigned y = 0; y < mh; ++y)
        packRaw10Row(mraw.data() + size_t(y) * mstride, mr0.data(), mw);
    AeAwbState neutral{};
    neutral.awbRGain = neutral.awbBGain = 256;
    mst = neutral;
    debayerRaw10ToYuy2(mraw.data(), mw, mh, mstride, 2u, 0u, mst, yuy2.data());
    const size_t center = (360u * kOutWidth + 640u) * 2u;
    assert(yuy2[center + 2] > yuy2[center] + 20);
    std::vector<uint8_t> flipped(kOutBytes);
    mst = neutral;
    debayerRaw10ToYuy2(mraw.data(), mw, mh, mstride, 2u, 0x30u, mst, flipped.data());
    for (size_t i = 0; i < kOutBytes; i += 2)
        assert(yuy2[i] == flipped[kOutBytes - 2 - i]);

    // 8. Dark scene: limit exposure to VTS-6 before raising sensor gain.
    memset(mraw.data(), 0, mraw.size());
    mst = neutral;
    mst.expLines = 1200;
    for (int i = 0; i < 2; ++i) {
        debayerRaw10ToYuy2(mraw.data(), mw, mh, mstride, 2u, 0u, mst, yuy2.data());
        assert(mst.expLines == 1236u);
    }
    assert(mst.gainX1024 > neutral.gainX1024);
    puts("SC202CS fine stroke, flip and VTS limit passed");
    puts("TB520FU ISP, Bayer (GRBG/BGGR), AE/AWB, SC202CS gain and AF sharpness passed");
    return 0;
}
