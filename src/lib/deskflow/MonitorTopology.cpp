/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "deskflow/MonitorTopology.h"

#include <QtEndian>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace {
constexpr uint8_t wireVersion = 1;

bool valid(const MonitorInfo &m)
{
  return m.width > 0 && m.height > 0 && m.scaleMilli != 0 && m.dpiX != 0 && m.dpiY != 0 &&
         int64_t(m.x) + m.width - 1 <= INT32_MAX && int64_t(m.y) + m.height - 1 <= INT32_MAX;
}
} // namespace

DpiScalingMode dpiScalingMode()
{
  if (const char *value = std::getenv("DESKFLOW_DPI_SCALING_MODE")) {
    if (std::string_view(value) == "off") {
      return DpiScalingMode::Off;
    }
    if (std::string_view(value) == "logical") {
      return DpiScalingMode::Logical;
    }
  }
  return DpiScalingMode::Physical;
}

const MonitorInfo *MonitorTopology::findMonitorAt(int32_t x, int32_t y) const
{
  const MonitorInfo *nearest = nullptr;
  double best = std::numeric_limits<double>::infinity();
  for (const auto &m : monitors) {
    if (m.width <= 0 || m.height <= 0) {
      continue;
    }
    const double dx = x - std::clamp<int64_t>(x, m.x, int64_t(m.x) + m.width - 1);
    const double dy = y - std::clamp<int64_t>(y, m.y, int64_t(m.y) + m.height - 1);
    const auto distance = dx * dx + dy * dy;
    if (distance == 0) {
      return &m;
    }
    if (distance < best) {
      best = distance;
      nearest = &m;
    }
  }
  return nearest;
}

std::pair<double, double> MonitorTopology::densityAt(int32_t x, int32_t y, DpiScalingMode mode) const
{
  const auto *m = findMonitorAt(x, y);
  if (!m || mode == DpiScalingMode::Off) {
    return {1., 1.};
  }
  if (mode == DpiScalingMode::Logical) {
    const double scale = m->scaleMilli ? m->scaleMilli / 1000. : 1.;
    return {scale, scale};
  }

  if (m->widthMm >= 100 && m->widthMm <= 3000 && m->heightMm >= 60 && m->heightMm <= 2000) {
    const double dx = double(m->width) / m->widthMm;
    const double dy = double(m->height) / m->heightMm;
    if (dx >= 0.5 && dx <= 40. && dy >= 0.5 && dy <= 40.) {
      return {dx, dy};
    }
  }
  return {(m->dpiX ? m->dpiX : 96) / 25.4, (m->dpiY ? m->dpiY : 96) / 25.4};
}

std::pair<double, double>
MonitorTopology::scaleFrom(std::pair<double, double> source, int32_t x, int32_t y, DpiScalingMode mode) const
{
  if (source.first <= 0 || source.second <= 0 || monitors.empty() || mode == DpiScalingMode::Off) {
    return {1., 1.};
  }
  const auto [dx, dy] = densityAt(x, y, mode);
  return {std::clamp(dx / source.first, 0.1, 10.), std::clamp(dy / source.second, 0.1, 10.)};
}

std::string MonitorTopology::serialize() const
{
  if (monitors.size() > maxMonitors) {
    return {};
  }
  // Version, count, then fixed-size records in declaration order, without padding.
  std::string data(2 + monitors.size() * recordSize, '\0');
  data[0] = wireVersion;
  data[1] = static_cast<char>(monitors.size());
  auto *out = data.data() + 2;
  auto put = [&out](auto value) {
    qToBigEndian(value, out);
    out += sizeof(value);
  };
  for (const auto &m : monitors) {
    if (!valid(m)) {
      return {};
    }
    put(m.x);
    put(m.y);
    put(m.width);
    put(m.height);
    put(m.widthMm);
    put(m.heightMm);
    put(m.dpiX);
    put(m.dpiY);
    put(m.scaleMilli);
    *out++ = m.isPrimary;
  }
  return data;
}

std::optional<MonitorTopology> MonitorTopology::deserialize(std::string_view data)
{
  if (data.size() < 2 || data[0] != wireVersion) {
    return std::nullopt;
  }
  const auto count = static_cast<uint8_t>(data[1]);
  if (count > maxMonitors || data.size() != 2 + count * recordSize) {
    return std::nullopt;
  }
  const auto *in = data.data() + 2;
  auto read = [&in]<typename T>(T &value) {
    value = qFromBigEndian<T>(in);
    in += sizeof(T);
  };
  MonitorTopology result;
  result.monitors.resize(count);
  for (auto &m : result.monitors) {
    read(m.x);
    read(m.y);
    read(m.width);
    read(m.height);
    read(m.widthMm);
    read(m.heightMm);
    read(m.dpiX);
    read(m.dpiY);
    read(m.scaleMilli);
    if (!valid(m) || static_cast<uint8_t>(*in) > 1) {
      return std::nullopt;
    }
    m.isPrimary = *in++ != 0;
  }
  return result;
}

int32_t scaleMouseDelta(int32_t delta, double scale, double &remainder)
{
  remainder += delta * scale;
  const auto whole = std::trunc(remainder);
  remainder -= whole;
  // Leave headroom for adding the delta to the current screen coordinate.
  return static_cast<int32_t>(std::clamp(whole, -1.e9, 1.e9));
}
