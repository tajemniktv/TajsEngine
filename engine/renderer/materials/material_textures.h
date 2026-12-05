#pragma once

#include "engine/graphics/memory/texture_upload.h"
#include "engine/renderer/geometry/scene.h"

#include <unordered_map>

namespace tajs::graphics
    {
    class DescriptorHeap;
    }

namespace tajs::renderer
    {
    class MaterialTextures
        {
        public:
            static constexpr unsigned tier1_capacity    = 112;
            static constexpr unsigned extended_capacity = 16'384;
            static unsigned           capacity_for(graphics::Device & device);

            struct Key
                {
                const assets::ImageAsset *  image;
                graphics::TextureColorSpace color_space;
                assets::TextureCompression  compression;
                bool                        mipmaps;
                bool                        operator==(const Key &) const = default;
                };

            struct KeyHash
                {
                std::size_t operator()(const Key & key) const noexcept;
                };

            struct Entry
                {
                std::shared_ptr <const assets::ImageAsset> image;
                Key                                        key{};
                graphics::SampledTexture                   texture;
                };

            struct Publication
                {
                using Slots = std::unordered_map <Key, unsigned, KeyHash>;
                std::vector <Entry> entries;
                Slots               slots;
                unsigned            uploads = 0;

                std::uint32_t binding(const assets::TextureBinding & binding, graphics::TextureColorSpace color_space) const;
                };

            MaterialTextures(graphics::Device & device, const graphics::DescriptorHeap & heap, unsigned first_slot, unsigned capacity);
            Publication prepare(std::span <const SceneInstance> instances);
            void retiring_resources(const Publication & publication, std::vector <ID3D12Resource *> & resources) const;
            void publish(Publication publication);
            const graphics::SampledTexture * sampled_image(const assets::ImageAsset & image) const;

        private:
            void write_descriptor(unsigned index, const Entry & entry) const;

            graphics::Device &               device_;
            const graphics::DescriptorHeap & heap_;
            const unsigned                   first_slot_;
            const unsigned                   capacity_;
            Publication                      current_;
        };
    } // namespace tajs::renderer
