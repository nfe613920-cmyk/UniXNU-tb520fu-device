// SPDX-License-Identifier: BSD-2-Clause-Patent
// Pure-integer real-time ISP (RAW10 -> 1280x720 YUY2), AE/AWB, and SC202CS gain encoding.
// Host-testable with zero XNU dependencies.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace lapis_isp {

constexpr uint32_t kOutWidth  = 1280u;
constexpr uint32_t kOutHeight = 720u;
constexpr uint32_t kOutBytes  = kOutWidth * kOutHeight * 2u;

// Verified B-200 hardware Bayer CFA orders:
//   0 = GRBG (GC13A0 Rear Main, GC13A2 Front)
//   1 = RGGB
//   2 = BGGR (SC202CS Rear Macro)
//   3 = GBRG
enum : uint32_t {
    kBayerGRBG = 0u,
    kBayerRGGB = 1u,
    kBayerBGGR = 2u,
    kBayerGBRG = 3u,
};

struct AeAwbState {
    uint32_t expLines = 1800u;
    uint32_t gainX1024 = 2048u; // 1024 = 1.0x
    uint32_t ispGain = 256u;    // 256 = 1.0x, up to 768 (3.0x)
    uint32_t awbRGain = 320u;   // 256 = 1.0x
    uint32_t awbBGain = 340u;   // 256 = 1.0x
    uint32_t meanR = 0u;
    uint32_t meanG = 0u;
    uint32_t meanB = 0u;
    uint32_t yMin = 0u;
    uint32_t yMax = 0u;
};

// SC202CS 1600x1200: VTS registers 0x320e/f = 0x04da; leave six lines.
constexpr uint32_t kMacroMaxExposure = 1242u - 6u;

struct Sc202csGainRegs {
    uint8_t coarse; // reg 0x3e09
    uint8_t fine;   // reg 0x3e07
};

inline Sc202csGainRegs encodeSc202csGain(uint32_t gainX1024)
{
    static constexpr struct { uint32_t g; uint8_t c; } kSteps[5] = {
        {1024u, 0x00u}, {2048u, 0x01u}, {4096u, 0x03u}, {8192u, 0x07u}, {16384u, 0x0fu},
    };
    if (gainX1024 < 1024u) gainX1024 = 1024u;
    if (gainX1024 > 16384u) gainX1024 = 16384u;
    unsigned idx = 0u;
    for (unsigned i = 4u; i > 0u; --i) {
        if (gainX1024 >= kSteps[i].g) { idx = i; break; }
    }
    uint32_t fine = (gainX1024 * 128u + kSteps[idx].g / 2u) / kSteps[idx].g;
    if (fine > 255u) fine = 255u;
    return {kSteps[idx].c, uint8_t(fine)};
}

inline uint8_t clampU8(int32_t v)
{
    return v < 0 ? 0u : (v > 255 ? 255u : uint8_t(v));
}

inline uint8_t raw10Msb(const uint8_t *row, uint32_t x)
{
    return row[(x >> 2) * 5u + (x & 3u)];
}

static constexpr uint8_t kGammaLut[256] = {
      0,  21,  28,  34,  39,  43,  46,  50,  53,  56,  59,  61,  64,  66,  68,  70,
     72,  74,  76,  78,  80,  82,  84,  85,  87,  89,  90,  92,  93,  95,  96,  98,
     99, 100, 102, 103, 104, 106, 107, 108, 109, 111, 112, 113, 114, 115, 116, 118,
    119, 120, 121, 122, 123, 124, 125, 126, 127, 128, 129, 130, 131, 132, 133, 134,
    135, 136, 137, 138, 139, 140, 141, 142, 143, 144, 145, 145, 146, 147, 148, 149,
    150, 151, 151, 152, 153, 154, 155, 156, 156, 157, 158, 159, 160, 160, 161, 162,
    163, 164, 164, 165, 166, 167, 167, 168, 169, 170, 170, 171, 172, 172, 173, 174,
    175, 175, 176, 177, 177, 178, 179, 179, 180, 181, 181, 182, 183, 183, 184, 185,
    185, 186, 187, 187, 188, 189, 189, 190, 191, 191, 192, 192, 193, 194, 194, 195,
    196, 196, 197, 197, 198, 199, 199, 200, 200, 201, 202, 202, 203, 203, 204, 205,
    205, 206, 206, 207, 207, 208, 209, 209, 210, 210, 211, 211, 212, 212, 213, 214,
    214, 215, 215, 216, 216, 217, 217, 218, 218, 219, 219, 220, 221, 221, 222, 222,
    223, 223, 224, 224, 225, 225, 226, 226, 227, 227, 228, 228, 229, 229, 230, 230,
    231, 231, 232, 232, 233, 233, 234, 234, 235, 235, 236, 236, 237, 237, 238, 238,
    239, 239, 240, 240, 241, 241, 242, 242, 243, 243, 244, 244, 245, 245, 245, 246,
    246, 247, 247, 248, 248, 249, 249, 250, 250, 251, 251, 252, 252, 253, 253, 255
};

inline uint32_t defaultBayerForCam(uint32_t camIdx)
{
    return (camIdx == 2u) ? kBayerBGGR : kBayerGRBG;
}

// Reconstruct BGGR at the selected photosite instead of reusing one RGB
// triple for a whole 2x2 block. Reflect edge samples to preserve CFA phase.
inline void macroPixel(const uint8_t *row, uint32_t stride, uint32_t w,
                       uint32_t x, uint32_t y, int32_t &r, int32_t &g, int32_t &b)
{
    const auto *up = row - stride;
    const auto *down = row + stride;
    const unsigned l = x ? x - 1 : 1, h = x + 1 < w ? x + 1 : x - 1;
    const int c = raw10Msb(row, x);
    const int horiz = raw10Msb(row, l) + raw10Msb(row, h);
    const int vert = raw10Msb(up, x) + raw10Msb(down, x);
    if ((x ^ y) & 1u) {
        g = c;
        r = ((y & 1u) ? horiz : vert) >> 1;
        b = ((y & 1u) ? vert : horiz) >> 1;
    } else {
        const int diag = (raw10Msb(up, l) + raw10Msb(up, h) +
                          raw10Msb(down, l) + raw10Msb(down, h)) >> 2;
        g = (horiz + vert) >> 2;
        r = (y & 1u) ? c : diag;
        b = (y & 1u) ? diag : c;
    }
    r -= 16; g -= 16; b -= 16;
}

// orientMask layout:
//   bits [1:0]: Rear Main (bit0=mirrorX, bit1=flipY)
//   bits [3:2]: Front     (bit2=mirrorX, bit3=flipY)
//   bits [5:4]: Macro     (bit4=mirrorX, bit5=flipY)
//   bit 7     : override Bayer with bits [9:8]
inline void debayerRaw10ToYuy2(const uint8_t *raw, uint32_t srcW, uint32_t srcH, uint32_t stride,
                               uint32_t camIdx, uint32_t orientMask, AeAwbState &st, uint8_t *dstYuy2)
{
    const uint32_t shift = (camIdx < 3u) ? (camIdx * 2u) : 0u;
    const bool mirrorX = ((orientMask >> shift) & 1u) != 0u;
    const bool flipY   = ((orientMask >> (shift + 1u)) & 1u) != 0u;
    const uint32_t bayer = (orientMask & 0x80u) ? ((orientMask >> 8) & 3u) : defaultBayerForCam(camIdx);

    uint32_t cropH = (srcW * 9u) / 16u;
    if (cropH > srcH) cropH = srcH;
    cropH &= ~1u;
    const uint32_t yOff = ((srcH - cropH) / 2u) & ~1u;
    // The 900-line center crop leaves room for both neighboring rows.
    const bool macro = camIdx == 2u && bayer == kBayerBGGR && srcW == 1600u && srcH == 1200u;
    const uint32_t rGain = (st.awbRGain * st.ispGain) >> 8;
    const uint32_t gGain = st.ispGain;
    const uint32_t bGain = (st.awbBGain * st.ispGain) >> 8;

    uint64_t sumR = 0, sumG = 0, sumB = 0;
    uint32_t statN = 0;
    uint32_t yMin = 255u, yMax = 0u;

    for (uint32_t oy = 0; oy < kOutHeight; ++oy) {
        const uint32_t dy = flipY ? (kOutHeight - 1u - oy) : oy;
        const uint32_t sy = macro ? yOff + (dy * 5u + 2u) / 4u : (yOff + (dy * cropH) / kOutHeight) & ~1u;
        const uint8_t *row0 = raw + size_t(sy) * stride;
        const uint8_t *row1 = row0 + stride;
        uint8_t *out = dstYuy2 + size_t(oy) * kOutWidth * 2u;
        const bool sampleRow = ((oy & 15u) == 0u);

        for (uint32_t ox = 0; ox < kOutWidth; ox += 2u) {
            int32_t r2[2], g2[2], b2[2];
            for (uint32_t k = 0; k < 2u; ++k) {
                const uint32_t dx = mirrorX ? (kOutWidth - 1u - (ox + k)) : (ox + k);
                int32_t rVal, gVal, bVal;
                if (macro) {
                    macroPixel(row0, stride, srcW, (dx * 5u + 2u) / 4u, sy, rVal, gVal, bVal);
                } else {
                    const uint32_t sx = ((dx * srcW) / kOutWidth) & ~1u;
                    const int32_t p00 = int32_t(raw10Msb(row0, sx));
                    const int32_t p10 = int32_t(raw10Msb(row0, sx + 1u));
                    const int32_t p01 = int32_t(raw10Msb(row1, sx));
                    const int32_t p11 = int32_t(raw10Msb(row1, sx + 1u));
                    switch (bayer) {
                    case kBayerGRBG:
                        rVal = p10 - 16;
                        gVal = ((p00 + p11) >> 1) - 16;
                        bVal = p01 - 16;
                        break;
                    case kBayerRGGB:
                        rVal = p00 - 16;
                        gVal = ((p10 + p01) >> 1) - 16;
                        bVal = p11 - 16;
                        break;
                    case kBayerBGGR:
                        rVal = p11 - 16;
                        gVal = ((p10 + p01) >> 1) - 16;
                        bVal = p00 - 16;
                        break;
                    default: // GBRG
                        rVal = p01 - 16;
                        gVal = ((p00 + p11) >> 1) - 16;
                        bVal = p10 - 16;
                        break;
                    }
                }
                if (rVal < 0) rVal = 0;
                if (gVal < 0) gVal = 0;
                if (bVal < 0) bVal = 0;

                if (sampleRow && k == 0 && ((ox & 31u) == 0u)) {
                    sumR += uint32_t(rVal);
                    sumG += uint32_t(gVal);
                    sumB += uint32_t(bVal);
                    ++statN;
                }

                r2[k] = kGammaLut[clampU8((rVal * int32_t(rGain)) >> 8)];
                g2[k] = kGammaLut[clampU8((gVal * int32_t(gGain)) >> 8)];
                b2[k] = kGammaLut[clampU8((bVal * int32_t(bGain)) >> 8)];
            }

            const int32_t y0 = (77 * r2[0] + 150 * g2[0] + 29 * b2[0]) >> 8;
            const int32_t y1 = (77 * r2[1] + 150 * g2[1] + 29 * b2[1]) >> 8;
            const int32_t rm = (r2[0] + r2[1]) >> 1;
            const int32_t gm = (g2[0] + g2[1]) >> 1;
            const int32_t bm = (b2[0] + b2[1]) >> 1;
            const int32_t u  = ((-43 * rm - 85 * gm + 128 * bm) >> 8) + 128;
            const int32_t v  = ((128 * rm - 107 * gm - 21 * bm) >> 8) + 128;

            out[ox * 2u + 0u] = clampU8(y0);
            out[ox * 2u + 1u] = clampU8(u);
            out[ox * 2u + 2u] = clampU8(y1);
            out[ox * 2u + 3u] = clampU8(v);
            if (sampleRow && ((ox & 31u) == 0u)) {
                const uint32_t cy = clampU8(y0);
                if (cy < yMin) yMin = cy;
                if (cy > yMax) yMax = cy;
            }
        }
    }

    if (statN > 32u) {
        const uint32_t mR = uint32_t(sumR / statN);
        const uint32_t mG = uint32_t(sumG / statN);
        const uint32_t mB = uint32_t(sumB / statN);
        st.meanR = mR;
        st.meanG = mG;
        st.meanB = mB;
        st.yMin = yMin;
        st.yMax = yMax;

        if (mR > 2u && mG > 2u && mB > 2u) {
            uint32_t tgtR = (mG * 256u) / mR;
            uint32_t tgtB = (mG * 256u) / mB;
            if (tgtR < 192u) tgtR = 192u; else if (tgtR > 580u) tgtR = 580u;
            if (tgtB < 192u) tgtB = 192u; else if (tgtB > 620u) tgtB = 620u;
            st.awbRGain = (st.awbRGain * 3u + tgtR) >> 2;
            st.awbBGain = (st.awbBGain * 3u + tgtB) >> 2;
        }

        const uint32_t effG = (mG * st.ispGain) >> 8;
        const uint32_t maxExp  = (camIdx == 2u) ? kMacroMaxExposure : 3200u;
        const uint32_t maxGain = (camIdx == 1u) ? 8192u : 16384u; // GC13A2 8x, GC13A0/SC202CS 16x
        if (effG < 34u) {
            if (st.expLines < maxExp)
                st.expLines = (st.expLines * 5u) / 4u + 32u;
            else if (st.gainX1024 < maxGain)
                st.gainX1024 = (st.gainX1024 * 5u) / 4u + 128u;
            else if (st.ispGain < 768u)
                st.ispGain = (st.ispGain * 9u) / 8u + 8u;
        } else if (effG > 72u) {
            if (st.ispGain > 256u)
                st.ispGain = (st.ispGain * 7u) / 8u;
            else if (st.gainX1024 > 1024u)
                st.gainX1024 = (st.gainX1024 * 4u) / 5u;
            else if (st.expLines > 32u)
                st.expLines = (st.expLines * 4u) / 5u;
            if (st.ispGain < 256u) st.ispGain = 256u;
            if (st.gainX1024 < 1024u) st.gainX1024 = 1024u;
            if (st.expLines < 24u) st.expLines = 24u;
        }
        if (st.expLines > maxExp) st.expLines = maxExp;
        if (st.gainX1024 > maxGain) st.gainX1024 = maxGain;
        if (st.ispGain > 768u) st.ispGain = 768u;
    }
}

// Center-ROI luminance gradient sharpness for contrast-detect AF.
inline uint32_t yuy2CenterSharpness(const uint8_t *yuy2)
{
    uint64_t acc = 0;
    for (uint32_t y = 200u; y < 520u; y += 4u) {
        const uint8_t *row = yuy2 + size_t(y) * kOutWidth * 2u;
        const uint8_t *rowN = row + size_t(kOutWidth) * 4u;
        for (uint32_t x = 384u; x < 896u; x += 4u) {
            const int32_t c = row[x * 2u];
            const int32_t r = row[(x + 2u) * 2u];
            const int32_t d = rowN[x * 2u];
            const int32_t dx = c - r;
            const int32_t dy = c - d;
            acc += uint32_t(dx < 0 ? -dx : dx) + uint32_t(dy < 0 ? -dy : dy);
        }
    }
    return uint32_t(acc >> 6);
}

} // namespace lapis_isp
