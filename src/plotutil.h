#pragma once
// Shared layout and helpers so the spectrum and waterfall line up column-for-column.
#include <QColor>
#include <QString>
#include <algorithm>
#include <array>
#include <cmath>

namespace plot {

constexpr int kLeftMargin = 60;   // room for dB / time labels
constexpr int kRightMargin = 14;

// Google "Turbo" colormap (polynomial approximation).
inline std::array<QRgb, 256> turboLut()
{
    std::array<QRgb, 256> lut{};
    for (int i = 0; i < 256; ++i) {
        const double x = i / 255.0;
        auto ch = [](double v) { return int(std::clamp(v, 0.0, 1.0) * 255.0 + 0.5); };
        const double r = 0.13572138 + x * (4.61539260 + x * (-42.66032258 + x * (132.13108234 + x * (-152.94239396 + x * 59.28637943))));
        const double g = 0.09140261 + x * (2.19418839 + x * (4.84296658 + x * (-14.18503333 + x * (4.27729857 + x * 2.82956604))));
        const double b = 0.10667330 + x * (12.64194608 + x * (-60.58204836 + x * (110.36276771 + x * (-89.90310912 + x * 27.34824973))));
        lut[size_t(i)] = qRgb(ch(r), ch(g), ch(b));
    }
    return lut;
}

// 1, 2 or 5 times a power of ten, at least `rough`.
inline double niceStep(double rough)
{
    if (!(rough > 0)) return 1.0;
    const double mag = std::pow(10.0, std::floor(std::log10(rough)));
    const double n = rough / mag;
    return (n <= 1.0 ? 1.0 : n <= 2.0 ? 2.0 : n <= 5.0 ? 5.0 : 10.0) * mag;
}

// Decimal places needed to print multiples of stepHz in MHz.
inline int mhzDecimals(double stepHz)
{
    const double mhz = stepHz / 1e6;
    if (mhz >= 1.0) return 0;
    return std::min(6, int(std::ceil(-std::log10(mhz) - 1e-9)));
}

inline QString formatMHz(double hz, int decimals) { return QString::number(hz / 1e6, 'f', decimals); }

// Map n bins onto w pixel columns, taking the max of every bin a column touches so narrow
// signals never disappear when zoomed out.
inline void resampleMax(const float* src, int n, float* dst, int w)
{
    if (n <= 0 || w <= 0) return;
    for (int x = 0; x < w; ++x) {
        const double a = double(x) * n / w, b = double(x + 1) * n / w;
        const int j0 = std::clamp(int(std::floor(a)), 0, n - 1);
        const int j1 = std::clamp(int(std::ceil(b)) - 1, j0, n - 1);
        float m = src[j0];
        for (int j = j0 + 1; j <= j1; ++j) m = std::max(m, src[j]);
        dst[x] = m;
    }
}

} // namespace plot
