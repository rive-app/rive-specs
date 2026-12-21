#ifndef _RIVE_CLI_FRAME_STATS_HPP_
#define _RIVE_CLI_FRAME_STATS_HPP_

#include <algorithm>
#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace rive::cli
{
// What a run of frames drawn back to back cost, a number a frame.
struct MeasuredFrames
{
  std::vector<double> advanceMs;
  std::vector<double> renderMs;
  // GPU time by pass label, where the backend times passes.
  std::vector<std::map<std::string, double>> gpuMs;
};

struct Spread
{
  double mean = 0;
  double p10 = 0;
  double p50 = 0;
  double p95 = 0;
  double max = 0;
  size_t count = 0;
};

inline Spread spreadOf(std::vector<double> values)
{
  Spread spread;
  spread.count = values.size();
  if (values.empty())
  {
    return spread;
  }
  std::sort(values.begin(), values.end());
  auto at = [&values](double p) {
    return values[(size_t)(p * (double)(values.size() - 1))];
  };
  double sum = 0;
  for (double value : values)
  {
    sum += value;
  }
  spread.mean = sum / (double)values.size();
  spread.p10 = at(0.1);
  spread.p50 = at(0.5);
  spread.p95 = at(0.95);
  spread.max = values.back();
  return spread;
}

// Each pass label's GPU time over the frames it ran in, costliest first.
inline std::vector<std::pair<std::string, Spread>> gpuPassSpreads(
    const std::vector<std::map<std::string, double>>& frames)
{
  std::map<std::string, std::vector<double>> byPass;
  for (const auto& frame : frames)
  {
    for (const auto& pass : frame)
    {
      byPass[pass.first].push_back(pass.second);
    }
  }
  std::vector<std::pair<std::string, Spread>> spreads;
  for (auto& pass : byPass)
  {
    spreads.emplace_back(pass.first, spreadOf(std::move(pass.second)));
  }
  std::stable_sort(
      spreads.begin(),
      spreads.end(),
      [](const auto& a, const auto& b) { return a.second.p50 > b.second.p50; });
  return spreads;
}
} // namespace rive::cli

#endif
