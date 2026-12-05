// The 1x1 stand-in images sampled where a texture has no usable image (nvn_pipeline.h). Split from nvn_pipeline.cpp
// (700-line rule).
#include <cstdlib>
#include <cstring>
#include <map>

#include "nvn_pipeline.h"

namespace nx::nvn {

using namespace nx::vk;

std::map<VkImageViewType, GpuImage>& dummies() {
    static std::map<VkImageViewType, GpuImage> d;
    return d;
}

bool dummy_ready(const ImageShape& shape) {
    auto it = dummies().find(view_type(shape));
    return it != dummies().end() && it->second.image;
}

VkImageView dummy_view(VkCommandBuffer cb, const ImageShape& shape) {
    VkImageViewType type = view_type(shape);
    auto& d = dummies()[type];
    if (d.image) return d.view;
    bool cube = type == VK_IMAGE_VIEW_TYPE_CUBE || type == VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.flags = cube ? VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT : 0;
    ci.imageType = type == VK_IMAGE_VIEW_TYPE_3D ? VK_IMAGE_TYPE_3D
                   : (type == VK_IMAGE_VIEW_TYPE_1D || type == VK_IMAGE_VIEW_TYPE_1D_ARRAY) ? VK_IMAGE_TYPE_1D
                                                                                            : VK_IMAGE_TYPE_2D;
    ci.format = shape.depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent = {1, 1, 1};
    ci.mipLevels = 1;
    ci.arrayLayers = cube ? 6 : 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    p_vkCreateImage(vk_device(), &ci, nullptr, &d.image);
    VkMemoryRequirements req{};
    p_vkGetImageMemoryRequirements(vk_device(), d.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize = req.size;
    ai.memoryTypeIndex = memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    p_vkAllocateMemory(vk_device(), &ai, nullptr, &d.memory);
    p_vkBindImageMemory(vk_device(), d.image, d.memory, 0);
    d.format = ci.format;
    d.aspect = shape.depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;
    d.layers = ci.arrayLayers;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = d.image;
    vi.viewType = type;
    vi.format = ci.format;
    vi.subresourceRange = {d.aspect, 0, 1, 0, ci.arrayLayers};
    p_vkCreateImageView(vk_device(), &vi, nullptr, &d.view);
    transition(cb, d, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkImageSubresourceRange r{d.aspect, 0, 1, 0, ci.arrayLayers};
    if (shape.depth) {
        VkClearDepthStencilValue v{1.0f, 0};
        p_vkCmdClearDepthStencilImage(cb, d.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &v, 1, &r);
    } else {
        VkClearColorValue v{};
        if (std::getenv("NX_DUMMY_MAGENTA")) v = {{1.0f, 0.0f, 1.0f, 1.0f}};  // debug: where the dummy is sampled
        p_vkCmdClearColorImage(cb, d.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &v, 1, &r);
    }
    transition(cb, d, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return d.view;
}

VkFormat texel_buffer_format(const ImageShape& shape) {
    // SPIR-V SpvImageFormat enum values (1..39 per Khronos SPIR-V specification).
    switch (shape.format) {
        case 1:  return VK_FORMAT_R32G32B32A32_SFLOAT;      // Rgba32f
        case 2:  return VK_FORMAT_R16G16B16A16_SFLOAT;      // Rgba16f
        case 3:  return VK_FORMAT_R32_SFLOAT;               // R32f
        case 4:  return VK_FORMAT_R8G8B8A8_UNORM;           // Rgba8
        case 5:  return VK_FORMAT_R8G8B8A8_SNORM;           // Rgba8Snorm
        case 6:  return VK_FORMAT_R32G32_SFLOAT;            // Rg32f
        case 7:  return VK_FORMAT_R16G16_SFLOAT;            // Rg16f
        case 8:  return VK_FORMAT_B10G11R11_UFLOAT_PACK32;  // R11fG11fB10f
        case 9:  return VK_FORMAT_R16_SFLOAT;               // R16f
        case 10: return VK_FORMAT_R16G16B16A16_UNORM;       // Rgba16
        case 11: return VK_FORMAT_A2B10G10R10_UNORM_PACK32; // Rgb10A2
        case 12: return VK_FORMAT_R16G16_UNORM;             // Rg16
        case 13: return VK_FORMAT_R8G8_UNORM;               // Rg8
        case 14: return VK_FORMAT_R16_UNORM;                // R16
        case 15: return VK_FORMAT_R8_UNORM;                 // R8
        case 16: return VK_FORMAT_R16G16B16A16_SNORM;       // Rgba16Snorm
        case 17: return VK_FORMAT_R16G16_SNORM;             // Rg16Snorm
        case 18: return VK_FORMAT_R8G8_SNORM;               // Rg8Snorm
        case 19: return VK_FORMAT_R16_SNORM;                // R16Snorm
        case 20: return VK_FORMAT_R8_SNORM;                 // R8Snorm
        case 21: return VK_FORMAT_R32G32B32A32_SINT;        // Rgba32i
        case 22: return VK_FORMAT_R16G16B16A16_SINT;        // Rgba16i
        case 23: return VK_FORMAT_R8G8B8A8_SINT;            // Rgba8i
        case 24: return VK_FORMAT_R32_SINT;                 // R32i
        case 25: return VK_FORMAT_R32G32_SINT;              // Rg32i
        case 26: return VK_FORMAT_R16G16_SINT;              // Rg16i
        case 27: return VK_FORMAT_R8G8_SINT;                // Rg8i
        case 28: return VK_FORMAT_R16_SINT;                 // R16i
        case 29: return VK_FORMAT_R8_SINT;                  // R8i
        case 30: return VK_FORMAT_R32G32B32A32_UINT;        // Rgba32ui
        case 31: return VK_FORMAT_R16G16B16A16_UINT;        // Rgba16ui
        case 32: return VK_FORMAT_R8G8B8A8_UINT;            // Rgba8ui
        case 33: return VK_FORMAT_R32_UINT;                 // R32ui
        case 34: return VK_FORMAT_A2B10G10R10_UINT_PACK32;  // Rgb10a2ui
        case 35: return VK_FORMAT_R32G32_UINT;              // Rg32ui
        case 36: return VK_FORMAT_R16G16_UINT;              // Rg16ui
        case 37: return VK_FORMAT_R8G8_UINT;                // Rg8ui
        case 38: return VK_FORMAT_R16_UINT;                 // R16ui
        case 39: return VK_FORMAT_R8_UINT;                  // R8ui
        default: break;
    }
    if (shape.component == ScalarType::Uint) return VK_FORMAT_R32_UINT;
    if (shape.component == ScalarType::Sint) return VK_FORMAT_R32_SINT;
    return VK_FORMAT_R32G32B32A32_SFLOAT;
}

VkBufferView dummy_texel_view(const ImageShape& shape) {
    static VkBuffer buf = VK_NULL_HANDLE;
    static VkDeviceMemory mem = VK_NULL_HANDLE;
    static std::map<VkFormat, VkBufferView> views;
    if (!buf) {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
        bi.size = 64;
        bi.usage = VK_BUFFER_USAGE_UNIFORM_TEXEL_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_TEXEL_BUFFER_BIT;
        p_vkCreateBuffer(vk_device(), &bi, nullptr, &buf);
        VkMemoryRequirements req{};
        p_vkGetBufferMemoryRequirements(vk_device(), buf, &req);
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
        ai.allocationSize = req.size;
        ai.memoryTypeIndex =
            memory_type(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        p_vkAllocateMemory(vk_device(), &ai, nullptr, &mem);
        void* p = nullptr;
        if (p_vkMapMemory(vk_device(), mem, 0, bi.size, 0, &p) == VK_SUCCESS && p) {
            std::memset(p, 0, bi.size);
            p_vkUnmapMemory(vk_device(), mem);
        }
        p_vkBindBufferMemory(vk_device(), buf, mem, 0);
    }
    VkFormat fmt = texel_buffer_format(shape);
    auto& v = views[fmt];
    if (v) return v;
    VkBufferViewCreateInfo vi{VK_STRUCTURE_TYPE_BUFFER_VIEW_CREATE_INFO};
    vi.buffer = buf;
    vi.format = fmt;
    vi.offset = 0;
    vi.range = 64;
    if (p_vkCreateBufferView(vk_device(), &vi, nullptr, &v) != VK_SUCCESS) {
        vi.format = VK_FORMAT_R32_UINT;
        p_vkCreateBufferView(vk_device(), &vi, nullptr, &v);
    }
    return v;
}

}  // namespace nx::nvn
