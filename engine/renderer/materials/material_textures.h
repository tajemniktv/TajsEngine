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
                assets::ImageAsset const *  image;
                graphics::TextureColorSpace color_space;
                assets::TextureCompression  compression;
                bool                        mipmaps;
                bool                        operator==(Key const &) const = default;
                };

            struct KeyHash
                {
                std::size_t operator()(Key const & key) const noexcept;
                };

            struct Entry
                {
                std::shared_ptr <assets::ImageAsset const> image;
                Key                                        key{};
                graphics::SampledTexture                   texture;
                };

            struct Publication
                {
                using Slots = std::unordered_map <Key, unsigned, KeyHash>;
                std::vector <Entry> entries;
                Slots               slots;
                unsigned            uploads = 0;

                [[nodiscard]] std::uint32_t binding(assets::TextureBinding const & binding, graphics::TextureColorSpace color_space) const;
                };

            MaterialTextures(graphics::Device & device, graphics::DescriptorHeap const & heap, unsigned first_slot, unsigned capacity);
            static void validate_bindings(std::span <SceneInstance const> instances);
            Publication prepare(std::span <SceneInstance const> instances);
            void retiring_resources(Publication const & publication, std::vector <ID3D12Resource *> & resources) const;
            void publish(Publication publication);
            [[nodiscard]] graphics::SampledTexture const * sampled_image(assets::ImageAsset const & image) const;

        private:
            void write_descriptor(unsigned index, Entry const & entry) const;

            graphics::Device &               device_;
            graphics::DescriptorHeap const & heap_;
            unsigned const                   first_slot_;
            unsigned const                   capacity_;
            Publication                      current_;
        };
    } // namespace tajs::renderer
