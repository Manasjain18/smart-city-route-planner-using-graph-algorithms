#include "router/geo.hpp"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace router {

double great_circle_m(Coordinate a, Coordinate b) noexcept {
    constexpr double kEarthRadiusM = 6'371'008.8;
    constexpr double kRadiansPerUnit = 1e-7 * std::numbers::pi / 180.0;
    const double lat_a = a.lat_e7 * kRadiansPerUnit;
    const double lat_b = b.lat_e7 * kRadiansPerUnit;
    const double sin_lat = std::sin((lat_b - lat_a) / 2);
    const double sin_lon =
        std::sin((static_cast<double>(b.lon_e7) - a.lon_e7) * kRadiansPerUnit / 2);
    const double h = sin_lat * sin_lat + std::cos(lat_a) * std::cos(lat_b) * sin_lon * sin_lon;
    return 2 * kEarthRadiusM * std::asin(std::min(1.0, std::sqrt(h)));
}

}  // namespace router
