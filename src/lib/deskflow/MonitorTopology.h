/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-FileCopyrightText: (C) 2026 Deskflow Developers
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

enum class DpiScalingMode
{
  Physical,
  Logical,
  Off
};

struct MonitorInfo
{
  int32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t widthMm = 0, heightMm = 0;
  uint32_t dpiX = 96, dpiY = 96;
  uint16_t scaleMilli = 1000;
  bool isPrimary = false;

  bool operator==(const MonitorInfo &) const = default;
};

struct MonitorTopology
{
  static constexpr size_t maxMonitors = 64;
  static constexpr size_t recordSize = 35;
  static constexpr size_t maxWireSize = 2 + maxMonitors * recordSize;

  std::vector<MonitorInfo> monitors;

  const MonitorInfo *findMonitorAt(int32_t x, int32_t y) const;
  std::pair<double, double> densityAt(int32_t x, int32_t y, DpiScalingMode mode) const;
  std::pair<double, double>
  scaleFrom(std::pair<double, double> source, int32_t x, int32_t y, DpiScalingMode mode) const;
  std::string serialize() const;
  static std::optional<MonitorTopology> deserialize(std::string_view data);
};

DpiScalingMode dpiScalingMode();
int32_t scaleMouseDelta(int32_t delta, double scale, double &remainder);
