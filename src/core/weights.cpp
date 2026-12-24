// SPDX-License-Identifier: MPL-2.0
// Copyright (c) 2026 The Pausewand authors

#include "core/weights.hpp"

#include <cmath>
#include <numeric>

namespace xm {

std::vector<double> reweigh(const std::vector<double>& chances, double factor, const std::vector<double>& seeds)
{
    const double total = std::accumulate(chances.begin(), chances.end(), 0.0);
    if (total <= 0)
        return chances;
    std::vector<double> out(chances.size(), 0.0);
    std::vector<bool> seeded(chances.size(), false);
    double seededMass = 0;
    for (std::size_t rank = 0; rank < chances.size(); ++rank)
        if (chances[rank] <= 0 && rank < seeds.size() && seeds[rank] > 0) {
            out[rank] = seeds[rank] * total;
            seeded[rank] = true;
            seededMass += out[rank];
        }
    if (seededMass > total * kMostSeeded) {
        const double scale = total * kMostSeeded / seededMass;
        for (std::size_t rank = 0; rank < out.size(); ++rank)
            if (seeded[rank])
                out[rank] *= scale;
        seededMass = total * kMostSeeded;
    }
    double weightSum = 0;
    std::vector<double> weight(chances.size(), 0.0);
    for (std::size_t rank = 0; rank < chances.size(); ++rank)
        if (chances[rank] > 0)
            weightSum += weight[rank] = chances[rank] * std::pow(factor, static_cast<double>(rank));
    if (weightSum <= 0)
        return chances;
    for (std::size_t rank = 0; rank < chances.size(); ++rank)
        if (!seeded[rank])
            out[rank] = weight[rank] / weightSum * (total - seededMass);
    return out;
}

} // namespace xm
