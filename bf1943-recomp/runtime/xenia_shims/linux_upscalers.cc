// Linux without NVIDIA's DLSS SDK (tools/fetch_dlss.py; game/linux's CMake
// defines BF_LINUX_DLSS and builds bf_fsr3.cc and bf_dlss.cc when it is there):
// no FSR 3 or DLSS, the presenter's FSR 1 / CAS / bilinear output is used.
// (FSR 3 itself is Windows-only either way: AMD's library is a DLL.)
#if !defined(_WIN32) && !defined(BF_LINUX_DLSS) && __has_include("xenia/gpu/vulkan/bf_dlss.h")
#include "xenia/gpu/vulkan/bf_dlss.h"
#include "xenia/gpu/vulkan/bf_fsr3.h"

namespace xe::gpu {
namespace bffsr {
bool Available() { return false; }
VkImageView Record(vulkan::VulkanCommandProcessor&, VkImageView final_view, uint32_t&, uint32_t&) {
  return final_view;
}
bool Dispatch(const ui::vulkan::VulkanDevice*, VkCommandBuffer, const Frame&) { return false; }
void Jitter(uint32_t, uint32_t, uint32_t, float& x, float& y) { x = y = 0.0f; }
void Shutdown() {}
}  // namespace bffsr
namespace bfdlss {
void Prepare() {}
bool Available(const ui::vulkan::VulkanDevice*) { return false; }
bool Evaluate(const ui::vulkan::VulkanDevice*, VkCommandBuffer, const bffsr::Frame&) { return false; }
void Jitter(uint32_t, uint32_t, uint32_t, float& x, float& y) { x = y = 0.0f; }
void Shutdown(const ui::vulkan::VulkanDevice*) {}
}  // namespace bfdlss
}  // namespace xe::gpu
#endif  // !_WIN32 && !BF_LINUX_DLSS && bf_dlss.h
