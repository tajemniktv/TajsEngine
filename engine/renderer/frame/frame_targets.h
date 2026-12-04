#pragma once

#include "engine/graphics/descriptors/descriptor_heap.h"

namespace tajs::graphics {
class Device;
}

namespace tajs::renderer {

struct FrameTargets {
    graphics::Device &graphics_;
    const graphics::DescriptorHeap &rtvs_, &dsvs_, &srvs_;
    unsigned width_ = 0, height_ = 0;
    Microsoft::WRL::ComPtr<ID3D12Resource> view_depth_, visibility_, lighting_, occlusion_, preview_, normals_,
                                           geometric_normals_, reflections_, material_preview_, motion_, surface_id_;

    bool resize(unsigned width, unsigned height);
};

} // namespace tajs::renderer
