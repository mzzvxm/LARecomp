#pragma once

#include <tuple>

#include <vulkan/vulkan_core.h>

namespace mcla::gpu::xess {

// The writable chain belongs to one create call. Preserve Plume's feature values
// and keep vendor-owned nodes away from a downstream layer that may patch them.
class VulkanFeatures {
 public:
  bool Copy(const void* source) {
    for (auto* node = static_cast<const VkBaseInStructure*>(source); node; node = node->pNext) {
      if (node->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 && !has_core) {
        core.features = reinterpret_cast<const VkPhysicalDeviceFeatures2*>(node)->features;
        has_core = true;
      } else if (!std::apply([&](auto&... slots) { return (CopyNode(slots, *node) || ...); }, slots_)) {
        refused_type = node->sType;
        return false;
      }
    }
    MergePromotedFeatures();
    void** tail = &core.pNext;
    std::apply([&](auto&... slots) { (Link(slots, tail), ...); }, slots_);
    return true;
  }

  VkPhysicalDeviceFeatures2 core{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
  VkStructureType refused_type = VK_STRUCTURE_TYPE_MAX_ENUM;
  bool has_core = false;

 private:
  template <typename T, VkStructureType Type>
  struct Slot {
    T value{};
  };

  template <typename T, VkStructureType Type>
  static bool CopyNode(Slot<T, Type>& slot, const VkBaseInStructure& node) {
    if (node.sType != Type || slot.value.sType == Type) return false;
    slot.value = *reinterpret_cast<const T*>(&node);
    slot.value.pNext = nullptr;
    return true;
  }

  template <typename T, VkStructureType Type>
  static void Link(Slot<T, Type>& slot, void**& tail) {
    if (slot.value.sType != Type) return;
    *tail = &slot.value;
    tail = &slot.value.pNext;
  }

  template <typename T, VkStructureType Type, typename Aggregate, typename Transfer>
  void Merge(Aggregate& combined, Transfer transfer) {
    auto& individual = std::get<Slot<T, Type>>(slots_).value;
    if (individual.sType != Type) return;
    transfer(combined, individual);
    individual = {};
  }

  void MergePromotedFeatures() {
    using enum VkStructureType;
#define XESS_MERGE_BIT(field) combined.field |= individual.field
    auto& v11 = std::get<Slot<VkPhysicalDeviceVulkan11Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES>>(slots_).value;
    if (v11.sType) {
      Merge<VkPhysicalDevice16BitStorageFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES>(v11,
          [](auto& combined, const auto& individual) {
            XESS_MERGE_BIT(storageBuffer16BitAccess);
            XESS_MERGE_BIT(uniformAndStorageBuffer16BitAccess);
            XESS_MERGE_BIT(storagePushConstant16);
            XESS_MERGE_BIT(storageInputOutput16);
          });
    }
    auto& v12 = std::get<Slot<VkPhysicalDeviceVulkan12Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES>>(slots_).value;
    if (v12.sType) {
      Merge<VkPhysicalDeviceDescriptorIndexingFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES>(v12,
          [](auto& combined, const auto& individual) {
            combined.descriptorIndexing = VK_TRUE;
            XESS_MERGE_BIT(shaderInputAttachmentArrayDynamicIndexing);
            XESS_MERGE_BIT(shaderUniformTexelBufferArrayDynamicIndexing);
            XESS_MERGE_BIT(shaderStorageTexelBufferArrayDynamicIndexing);
            XESS_MERGE_BIT(shaderUniformBufferArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderSampledImageArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderStorageBufferArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderStorageImageArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderInputAttachmentArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderUniformTexelBufferArrayNonUniformIndexing);
            XESS_MERGE_BIT(shaderStorageTexelBufferArrayNonUniformIndexing);
            XESS_MERGE_BIT(descriptorBindingUniformBufferUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingSampledImageUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingStorageImageUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingStorageBufferUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingUniformTexelBufferUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingStorageTexelBufferUpdateAfterBind);
            XESS_MERGE_BIT(descriptorBindingUpdateUnusedWhilePending);
            XESS_MERGE_BIT(descriptorBindingPartiallyBound);
            XESS_MERGE_BIT(descriptorBindingVariableDescriptorCount);
            XESS_MERGE_BIT(runtimeDescriptorArray);
          });
      Merge<VkPhysicalDeviceScalarBlockLayoutFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES>(v12,
          [](auto& combined, const auto& individual) { XESS_MERGE_BIT(scalarBlockLayout); });
      Merge<VkPhysicalDeviceTimelineSemaphoreFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES>(v12,
          [](auto& combined, const auto& individual) { XESS_MERGE_BIT(timelineSemaphore); });
      Merge<VkPhysicalDeviceBufferDeviceAddressFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES>(v12,
          [](auto& combined, const auto& individual) {
            XESS_MERGE_BIT(bufferDeviceAddress);
            XESS_MERGE_BIT(bufferDeviceAddressCaptureReplay);
            XESS_MERGE_BIT(bufferDeviceAddressMultiDevice);
          });
      Merge<VkPhysicalDeviceShaderFloat16Int8Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES>(v12,
          [](auto& combined, const auto& individual) {
            XESS_MERGE_BIT(shaderFloat16);
            XESS_MERGE_BIT(shaderInt8);
          });
    }
    auto& v13 = std::get<Slot<VkPhysicalDeviceVulkan13Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES>>(slots_).value;
    if (v13.sType) {
      Merge<VkPhysicalDevicePrivateDataFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES>(v13,
          [](auto& combined, const auto& individual) { XESS_MERGE_BIT(privateData); });
      Merge<VkPhysicalDeviceShaderIntegerDotProductFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES>(v13,
          [](auto& combined, const auto& individual) { XESS_MERGE_BIT(shaderIntegerDotProduct); });
      Merge<VkPhysicalDeviceSubgroupSizeControlFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES>(v13,
          [](auto& combined, const auto& individual) {
            XESS_MERGE_BIT(subgroupSizeControl);
            XESS_MERGE_BIT(computeFullSubgroups);
          });
    }
#undef XESS_MERGE_BIT
  }

  std::tuple<
      Slot<VkPhysicalDeviceDescriptorIndexingFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES>,
      Slot<VkPhysicalDeviceScalarBlockLayoutFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SCALAR_BLOCK_LAYOUT_FEATURES>,
      Slot<VkPhysicalDevicePresentIdFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR>,
      Slot<VkPhysicalDevicePresentWaitFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR>,
      Slot<VkPhysicalDeviceTimelineSemaphoreFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TIMELINE_SEMAPHORE_FEATURES>,
      Slot<VkPhysicalDeviceAntiLagFeaturesAMD, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ANTI_LAG_FEATURES_AMD>,
      Slot<VkPhysicalDeviceRobustness2FeaturesEXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ROBUSTNESS_2_FEATURES_EXT>,
      Slot<VkPhysicalDeviceBufferDeviceAddressFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES>,
      Slot<VkPhysicalDeviceRayTracingPipelineFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR>,
      Slot<VkPhysicalDeviceRayQueryFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR>,
      Slot<VkPhysicalDeviceAccelerationStructureFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR>,
      Slot<VkPhysicalDeviceShaderFloat16Int8Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT16_INT8_FEATURES>,
      Slot<VkPhysicalDevice16BitStorageFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES>,
      Slot<VkPhysicalDeviceSubgroupSizeControlFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SUBGROUP_SIZE_CONTROL_FEATURES>,
      Slot<VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR>,
      Slot<VkPhysicalDeviceFaultFeaturesEXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FAULT_FEATURES_EXT>,
      Slot<VkPhysicalDevicePrivateDataFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRIVATE_DATA_FEATURES>,
      Slot<VkPhysicalDeviceMutableDescriptorTypeFeaturesEXT, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MUTABLE_DESCRIPTOR_TYPE_FEATURES_EXT>,
      Slot<VkPhysicalDeviceShaderIntegerDotProductFeatures, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_INTEGER_DOT_PRODUCT_FEATURES>,
      Slot<VkPhysicalDeviceVulkan11Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES>,
      Slot<VkPhysicalDeviceVulkan12Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES>,
      Slot<VkPhysicalDeviceVulkan13Features, VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES>> slots_;
};

}  // namespace mcla::gpu::xess
