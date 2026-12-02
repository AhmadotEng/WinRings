#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace winrings
{
    constexpr int kOutlineSampleCount = 180;
    constexpr int kOutlineTextureSize = 128;
    constexpr float kOutlineSampleOffsetPx = 3.0f;
    constexpr double kOutlineRefreshThresholdMs = 50.0;

    struct OutlineRgb
    {
        float r = 0.0f;
        float g = 0.0f;
        float b = 0.0f;
    };

    struct OutlineBgra
    {
        uint8_t b = 0;
        uint8_t g = 0;
        uint8_t r = 0;
        uint8_t a = 0;
    };

    struct OutlineGeometry
    {
        float onePxDip = 1.0f;

        // Antialiased WCA edge bridge strictly inside [holeR, outerR], behind the glass bevel.
        float edgeBridgeOuterR = 0.0f;
        float edgeBridgeInnerR = 0.0f;
        float edgeBridgeWidth = 2.0f;

        // 3D glass bevels centered flush on outerR and holeR.
        float outerBezelR = 0.0f;
        float innerBezelR = 0.0f;
        float outerBezelWidth = 1.0f;
        float innerBezelWidth = 1.0f;

        // Continuous ~1-physical-pixel background-blended keylines tight against outerR and holeR.
        float outerKeylineR = 0.0f;
        float innerKeylineR = 0.0f;
        float keylineWidth = 1.0f;
    };

    struct OutlineSampleRadiiPx
    {
        float outerSampleRadiusPx = 0.0f;
        float innerSampleRadiusPx = 1.0f;
    };

    namespace outline_detail
    {
        constexpr float kOutlineTwoPi = 6.28318530717958647692f;

        inline uint8_t ClampFloatToByte(float v) noexcept
        {
            const int iv = static_cast<int>(std::lround((std::clamp)(v, 0.0f, 1.0f) * 255.0f));
            return static_cast<uint8_t>((std::clamp)(iv, 0, 255));
        }

        inline uint64_t HashMix64(uint64_t h, uint64_t v) noexcept
        {
            h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            return h;
        }
    } // namespace outline_detail

    inline OutlineGeometry ComputeOutlineGeometry(float outerR, float holeR, float dpiScale) noexcept
    {
        const float safeDpi = (std::max)(0.5f, dpiScale);
        const float onePx = 1.0f / safeDpi;

        OutlineGeometry g{};
        g.onePxDip = onePx;

        // Keep the antialiased edge bridge strictly inside [holeR, outerR]:
        // outer stroke spans [outerR - 2.5*px, outerR], inner stroke spans [holeR, holeR + 2.5*px].
        // This overlaps the 1.0 px-inset GDI WCA HRGN staircase by 1.5 physical pixels inward
        // (sealing diagonal staircase pixels completely behind light rings on dark backgrounds)
        // while never protruding past outerR or into holeR.
        g.edgeBridgeWidth = 2.5f * onePx;
        g.edgeBridgeOuterR = outerR - 1.25f * onePx;
        g.edgeBridgeInnerR = holeR + 1.25f * onePx;

        // Center outer glass bevel flush on outerR and inner glass bevel flush on holeR.
        g.outerBezelR = outerR;
        g.innerBezelR = holeR;
        g.outerBezelWidth = onePx;
        g.innerBezelWidth = onePx;

        // Keep 1-physical-pixel keylines tight against outerR and holeR:
        // outer covers [outerR, outerR + 1 px], inner covers [holeR - 1 px, holeR].
        g.outerKeylineR = outerR + 0.5f * onePx;
        g.innerKeylineR = (std::max)(0.5f * onePx, holeR - 0.5f * onePx);
        g.keylineWidth = onePx;

        return g;
    }

    inline OutlineSampleRadiiPx ComputeOutlineSampleRadiiPx(
        float outerR, float holeR, float dpiScale, float openScale = 1.0f) noexcept
    {
        const float effScale = (std::max)(0.5f, dpiScale) * (std::max)(0.1f, openScale);
        OutlineSampleRadiiPx r{};
        r.outerSampleRadiusPx = outerR * effScale + kOutlineSampleOffsetPx;
        r.innerSampleRadiusPx = (std::max)(1.0f, holeR * effScale - kOutlineSampleOffsetPx);
        return r;
    }

    inline OutlineBgra BlendOutlineColorWithBackground(OutlineRgb bg, OutlineRgb ringTint) noexcept
    {
        // Local background dominates (90%) with a subtle 10% contribution from the ring's tint
        // so white -> light outline, dark -> dark outline (even for light rings on black),
        // and colored -> matching local color without imposing a halo across mixed backgrounds.
        constexpr float kBgWeight = 0.90f;
        constexpr float kRingWeight = 1.0f - kBgWeight;
        constexpr float kOutlineAlpha = 0.92f;

        const float bgR = (std::clamp)(bg.r, 0.0f, 1.0f);
        const float bgG = (std::clamp)(bg.g, 0.0f, 1.0f);
        const float bgB = (std::clamp)(bg.b, 0.0f, 1.0f);
        const float ringR = (std::clamp)(ringTint.r, 0.0f, 1.0f);
        const float ringG = (std::clamp)(ringTint.g, 0.0f, 1.0f);
        const float ringB = (std::clamp)(ringTint.b, 0.0f, 1.0f);

        const float straightR = bgR * kBgWeight + ringR * kRingWeight;
        const float straightG = bgG * kBgWeight + ringG * kRingWeight;
        const float straightB = bgB * kBgWeight + ringB * kRingWeight;

        const uint8_t a = outline_detail::ClampFloatToByte(kOutlineAlpha);
        const uint8_t r = (std::min)(a, outline_detail::ClampFloatToByte(straightR * kOutlineAlpha));
        const uint8_t g = (std::min)(a, outline_detail::ClampFloatToByte(straightG * kOutlineAlpha));
        const uint8_t b = (std::min)(a, outline_detail::ClampFloatToByte(straightB * kOutlineAlpha));
        return OutlineBgra{ b, g, r, a };
    }

    // Computes a locally-adapted interior edge-bridge color that matches the composited frosted WCA
    // acrylic appearance over the local desktop background (preventing bright-white rim halos on
    // light rings over dark backgrounds) while sealing the 1px-inset WCA HRGN gap cleanly.
    inline OutlineBgra BlendEdgeBridgeWithBackground(
        OutlineRgb bg, OutlineRgb ringTint, float tintAlpha) noexcept
    {
        const float bgR = (std::clamp)(bg.r, 0.0f, 1.0f);
        const float bgG = (std::clamp)(bg.g, 0.0f, 1.0f);
        const float bgB = (std::clamp)(bg.b, 0.0f, 1.0f);
        const float ringR = (std::clamp)(ringTint.r, 0.0f, 1.0f);
        const float ringG = (std::clamp)(ringTint.g, 0.0f, 1.0f);
        const float ringB = (std::clamp)(ringTint.b, 0.0f, 1.0f);

        // Windows 11 WCA acrylic luminosity + tint composites roughly 74%..96% of the ring tint
        // over the blurred background across glassLevel 0..100.
        const float surfaceMix = (std::clamp)(0.68f + (std::clamp)(tintAlpha, 0.0f, 1.0f) * 0.28f, 0.72f, 0.96f);
        const float straightR = bgR * (1.0f - surfaceMix) + ringR * surfaceMix;
        const float straightG = bgG * (1.0f - surfaceMix) + ringG * surfaceMix;
        const float straightB = bgB * (1.0f - surfaceMix) + ringB * surfaceMix;

        constexpr float kSealAlpha = 0.98f;
        const uint8_t a = outline_detail::ClampFloatToByte(kSealAlpha);
        const uint8_t r = (std::min)(a, outline_detail::ClampFloatToByte(straightR * kSealAlpha));
        const uint8_t g = (std::min)(a, outline_detail::ClampFloatToByte(straightG * kSealAlpha));
        const uint8_t b = (std::min)(a, outline_detail::ClampFloatToByte(straightB * kSealAlpha));
        return OutlineBgra{ b, g, r, a };
    }

    struct OutlinePoint2f
    {
        float x = 0.0f;
        float y = 0.0f;
    };

    // Projects a point (dx, dy) relative to the ring center onto the uncovered desktop background
    // kOutlineSampleOffsetPx (3 physical px) outside a concentric capsule-arc (outer arc, inner arc,
    // and both semicircular end caps).
    inline OutlinePoint2f ProjectPointOutsideCapsuleArcPx(
        float dx, float dy,
        float arcRadiusPx, float halfWidthPx,
        float startAngleRad, float endAngleRad,
        bool isSingleCircle, float singleDxPx, float singleDyPx) noexcept
    {
        const float sampleDist = (std::max)(1.0f, halfWidthPx) + kOutlineSampleOffsetPx;
        if (isSingleCircle)
        {
            const float vx = dx - singleDxPx;
            const float vy = dy - singleDyPx;
            const float len = std::hypot(vx, vy);
            if (len > 1e-4f)
                return OutlinePoint2f{ singleDxPx + (vx / len) * sampleDist, singleDyPx + (vy / len) * sampleDist };
            return OutlinePoint2f{ singleDxPx + sampleDist, singleDyPx };
        }

        const float span = (std::max)(0.0f, endAngleRad - startAngleRad);
        const float midAngle = startAngleRad + span * 0.5f;
        const float halfSpan = span * 0.5f;

        float rel = std::atan2(dy, dx) - midAngle;
        while (rel > outline_detail::kOutlineTwoPi * 0.5f)
            rel -= outline_detail::kOutlineTwoPi;
        while (rel < -outline_detail::kOutlineTwoPi * 0.5f)
            rel += outline_detail::kOutlineTwoPi;

        const float clampedAngle = midAngle + (std::clamp)(rel, -halfSpan, halfSpan);
        const float cx = arcRadiusPx * std::cos(clampedAngle);
        const float cy = arcRadiusPx * std::sin(clampedAngle);
        const float vx = dx - cx;
        const float vy = dy - cy;
        const float len = std::hypot(vx, vy);
        if (len > 1e-4f)
            return OutlinePoint2f{ cx + (vx / len) * sampleDist, cy + (vy / len) * sampleDist };
        return OutlinePoint2f{
            cx + std::cos(clampedAngle) * sampleDist,
            cy + std::sin(clampedAngle) * sampleDist
        };
    }

    inline std::vector<OutlineRgb> SmoothCircularOutlineSamples(const std::vector<OutlineRgb>& raw)
    {
        const size_t n = raw.size();
        if (n < 3)
            return raw;

        std::vector<OutlineRgb> smoothed(n);
        for (size_t i = 0; i < n; ++i)
        {
            const OutlineRgb& prev = raw[(i + n - 1) % n];
            const OutlineRgb& curr = raw[i];
            const OutlineRgb& next = raw[(i + 1) % n];
            smoothed[i] = OutlineRgb{
                prev.r * 0.20f + curr.r * 0.60f + next.r * 0.20f,
                prev.g * 0.20f + curr.g * 0.60f + next.g * 0.20f,
                prev.b * 0.20f + curr.b * 0.60f + next.b * 0.20f
            };
        }
        return smoothed;
    }

    inline void FillMaskedCircularSamples(std::vector<OutlineRgb>& samples, const std::vector<bool>& validMask)
    {
        const size_t n = samples.size();
        if (n == 0 || validMask.size() != n)
            return;

        size_t validCount = 0;
        for (bool v : validMask)
            if (v) ++validCount;
        if (validCount == 0 || validCount == n)
            return;

        std::vector<OutlineRgb> out = samples;
        for (size_t i = 0; i < n; ++i)
        {
            if (validMask[i])
                continue;

            size_t distPrev = 1;
            while (distPrev < n && !validMask[(i + n - distPrev) % n])
                ++distPrev;
            size_t distNext = 1;
            while (distNext < n && !validMask[(i + distNext) % n])
                ++distNext;

            const OutlineRgb& p = samples[(i + n - distPrev) % n];
            const OutlineRgb& q = samples[(i + distNext) % n];
            const float total = static_cast<float>(distPrev + distNext);
            const float t = (total > 0.0f) ? (static_cast<float>(distPrev) / total) : 0.5f;
            out[i] = OutlineRgb{
                p.r + (q.r - p.r) * t,
                p.g + (q.g - p.g) * t,
                p.b + (q.b - p.b) * t
            };
        }
        samples.swap(out);
    }

    inline uint64_t ComputePerimeterColorHash(const std::vector<OutlineRgb>& samples, OutlineRgb ringTint) noexcept
    {
        uint64_t h = 0x517CC1B727220A95ULL;
        h = outline_detail::HashMix64(h, static_cast<uint64_t>(samples.size()));

        const uint64_t tintPacked =
            (static_cast<uint64_t>(outline_detail::ClampFloatToByte(ringTint.r)) << 16) |
            (static_cast<uint64_t>(outline_detail::ClampFloatToByte(ringTint.g)) << 8) |
            static_cast<uint64_t>(outline_detail::ClampFloatToByte(ringTint.b));
        h = outline_detail::HashMix64(h, tintPacked);

        // Quantize sampled desktop channels to 6-bit (step of 4/255) to ignore minor dithering jitter
        // while reacting immediately to genuine background color changes.
        for (const OutlineRgb& c : samples)
        {
            const uint64_t qr = static_cast<uint64_t>(outline_detail::ClampFloatToByte(c.r) >> 2);
            const uint64_t qg = static_cast<uint64_t>(outline_detail::ClampFloatToByte(c.g) >> 2);
            const uint64_t qb = static_cast<uint64_t>(outline_detail::ClampFloatToByte(c.b) >> 2);
            h = outline_detail::HashMix64(h, (qr << 12) | (qg << 6) | qb);
        }
        return h;
    }

    inline bool ShouldRefreshOutlineSamples(
        int64_t nowQpc, int64_t lastQpc, int64_t qpcFreq, double thresholdMs = kOutlineRefreshThresholdMs) noexcept
    {
        if (lastQpc <= 0 || qpcFreq <= 0 || nowQpc < lastQpc)
            return true;
        const double elapsedMs = static_cast<double>(nowQpc - lastQpc) * 1000.0 / static_cast<double>(qpcFreq);
        return elapsedMs >= thresholdMs;
    }

    inline void FillPolarOutlineTextureBgra(
        const std::vector<OutlineBgra>& perimeterColors, int texSize, std::vector<uint8_t>& outBgra)
    {
        if (texSize <= 0 || perimeterColors.empty())
        {
            outBgra.clear();
            return;
        }

        const size_t n = perimeterColors.size();
        const size_t pixelCount = static_cast<size_t>(texSize) * static_cast<size_t>(texSize);
        outBgra.resize(pixelCount * 4u);

        auto lerpByte = [](uint8_t a, uint8_t b, uint32_t frac256) noexcept -> uint8_t {
            const uint32_t v = (static_cast<uint32_t>(a) * (256u - frac256) +
                static_cast<uint32_t>(b) * frac256 + 128u) >> 8;
            return static_cast<uint8_t>(v > 255u ? 255u : v);
        };

        if (texSize == kOutlineTextureSize && static_cast<int>(n) == kOutlineSampleCount)
        {
            struct PolarLutEntry
            {
                uint16_t i0;
                uint16_t i1;
                uint16_t frac256;
            };
            static const std::vector<PolarLutEntry> s_lut = []() {
                std::vector<PolarLutEntry> lut(static_cast<size_t>(kOutlineTextureSize) * kOutlineTextureSize);
                const float half = static_cast<float>(kOutlineTextureSize) * 0.5f;
                const float invTwoPiN = static_cast<float>(kOutlineSampleCount) / outline_detail::kOutlineTwoPi;
                for (int y = 0; y < kOutlineTextureSize; ++y)
                {
                    const float dy = (static_cast<float>(y) + 0.5f) - half;
                    for (int x = 0; x < kOutlineTextureSize; ++x)
                    {
                        const float dx = (static_cast<float>(x) + 0.5f) - half;
                        float ang = std::atan2(dy, dx);
                        if (ang < 0.0f)
                            ang += outline_detail::kOutlineTwoPi;
                        const float u = ang * invTwoPiN;
                        const int idx0 = static_cast<int>(std::floor(u)) % kOutlineSampleCount;
                        const int idx1 = (idx0 + 1) % kOutlineSampleCount;
                        const float frac = u - std::floor(u);
                        const uint16_t f256 = static_cast<uint16_t>(
                            (std::clamp)(static_cast<int>(std::lround(frac * 256.0f)), 0, 256));
                        lut[static_cast<size_t>(y) * kOutlineTextureSize + static_cast<size_t>(x)] =
                            PolarLutEntry{ static_cast<uint16_t>(idx0), static_cast<uint16_t>(idx1), f256 };
                    }
                }
                return lut;
            }();

            for (size_t p = 0; p < pixelCount; ++p)
            {
                const PolarLutEntry& e = s_lut[p];
                const OutlineBgra& c0 = perimeterColors[e.i0];
                const OutlineBgra& c1 = perimeterColors[e.i1];
                const size_t off = p * 4u;
                outBgra[off + 0] = lerpByte(c0.b, c1.b, e.frac256);
                outBgra[off + 1] = lerpByte(c0.g, c1.g, e.frac256);
                outBgra[off + 2] = lerpByte(c0.r, c1.r, e.frac256);
                outBgra[off + 3] = lerpByte(c0.a, c1.a, e.frac256);
            }
            return;
        }

        const float half = static_cast<float>(texSize) * 0.5f;
        const float invTwoPiN = static_cast<float>(n) / outline_detail::kOutlineTwoPi;
        for (int y = 0; y < texSize; ++y)
        {
            const float dy = (static_cast<float>(y) + 0.5f) - half;
            for (int x = 0; x < texSize; ++x)
            {
                const float dx = (static_cast<float>(x) + 0.5f) - half;
                float ang = std::atan2(dy, dx);
                if (ang < 0.0f)
                    ang += outline_detail::kOutlineTwoPi;
                const float u = ang * invTwoPiN;
                const size_t idx0 = static_cast<size_t>(std::floor(u)) % n;
                const size_t idx1 = (idx0 + 1u) % n;
                const float frac = u - std::floor(u);
                const uint32_t f256 = static_cast<uint32_t>(
                    (std::clamp)(static_cast<int>(std::lround(frac * 256.0f)), 0, 256));
                const OutlineBgra& c0 = perimeterColors[idx0];
                const OutlineBgra& c1 = perimeterColors[idx1];
                const size_t off = (static_cast<size_t>(y) * static_cast<size_t>(texSize) + static_cast<size_t>(x)) * 4u;
                outBgra[off + 0] = lerpByte(c0.b, c1.b, f256);
                outBgra[off + 1] = lerpByte(c0.g, c1.g, f256);
                outBgra[off + 2] = lerpByte(c0.r, c1.r, f256);
                outBgra[off + 3] = lerpByte(c0.a, c1.a, f256);
            }
        }
    }
} // namespace winrings
