#include "engine/renderer/transport/ray_scene.h"

#include "engine/graphics/d3d12/device.h"
#include "engine/graphics/descriptors/descriptor_heap.h"
#include "engine/renderer/frame/frame_layout.h"

namespace tajs::renderer
    {
    namespace
        {
        using namespace frame_layout;
        using graphics::Device;

        constexpr std::size_t material_offset = offsetof(InstanceData, color_opacity);
        constexpr unsigned    material_stride{sizeof(InstanceData) - material_offset};
        static_assert(material_stride == 72U + sizeof(GpuMaterialLayers));
        constexpr unsigned slots[]   = {ray_nodes_srv, ray_triangles_srv, ray_blas_srv, ray_instances_srv, ray_materials_srv};
        constexpr unsigned strides[] = {
                unsigned{sizeof(RayBvhNode)},
                unsigned{sizeof(RayGeometryTriangle)},
                unsigned{sizeof(RayBvhNode)},
                unsigned{sizeof(RayGpuInstance)},
                material_stride
                };
        constexpr const wchar_t * names[] = {
                L"Ray TLAS",
                L"Ray geometry",
                L"Ray mesh BLAS nodes",
                L"Ray mesh instances",
                L"Ray instance materials"
                };
        } // namespace

    RayScene::RayScene(Device & graphics, const graphics::DescriptorHeap & srvs) : graphics_(graphics),
                                                                                   srvs_(srvs)
        {
        for (unsigned index = 0U; index < resources_ . size(); ++index)
            {
            structured_view(graphics_ . native(), nullptr, 1U, strides[index], srvs_ . cpu(slots[index]));
            }
        }

    RayScene::Publication RayScene::prepare(
            std::span <const RayInstanceInput>           placements,
            std::span <const InstanceData>               instances,
            std::vector <graphics::StaticBufferUpload> & uploads,
            SceneUploadStats &                           stats
            )
        {
        Publication publication;
        publication . materials . reserve(instances . size() * material_stride);
        for (const auto & instance : instances)
            {
            const auto bytes = std::as_bytes(std::span(&instance, 1U)) . subspan(material_offset);
            publication . materials . insert(publication . materials . end(), bytes . begin(), bytes . end());
            }

        const bool restore        = rebuild_buffers_;
        rebuild_buffers_          = true;
        const auto update         = acceleration_ . set_instances(placements);
        stats . ray_blas_uploaded = update . blas_changed || restore;
        stats . ray_tlas_rebuilt  = update . tlas_rebuilt;
        stats . ray_tlas_refitted = update . tlas_refitted;
        const bool changed[]      = {
                update . tlas_rebuilt || update . tlas_refitted || restore,
                stats . ray_blas_uploaded,
                stats . ray_blas_uploaded,
                update . instances_changed || restore,
                publication . materials != material_bytes_ || restore
                };
        const std::span <const std::byte> bytes[] = {
                std::as_bytes(acceleration_ . tlas_nodes()),
                std::as_bytes(acceleration_ . triangles()),
                std::as_bytes(acceleration_ . blas_nodes()),
                std::as_bytes(acceleration_ . instances()),
                publication . materials
                };
        for (unsigned index = 0U; index < resources_ . size(); ++index)
            {
            if (changed[index])
                {
                publication . counts[index] = static_cast <unsigned>(bytes[index] . size() / strides[index]);
                if (!bytes[index] . empty())
                    {
                    uploads . push_back({bytes[index], D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE, names[index]});
                    }
                }
            }
        return publication;
        }

    void RayScene::retiring_resources(const Publication & publication, std::vector <ID3D12Resource *> & resources) const
        {
        for (unsigned index = 0U; index < resources_ . size(); ++index)
            {
            if (publication . counts[index] != 0U && resources_[index] != nullptr)
                {
                resources . push_back(resources_[index] . Get());
                }
            }
        }

    void RayScene::publish(Publication publication, std::span <Microsoft::WRL::ComPtr <ID3D12Resource>> buffers)
        {
        unsigned buffer = 0U;
        for (unsigned index = 0U; index < resources_ . size(); ++index)
            {
            if (const auto count = publication . counts[index])
                {
                if (*count != 0U)
                    {
                    resources_[index] = std::move(buffers[buffer++]);
                    }
                else
                    {
                    resources_[index] . Reset();
                    }
                structured_view(
                                graphics_ . native(),
                                resources_[index] . Get(),
                                std::max(*count, 1U),
                                strides[index],
                                srvs_ . cpu(slots[index])
                               );
                }
            }
        material_bytes_  = std::move(publication . materials);
        rebuild_buffers_ = false;
        ready_           = true;
        }
    } // namespace tajs::renderer
