#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>
namespace camera_capture
{
struct Candidate
{
  std::uintptr_t block = 0;
  std::uint32_t groupSize = 0;
  std::array<float, 16> projection = {};
  std::array<float, 16> view = {};
  std::array<float, 16> world = {};
};
void CaptureFirstPose();
void CaptureSecondPose();
void Clear();
bool Capturing();
std::string Status();
void Shutdown();
std::vector<Candidate> Snapshot();
} // namespace camera_capture
