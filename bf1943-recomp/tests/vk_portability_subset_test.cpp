// Standalone: c++ -std=c++17 -Ithirdparty/xenia/src -I<Vulkan SDK>/Include tests/vk_portability_subset_test.cpp
#include "xenia/ui/vulkan/vulkan_portability_subset.h"
#include <cstddef>
#include <cassert>
using namespace xe::ui::vulkan;
static_assert(kPortabilitySubsetFeaturesType == static_cast<VkStructureType>(1000163000));
static_assert(sizeof(PortabilitySubsetFeatures)==80);
static_assert(offsetof(PortabilitySubsetFeatures,pNext)==8);
static_assert(offsetof(PortabilitySubsetFeatures,constantAlphaColorBlendFactors)==16);
static_assert(offsetof(PortabilitySubsetFeatures,triangleFans)==68);
static_assert(offsetof(PortabilitySubsetFeatures,vertexAttributeAccessBeyondStride)==72);
#ifdef VK_KHR_portability_subset
#include <type_traits>
static_assert(std::is_same_v<PortabilitySubsetFeatures,VkPhysicalDevicePortabilitySubsetFeaturesKHR>);
#endif
template<typename T,VkStructureType Type> struct Features { T supported={Type}; T enabled={Type}; void Link(VkPhysicalDeviceFeatures2& s, VkDeviceCreateInfo& e){supported.pNext=s.pNext;s.pNext=&supported;enabled.pNext=const_cast<void*>(e.pNext);e.pNext=&enabled;} };
int main(){Features<PortabilitySubsetFeatures,kPortabilitySubsetFeaturesType> f;VkPhysicalDeviceFeatures2 s{};VkDeviceCreateInfo e{};f.Link(s,e);f.supported.triangleFans=VK_TRUE;f.enabled.triangleFans=f.supported.triangleFans;assert(s.pNext==&f.supported&&e.pNext==&f.enabled&&f.enabled.triangleFans==VK_TRUE);}
