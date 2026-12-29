#pragma once

#include <imgui.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <limits>
#include <span>
#include <vector>

namespace position_chart {
struct Sample {
  std::uint32_t tick;
  std::array<float, 3> value;
};
constexpr int capacity = 240;
using History = std::deque<Sample>;

inline void Record(History &history, Sample sample) {
  if (!history.empty() && sample.tick < history.back().tick) history.clear();
  if (!history.empty() && sample.tick == history.back().tick) history.back() = sample;
  else history.push_back(sample);
  if (history.size() > capacity) history.pop_front();
}

struct Range {
  double low = 0, high = 1;
  bool Valid() const {
    return std::isfinite(high - low) && high > low;
  }
};

inline Range Fit(std::span<const Sample> samples, const std::array<bool, 3> &visible) {
  double low = std::numeric_limits<double>::infinity(), high = -low;
  for (const auto &sample : samples) {
    for (int axis = 0; axis < 3; ++axis) {
      const double value = sample.value[axis];
      if (!visible[axis] || !std::isfinite(value)) continue;
      low = std::min(low, value);
      high = std::max(high, value);
    }
  }
  if (low > high) return {};
  const double padding = high == low ? std::max(0.001, std::abs(low) * 1e-6)
                                     : std::max(1e-7, (high - low) * 0.08);
  return {low - padding, high + padding};
}

inline double TickFraction(std::uint32_t tick, std::uint32_t first, std::uint32_t last) {
  return last == first ? 0.5 : double(tick - first) / double(last - first);
}

struct Chart {
  static constexpr const char *names[] = {"X", "Y", "Z"};
  static constexpr ImU32 colors[] = {IM_COL32(255, 106, 105, 255), IM_COL32(96, 225, 147, 255),
                                     IM_COL32(103, 173, 255, 255)};
  std::array<bool, 3> visible{true, true, true};
  bool automatic = true, paused = false, fast = false;
  int count = capacity;
  Range range;
  std::vector<Sample> buffer;

  void Draw(const History &live) {
    if (!paused) buffer.assign(live.begin(), live.end());
    if (buffer.empty()) {
      ImGui::TextDisabled("Waiting for position samples...");
      return;
    }
    for (int i = 0; i < 3; ++i) {
      ImGui::PushStyleColor(ImGuiCol_Text, colors[i]);
      ImGui::PushStyleColor(ImGuiCol_CheckMark, colors[i]);
      ImGui::Checkbox(names[i], &visible[i]);
      ImGui::PopStyleColor(2);
      ImGui::SameLine();
    }
    if (ImGui::Button(paused ? "Resume" : "Pause")) paused = !paused;
    ImGui::SameLine();
    ImGui::Checkbox("Fast sampling", &fast);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Request match snapshots up to once per 16 ms while live.");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    ImGui::SliderInt("Samples", &count, 2, capacity, "%d", ImGuiSliderFlags_AlwaysClamp);
    const auto samples = std::span<const Sample>(buffer).last(std::min(buffer.size(), std::size_t(count)));
    ImGui::SameLine();
    ImGui::TextDisabled("%zu points  |  %u ticks", samples.size(), samples.back().tick - samples.front().tick);
    if (!visible[0] && !visible[1] && !visible[2]) {
      ImGui::TextDisabled("Select X, Y or Z to display a curve.");
      return;
    }
    ImGui::Checkbox("Auto Y", &automatic);
    if (automatic) range = Fit(samples, visible);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::InputDouble("Min", &range.low, 0, 0, "%.9g")) automatic = false;
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 7);
    if (ImGui::InputDouble("Max", &range.high, 0, 0, "%.9g")) automatic = false;
    if (!range.Valid()) {
      ImGui::TextColored(ImVec4(1, .65f, .3f, 1), "Enter finite bounds with Min < Max, or enable Auto Y.");
      return;
    }
    Plot(samples);
  }

  void Plot(std::span<const Sample> samples) const {
    const auto first = samples.front().tick, last = samples.back().tick;
    const auto origin = ImGui::GetCursorScreenPos();
    const auto size = ImGui::GetContentRegionAvail();
    const float font = ImGui::GetTextLineHeight();
    const ImVec2 a(origin.x + ImGui::CalcTextSize("-000.00000000").x + 10, origin.y + font * .6f);
    const ImVec2 b(origin.x + size.x - 6, origin.y + size.y - font * 1.6f);
    if (b.x - a.x < 8 * font || b.y - a.y < 5 * font) {
      ImGui::TextDisabled("Enlarge the window to view the plot.");
      return;
    }
    ImGui::InvisibleButton("##xyz_plot", size);
    ImDrawList *draw = ImGui::GetWindowDrawList();
    const auto label = ImGui::GetColorU32(ImGuiCol_TextDisabled);
    const auto grid = IM_COL32(100, 120, 145, 95);
    draw->AddRectFilled(a, b, IM_COL32(13, 18, 25, 220), 4.0f);
    const double span = range.high - range.low;
    const int decimals = std::clamp(2 - int(std::floor(std::log10(span))), 2, 9);
    char text[64];
    for (int i = 0; i <= 4; ++i) {
      float y = a.y + (b.y - a.y) * i / 4;
      draw->AddLine({a.x, y}, {b.x, y}, grid);
      const double value = range.high - span * (i / 4.0);
      std::snprintf(text, sizeof(text), "%.*f", decimals, value);
      if (ImGui::CalcTextSize(text).x > a.x - origin.x - 6)
        std::snprintf(text, sizeof(text), "%.5g", value);
      draw->AddText({a.x - ImGui::CalcTextSize(text).x - 6, y - font * .5f}, label, text);
    }
    const auto xOf = [&](std::uint32_t tick) {
      return a.x + float(TickFraction(tick, first, last)) * (b.x - a.x);
    };
    const int divisions = int(std::min(last - first, (b.x - a.x > 24 * font) ? 4u : 1u));
    for (int i = 0; i <= divisions; ++i) {
      auto tick = first + std::uint32_t(std::uint64_t(last - first) * i / std::max(1, divisions));
      const float x = xOf(tick);
      draw->AddLine({x, a.y}, {x, b.y}, grid);
      std::snprintf(text, sizeof(text), "%u", tick);
      const float width = ImGui::CalcTextSize(text).x;
      draw->AddText({std::clamp(x - width / 2, a.x, std::max(a.x, b.x - width)), b.y + 4}, label, text);
    }
    const auto yOf = [&](double v) { return b.y - float((v - range.low) / span) * (b.y - a.y); };
    const ImVec2 mouse = ImGui::GetMousePos();
    const bool hover = ImGui::IsItemHovered() && ImGui::IsMouseHoveringRect(a, b);
    std::size_t nearest = 0;
    draw->PushClipRect(a, b, true);
    for (std::size_t i = 0; i < samples.size(); ++i) {
      const float x = xOf(samples[i].tick);
      if (hover && std::abs(x - mouse.x) < std::abs(xOf(samples[nearest].tick) - mouse.x)) nearest = i;
      for (int axis = 0; axis < 3; ++axis) {
        const double v = samples[i].value[axis];
        if (!visible[axis] || !std::isfinite(v)) continue;
        if (v >= range.low && v <= range.high)
          draw->AddCircleFilled({x, yOf(v)}, samples.size() < 80 ? 2.5f : 1.5f, colors[axis]);
        if (!i) continue;
        const double prev = samples[i-1].value[axis];
        if (!std::isfinite(prev) || std::max(prev, v) < range.low || std::min(prev, v) > range.high) continue;
        // Intersect with the visible range before converting to screen coordinates.
        const float x0 = xOf(samples[i-1].tick);
        const auto clipped = [&](double value, float originalX) {
          const double c = std::clamp(value, range.low, range.high);
          return ImVec2(c == value ? originalX : x0 + (x - x0) * float((c - prev) / (v - prev)), yOf(c));
        };
        draw->AddLine(clipped(prev, x0), clipped(v, x), colors[axis], 1.8f);
      }
    }
    draw->PopClipRect();
    if (hover) {
      const auto &sample = samples[nearest];
      const float x = xOf(sample.tick);
      draw->AddLine({x, a.y}, {x, b.y}, IM_COL32(230, 235, 250, 175));
      if (!ImGui::BeginTooltip()) return;
      ImGui::Text("Tick %u", sample.tick);
      if (nearest) {
        ImGui::SameLine();
        ImGui::TextDisabled("(+%u ticks)", sample.tick - samples[nearest-1].tick);
      }
      for (int axis = 0; axis < 3; ++axis) {
        if (!visible[axis]) continue;
        const double v = sample.value[axis];
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(colors[axis]), "%s  %.8f", names[axis], v);
        if (nearest) {
          ImGui::SameLine();
          ImGui::TextDisabled("change %+.8f", v - samples[nearest-1].value[axis]);
        }
      }
      ImGui::EndTooltip();
    }
  }
};
} // namespace position_chart
