#include "metal_auto_hardware.h"

#include <CoreFoundation/CoreFoundation.h>
#include <IOKit/IOKitLib.h>
#include <plume_metal.h>

namespace mcla::gpu {

MetalAutoHardware ReadMetalAutoHardware(plume::RenderDevice* device) {
  MetalAutoHardware result;
  auto* metal = dynamic_cast<plume::MetalDevice*>(device);
  if (!metal || !metal->mtl) return result;
  result.name = device->getDescription().name;
  if (const uint32_t generation = MetalGenerationFromName(result.name)) {
    result.generation = generation;
    result.assumed_generation = false;
  } else if (metal->mtl->supportsFamily(MTL::GPUFamilyApple9)) {
    // M3 and M4 both report Apple9; use the M4 fallback for that family.
    result.family_generation = true;
    result.assumed_generation = false;
  } else if (metal->mtl->supportsFamily(MTL::GPUFamilyApple8)) {
    result.generation = 2;
    result.family_generation = true;
    result.assumed_generation = false;
  } else if (metal->mtl->supportsFamily(MTL::GPUFamilyApple7)) {
    result.generation = 1;
    result.family_generation = true;
    result.assumed_generation = false;
  }

  io_iterator_t matches = IO_OBJECT_NULL;
  const uint64_t wanted = metal->mtl->registryID();
  if (wanted && IOServiceGetMatchingServices(kIOMainPortDefault,
        IOServiceMatching("AGXAccelerator"), &matches) == KERN_SUCCESS) {
    io_registry_entry_t entry;
    while ((entry = IOIteratorNext(matches)) != IO_OBJECT_NULL) {
      uint64_t id = 0;
      if (IORegistryEntryGetRegistryEntryID(entry, &id) == KERN_SUCCESS && id == wanted) {
        CFTypeRef value = IORegistryEntryCreateCFProperty(entry, CFSTR("gpu-core-count"),
                                                           kCFAllocatorDefault, 0);
        int32_t count = 0;
        if (value && CFGetTypeID(value) == CFNumberGetTypeID() &&
            CFNumberGetValue(static_cast<CFNumberRef>(value), kCFNumberSInt32Type, &count) && count > 0) {
          result.cores = uint32_t(count);
          result.assumed_cores = false;
        }
        if (value) CFRelease(value);
      }
      IOObjectRelease(entry);
    }
    IOObjectRelease(matches);
  }
  return result;
}

}  // namespace mcla::gpu
