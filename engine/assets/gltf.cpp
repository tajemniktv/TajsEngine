#include "engine/assets/gltf.h"
#include "engine/core/log.h"

#pragma warning(push, 0)
#define CGLTF_IMPLEMENTATION
#include <cgltf/cgltf.h>
#pragma warning(pop)

#include <algorithm>
#include <array>
#include <cmath>
#include <fstream>
#include <limits>
#include <numeric>
#include <ranges>
#include <span>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace tajs::assets
    {
    namespace
        {
        using namespace DirectX;
        using Bytes = std::vector <std::uint8_t>;

        constexpr std::size_t max_payload_bytes = 1ULL << 30;
        constexpr std::size_t max_vertices      = max_payload_bytes / sizeof(MeshVertex);
        constexpr std::size_t max_indices       = max_payload_bytes / sizeof(std::uint32_t);

        std::string utf8_path(std::filesystem::path const & path)
            {
            auto const value = path . u8string();
            return {reinterpret_cast <char const *>(value . data()), value . size()};
            }

        Bytes read_bytes(std::filesystem::path const & path, std::size_t const limit)
            {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (input . fail())
                {
                throw std::runtime_error("Could not open glTF source or a referenced local file: " + utf8_path(path));
                }
            auto const size = input . tellg();
            if (size < 0 || static_cast <std::uint64_t>(size) > limit)
                {
                throw std::runtime_error("A glTF file exceeds the importer payload limit.");
                }
            Bytes bytes(static_cast <std::size_t>(size));
            if (input . seekg(0) . fail() ||
                input . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())) . fail() ||
                input . peek() != std::char_traits <char>::eof() || input . bad())
                {
                throw std::runtime_error("Could not read glTF source or a referenced local file.");
                }
            return bytes;
            }

        int hex_digit(char const digit)
            {
            constexpr std::string_view digits = "0123456789abcdef";
            auto const                 found  = digits . find(digit >= 'A' && digit <= 'F' ? static_cast <char>(digit - 'A' + 'a') : digit);
            return found == std::string_view::npos ? -1 : static_cast <int>(found);
            }

        std::string decoded_json_string(char const * value)
            {
            if (value == nullptr)
                {
                return {};
                }
            std::u8string          result;
            std::string_view const source(value);
            result . reserve(source . size());
            for (std::size_t index = 0U; index < source . size(); ++index)
                {
                if (source[index] != '\\')
                    {
                    result . push_back(static_cast <char8_t>(source[index]));
                    continue;
                    }
                // cgltf preserves JSON escapes in strings. Windows paths also need paired surrogates decoded.
                if (++index >= source . size())
                    {
                    throw std::runtime_error("A glTF JSON string ends in an escape.");
                    }
                constexpr std::string_view   escapes      = "\"\\/bfnrt";
                constexpr std::u8string_view replacements = u8"\"\\/\b\f\n\r\t";
                if (auto const escape = escapes . find(source[index]); escape != std::string_view::npos)
                    {
                    result . push_back(replacements[escape]);
                    continue;
                    }
                auto const read_code_unit = [&]
                    {
                    if (source[index] != 'u' || source . size() - index <= 4U)
                        {
                        throw std::runtime_error("A glTF JSON string contains an invalid escape.");
                        }
                    unsigned code_unit = 0U;
                    for (unsigned hex = 0U; hex < 4U; ++hex)
                        {
                        int const digit = hex_digit(source[++index]);
                        if (digit < 0)
                            {
                            throw std::runtime_error("A glTF JSON string contains an invalid Unicode escape.");
                            }
                        code_unit = code_unit * 16U + static_cast <unsigned>(digit);
                        }
                    return code_unit;
                    };
                unsigned code_point = read_code_unit();
                if (code_point >= 0xd800U && code_point <= 0xdbffU)
                    {
                    if (source . size() - index <= 2U || source[index + 1U] != '\\')
                        {
                        throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
                        }
                    index += 2U;
                    auto const tail = read_code_unit();
                    if (tail < 0xdc00U || tail > 0xdfffU)
                        {
                        throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
                        }
                    code_point = 0x10000U + ((code_point - 0xd800U) << 10) + tail - 0xdc00U;
                    }
                else if (code_point >= 0xdc00U && code_point <= 0xdfffU)
                    {
                    throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
                    }
                if (code_point <= 0x7fU)
                    {
                    result . push_back(static_cast <char8_t>(code_point));
                    }
                else
                    {
                    unsigned const tail_bytes = code_point <= 0x7ffU ? 1U : code_point <= 0xffffU ? 2U : 3U;
                    unsigned const leading    = tail_bytes == 1U ? 0xc0U : tail_bytes == 2U ? 0xe0U : 0xf0U;
                    result . push_back(static_cast <char8_t>(leading | (code_point >> (tail_bytes * 6U))));
                    for (unsigned tail = tail_bytes; tail > 0U; --tail)
                        {
                        result . push_back(static_cast <char8_t>(0x80U | ((code_point >> ((tail - 1U) * 6U)) & 0x3fU)));
                        }
                    }
                }
            return {reinterpret_cast <char const *>(result . data()), result . size()};
            }

        std::filesystem::path relative_uri_path(std::string_view const uri)
            {
            std::string decoded;
            decoded . reserve(uri . size());
            for (std::size_t index = 0U; index < uri . size(); ++index)
                {
                char character = uri[index];
                if (character == '%')
                    {
                    if (uri . size() - index < 3U)
                        {
                        throw std::runtime_error("A glTF URI has an incomplete escape.");
                        }
                    int const high = hex_digit(uri[index + 1U]);
                    int const low  = hex_digit(uri[index + 2U]);
                    if (high < 0 || low < 0)
                        {
                        throw std::runtime_error("A glTF URI has an invalid escape.");
                        }
                    character = static_cast <char>(high * 16 + low);
                    index     += 2U;
                    }
                else if (character == '?' || character == '#')
                    {
                    throw std::runtime_error("glTF external URI queries and fragments are unsupported.");
                    }
                if (character == '\0' || character == ':')
                    {
                    throw std::runtime_error("A glTF external reference must be a local relative path.");
                    }
                decoded . push_back(character);
                }
            auto const path = std::filesystem::path(std::u8string(decoded . begin(), decoded . end()));
            if (path . empty() || path . has_root_path())
                {
                throw std::runtime_error("A glTF external reference must be a local relative path.");
                }
            return path;
            }

        Bytes decode_data_uri(std::string_view uri, std::size_t const limit)
            {
            constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            auto const                 comma    = uri . find(',');
            if (comma == std::string_view::npos || !uri . substr(0U, comma) . ends_with(";base64"))
                {
                throw std::runtime_error("Expected a base64 glTF data URI.");
                }
            auto       encoded    = uri . substr(comma + 1U);
            auto const coded_size = encoded . size();
            if (auto const padding = encoded . find('='); padding != std::string_view::npos)
                {
                if (auto const suffix = encoded . substr(padding); coded_size % 4U != 0U || (suffix != "=" && suffix != "=="))
                    {
                    throw std::runtime_error("Malformed base64 padding in a glTF data URI.");
                    }
                encoded = encoded . substr(0U, padding);
                }
            if (encoded . size() % 4U == 1U)
                {
                throw std::runtime_error("Malformed base64 length in a glTF data URI.");
                }
            auto const decoded_size = encoded . size() / 4U * 3U + encoded . size() % 4U * 3U / 4U;
            if (decoded_size > limit)
                {
                throw std::runtime_error("A glTF data URI exceeds the importer payload limit.");
                }
            Bytes decoded;
            decoded . reserve(decoded_size);
            unsigned bits  = 0U;
            unsigned value = 0U;
            for (char const character : encoded)
                {
                auto const digit = alphabet . find(character);
                if (digit == std::string_view::npos)
                    {
                    throw std::runtime_error("Malformed base64 in a glTF data URI.");
                    }
                value = (value << 6) | static_cast <unsigned>(digit);
                bits  += 6U;
                if (bits >= 8U)
                    {
                    bits -= 8U;
                    decoded . push_back(static_cast <std::uint8_t>(value >> bits));
                    }
                }
            return decoded;
            }

        class SourcePayload
            {
            public:
                explicit SourcePayload(std::filesystem::path directory, GltfSourceFile const & observe)
                    : directory_(std::move(directory)),
                      observe_(observe) {}

                Bytes read(char const * value)
                    {
                    auto const uri = decoded_json_string(value);
                    if (uri . starts_with("data:"))
                        {
                        auto bytes = decode_data_uri(uri, remaining_);
                        remaining_ -= bytes . size();
                        return bytes;
                        }
                    auto const path  = relative_uri_path(uri);
                    auto       bytes = read_bytes(directory_ / path, remaining_);
                    if (observe_)
                        {
                        auto const name = path . lexically_normal();
                        observe_(name, bytes);
                        static_cast <void>(observed_ . insert(name));
                        }
                    remaining_ -= bytes . size();
                    return bytes;
                    }

                Bytes copy(std::uint8_t const * data, std::size_t const size)
                    {
                    if (size > remaining_)
                        {
                        throw std::runtime_error("Embedded glTF images exceed the importer payload limit.");
                        }
                    remaining_ -= size;
                    return {data, data + size};
                    }

                void include_external(char const * value)
                    {
                    auto const uri = decoded_json_string(value);
                    if (!observe_ || uri . empty() || uri . starts_with("data:"))
                        {
                        return;
                        }
                    if (auto const path = relative_uri_path(uri) . lexically_normal(); !observed_ . contains(path))
                        {
                        static_cast <void>(read(value));
                        }
                    }

            private:
                std::filesystem::path                      directory_;
                GltfSourceFile const &                     observe_;
                std::unordered_set <std::filesystem::path> observed_;
                std::size_t                                remaining_ = max_payload_bytes;
            };

        void load_buffers(cgltf_data & data, SourcePayload & payload, std::vector <Bytes> & buffers)
            {
            buffers . resize(data . buffers_count);
            for (std::size_t index = 0U; index < data . buffers_count; ++index)
                {
                auto & buffer = data . buffers[index];
                if (buffer . size == 0U)
                    {
                    throw std::runtime_error("A glTF buffer has zero length.");
                    }
                if (buffer . uri != nullptr)
                    {
                    buffers[index] = payload . read(buffer . uri);
                    if (buffers[index] . size() < buffer . size)
                        {
                        throw std::runtime_error("A glTF buffer is shorter than declared.");
                        }
                    buffer . data = buffers[index] . data();
                    }
                else if (index == 0U && data . bin != nullptr && data . bin_size >= buffer . size)
                    {
                    buffer . data = const_cast <void *>(data . bin);
                    }
                else
                    {
                    throw std::runtime_error("A glTF buffer has no data.");
                    }
                }
            }

        void check_span(
                cgltf_buffer_view const & view,
                std::size_t const         offset,
                std::size_t const         stride,
                std::size_t const         count,
                std::size_t const         element,
                std::size_t const         component
                )
            {
            bool const aligned = component != 0U && offset % component == 0U && view . offset % component == 0U &&
                                 stride % component == 0U;
            if (!aligned || count == 0U || offset > view . size || element > view . size - offset || stride < element ||
                count - 1U > (view . size - offset - element) / stride)
                {
                throw std::runtime_error("A glTF accessor is misaligned or exceeds its buffer view.");
                }
            }

        void check_accessors(cgltf_data const & data)
            {
            for (auto const & view : std::span(data . buffer_views, data . buffer_views_count))
                {
                if (view . has_meshopt_compression != 0)
                    {
                    throw std::runtime_error("EXT_meshopt_compression is unsupported.");
                    }
                if (view . buffer == nullptr || view . offset > view . buffer -> size || view . size > view . buffer -> size - view . offset)
                    {
                    throw std::runtime_error("A glTF buffer view exceeds its buffer.");
                    }
                }
            for (auto const & accessor : std::span(data . accessors, data . accessors_count))
                {
                auto const size      = cgltf_calc_size(accessor . type, accessor . component_type);
                auto const component = cgltf_component_size(accessor . component_type);
                if (accessor . type == cgltf_type_invalid || size == 0U || component == 0U || accessor . count == 0U ||
                    accessor . count > max_indices || (accessor . normalized != 0 && accessor . component_type == cgltf_component_type_r_32f))
                    {
                    throw std::runtime_error("A glTF accessor has invalid element storage.");
                    }
                if (accessor . buffer_view != nullptr)
                    {
                    check_span(*accessor . buffer_view, accessor . offset, accessor . stride, accessor . count, size, component);
                    }
                if (accessor . is_sparse != 0)
                    {
                    auto const & sparse     = accessor . sparse;
                    auto const   index_size = cgltf_component_size(sparse . indices_component_type);
                    if (sparse . indices_buffer_view == nullptr || sparse . values_buffer_view == nullptr || sparse . count > accessor . count)
                        {
                        throw std::runtime_error("Invalid glTF sparse accessor.");
                        }
                    check_span(
                               *sparse . indices_buffer_view,
                               sparse . indices_byte_offset,
                               index_size,
                               sparse . count,
                               index_size,
                               index_size
                              );
                    check_span(*sparse . values_buffer_view, sparse . values_byte_offset, size, sparse . count, size, component);
                    }
                }
            }

        cgltf_accessor view_accessor(
                cgltf_buffer_view *  view,
                cgltf_type           type,
                cgltf_component_type component,
                bool const           normalized,
                std::size_t const    offset,
                std::size_t const    count
                )
            {
            cgltf_accessor result{};
            result . buffer_view    = view;
            result . type           = type;
            result . component_type = component;
            result . normalized     = normalized ? 1 : 0;
            result . offset         = offset;
            result . count          = count;
            result . stride         = cgltf_calc_size(type, component);
            return result;
            }

        std::vector <std::uint32_t> read_indices(cgltf_accessor const & accessor)
            {
            std::vector <std::uint32_t> indices(accessor . count);
            auto                        base = accessor;
            base . is_sparse                 = 0;
            if (base . buffer_view != nullptr && cgltf_accessor_unpack_indices(&base, indices . data(), sizeof(std::uint32_t), indices . size()) !=
                indices . size())
                {
                throw std::runtime_error("Could not decode glTF indices.");
                }
            if (accessor . is_sparse != 0)
                {
                auto const & sparse          = accessor . sparse;
                auto const   offset_accessor = view_accessor(
                                                             sparse . indices_buffer_view,
                                                             cgltf_type_scalar,
                                                             sparse . indices_component_type,
                                                             false,
                                                             sparse . indices_byte_offset,
                                                             sparse . count
                                                            );
                auto const value_accessor = view_accessor(
                                                          sparse . values_buffer_view,
                                                          cgltf_type_scalar,
                                                          accessor . component_type,
                                                          false,
                                                          sparse . values_byte_offset,
                                                          sparse . count
                                                         );
                auto const offsets = read_indices(offset_accessor);
                auto const values  = read_indices(value_accessor);
                for (std::size_t index = 0U; index < offsets . size(); ++index)
                    {
                    if (offsets[index] >= indices . size() || (index != 0U && offsets[index] <= offsets[index - 1U]))
                        {
                        throw std::runtime_error("Invalid glTF sparse accessor offsets.");
                        }
                    indices[offsets[index]] = values[index];
                    }
                }
            return indices;
            }

        std::vector <float> read_attribute(cgltf_accessor const & accessor, cgltf_type type, std::size_t count)
            {
            if (accessor . type != type || accessor . count != count)
                {
                throw std::runtime_error("A glTF vertex attribute has an unexpected type or count.");
                }
            auto const          components = cgltf_num_components(type);
            std::vector <float> values(count * components);
            auto                base = accessor;
            base . is_sparse         = 0;
            if (cgltf_accessor_unpack_floats(&base, values . data(), values . size()) != values . size())
                {
                throw std::runtime_error("Could not decode a glTF vertex attribute.");
                }
            if (accessor . is_sparse != 0)
                {
                auto const & sparse          = accessor . sparse;
                auto const   offset_accessor = view_accessor(
                                                             sparse . indices_buffer_view,
                                                             cgltf_type_scalar,
                                                             sparse . indices_component_type,
                                                             false,
                                                             sparse . indices_byte_offset,
                                                             sparse . count
                                                            );
                auto const value_accessor = view_accessor(
                                                          sparse . values_buffer_view,
                                                          type,
                                                          accessor . component_type,
                                                          accessor . normalized != 0,
                                                          sparse . values_byte_offset,
                                                          sparse . count
                                                         );
                auto const offsets      = read_indices(offset_accessor);
                auto const replacements = read_attribute(value_accessor, type, sparse . count);
                for (std::size_t index = 0U; index < offsets . size(); ++index)
                    {
                    if (offsets[index] >= count || (index != 0U && offsets[index] <= offsets[index - 1U]))
                        {
                        throw std::runtime_error("Invalid glTF sparse accessor offsets.");
                        }
                    static_cast <void>(std::copy_n(
                        replacements . data() + index * components,
                        components,
                        values . data() + offsets[index] * components
                    ));
                    }
                }
            if (!std::ranges::all_of(values, [](float const value) { return std::isfinite(value); }))
                {
                throw std::runtime_error("A glTF vertex attribute contains a nonfinite value.");
                }
            return values;
            }

        TextureAddress address_mode(cgltf_wrap_mode wrap)
            {
            switch (wrap)
                {
                case cgltf_wrap_mode_repeat:
                    return TextureAddress::Repeat;
                case cgltf_wrap_mode_clamp_to_edge:
                    return TextureAddress::Clamp;
                case cgltf_wrap_mode_mirrored_repeat:
                    return TextureAddress::Mirror;
                default:
                    throw std::runtime_error("A glTF sampler uses an invalid wrap mode.");
                }
            }

        class MaterialReader
            {
            public:
                MaterialReader(cgltf_data const & data, SourcePayload & payload)
                    : data_(data),
                      payload_(payload),
                      images_(data . images_count) {}

                [[nodiscard]] auto const & images() const { return images_; }

                SurfaceMaterial read(cgltf_material const * source)
                    {
                    SurfaceMaterial material;
                    material . base_color   = {1.0F, 1.0F, 1.0F};
                    material . roughness    = 1.0F;
                    material . metallic     = 1.0F;
                    material . double_sided = false;
                    if (source == nullptr)
                        {
                        return material;
                        }
                    if (source -> alpha_mode == cgltf_alpha_mode_blend)
                        {
                        throw std::runtime_error("glTF alpha BLEND materials are unsupported.");
                        }
                    if (source -> has_pbr_specular_glossiness != 0)
                        {
                        throw std::runtime_error("The archived glTF specular-glossiness material workflow is unsupported.");
                        }
                    auto const & pbr              = source -> pbr_metallic_roughness;
                    material . base_color         = {pbr . base_color_factor[0], pbr . base_color_factor[1], pbr . base_color_factor[2]};
                    material . opacity            = pbr . base_color_factor[3];
                    material . roughness          = pbr . roughness_factor;
                    material . metallic           = pbr . metallic_factor;
                    material . double_sided       = source -> double_sided != 0;
                    material . alpha_cutoff       = source -> alpha_mode == cgltf_alpha_mode_mask ? source -> alpha_cutoff : 0.0F;
                    material . normal_scale       = source -> normal_texture . texture != nullptr ? source -> normal_texture . scale : 1.0F;
                    material . occlusion_strength = source -> occlusion_texture . texture != nullptr ?
                            source -> occlusion_texture . scale : 1.0F;
                    material . unlit              = source -> unlit != 0;
                    float const strength          = source -> has_emissive_strength != 0 ?
                            source -> emissive_strength . emissive_strength : 1.0F;
                    if (!std::isfinite(strength) || strength < 0.0F)
                        {
                        throw std::runtime_error("A glTF emissive strength must be finite and nonnegative.");
                        }
                    material . emission = {
                            source -> emissive_factor[0] * strength,
                            source -> emissive_factor[1] * strength,
                            source -> emissive_factor[2] * strength
                            };

                    std::array const unit_values{
                            material . base_color . x,
                            material . base_color . y,
                            material . base_color . z,
                            material . opacity,
                            material . roughness,
                            material . metallic,
                            material . occlusion_strength
                            };
                    if (std::array const emission{material . emission . x, material . emission . y, material . emission . z};
                        !std::ranges::all_of(unit_values, [](float const x) { return x >= 0.0F && x <= 1.0F; }) ||
                        !std::ranges::all_of(emission, [](float const x) { return std::isfinite(x) && x >= 0.0F; }) ||
                        !std::isfinite(material . normal_scale) || !std::isfinite(material . alpha_cutoff) || material . alpha_cutoff < 0.0F)
                        {
                        throw std::runtime_error("A glTF material has an out-of-range factor.");
                        }
                    material . base_color_texture         = texture(pbr . base_color_texture);
                    material . metallic_roughness_texture = texture(pbr . metallic_roughness_texture);
                    material . normal_texture             = texture(source -> normal_texture);
                    material . occlusion_texture          = texture(source -> occlusion_texture);
                    material . emissive_texture           = texture(source -> emissive_texture);
                    read_optical_extensions(*source, material);
                    return material;
                    }

            private:
                void read_optical_extensions(cgltf_material const & source, SurfaceMaterial & material)
                    {
                    auto const color = [](float const (& factor)[3]) { return XMFLOAT3{factor[0], factor[1], factor[2]}; };
                    if (source . has_ior != 0)
                        {
                        material . index_of_refraction = source . ior . ior;
                        }
                    if (source . has_specular != 0)
                        {
                        auto const & specular             = source . specular;
                        material . specular_factor        = specular . specular_factor;
                        material . specular_color         = color(specular . specular_color_factor);
                        material . specular_texture       = texture(specular . specular_texture);
                        material . specular_color_texture = texture(specular . specular_color_texture);
                        }
                    if (source . has_clearcoat != 0)
                        {
                        auto const & coat            = source . clearcoat;
                        material . coat              = coat . clearcoat_factor;
                        material . coat_roughness    = coat . clearcoat_roughness_factor;
                        material . coat_normal_scale = coat . clearcoat_normal_texture . texture != nullptr ?
                                                           coat . clearcoat_normal_texture . scale :
                                                           1.0F;
                        material . coat_texture           = texture(coat . clearcoat_texture);
                        material . coat_roughness_texture = texture(coat . clearcoat_roughness_texture);
                        material . coat_normal_texture    = texture(coat . clearcoat_normal_texture);
                        }
                    if (source . has_sheen != 0)
                        {
                        material . sheen_color             = color(source . sheen . sheen_color_factor);
                        material . sheen_roughness         = source . sheen . sheen_roughness_factor;
                        material . sheen_color_texture     = texture(source . sheen . sheen_color_texture);
                        material . sheen_roughness_texture = texture(source . sheen . sheen_roughness_texture);
                        }
                    if (source . has_transmission != 0)
                        {
                        material . transmission         = source . transmission . transmission_factor;
                        material . transmission_texture = texture(source . transmission . transmission_texture);
                        }
                    if (source . has_volume != 0)
                        {
                        auto const & volume          = source . volume;
                        material . thickness_m       = volume . thickness_factor;
                        material . attenuation_color = color(volume . attenuation_color);
                        if (!(volume . attenuation_distance > 0.0F) || !std::isfinite(volume . attenuation_distance))
                            {
                            throw std::runtime_error("A glTF volume needs a positive attenuation distance.");
                            }
                        // cgltf represents the omitted (infinite) distance by FLT_MAX.
                        material . attenuation_distance_m = volume . attenuation_distance == std::numeric_limits <float>::max() ?
                                                                0.0F :
                                                                volume . attenuation_distance;
                        material . thickness_texture = texture(volume . thickness_texture);
                        }
                    if (source . has_diffuse_transmission != 0)
                        {
                        auto const & diffuse                          = source . diffuse_transmission;
                        material . diffuse_transmission               = diffuse . diffuse_transmission_factor;
                        material . diffuse_transmission_color         = color(diffuse . diffuse_transmission_color_factor);
                        material . diffuse_transmission_texture       = texture(diffuse . diffuse_transmission_texture);
                        material . diffuse_transmission_color_texture = texture(diffuse . diffuse_transmission_color_texture);
                        }
                    if (source . has_dispersion != 0)
                        {
                        material . dispersion = source . dispersion . dispersion;
                        }

                    std::array const normalized{
                            material . specular_factor,
                            material . coat,
                            material . coat_roughness,
                            material . sheen_color . x,
                            material . sheen_color . y,
                            material . sheen_color . z,
                            material . sheen_roughness,
                            material . transmission,
                            material . attenuation_color . x,
                            material . attenuation_color . y,
                            material . attenuation_color . z,
                            material . diffuse_transmission,
                            material . diffuse_transmission_color . x,
                            material . diffuse_transmission_color . y,
                            material . diffuse_transmission_color . z
                            };
                    std::array const positive{
                            material . specular_color . x,
                            material . specular_color . y,
                            material . specular_color . z,
                            material . thickness_m,
                            material . dispersion
                            };
                    if (float const ior = material . index_of_refraction;
                        !std::ranges::all_of(normalized, [](float const x) { return x >= 0.0F && x <= 1.0F; }) ||
                        !std::ranges::all_of(positive, [](float const x) { return std::isfinite(x) && x >= 0.0F; }) ||
                        !std::isfinite(ior) || (ior != 0.0F && ior < 1.0F) || !std::isfinite(material . coat_normal_scale))
                        {
                        throw std::runtime_error("A glTF material extension has an out-of-range factor.");
                        }
                    }

                std::shared_ptr <ImageAsset const> image(cgltf_image const & source)
                    {
                    auto & entry = images_[cgltf_image_index(&data_, &source)];
                    if (entry == nullptr)
                        {
                        auto value = std::make_shared <ImageAsset>();
                        if (source . uri != nullptr && source . buffer_view == nullptr)
                            {
                            value -> encoded = payload_ . read(source . uri);
                            }
                        else if (source . uri == nullptr && source . buffer_view != nullptr && source . buffer_view -> size != 0U)
                            {
                            value -> encoded = payload_ . copy(cgltf_buffer_view_data(source . buffer_view), source . buffer_view -> size);
                            }
                        else
                            {
                            throw std::runtime_error("A glTF image needs a URI or an embedded buffer view.");
                            }
                        constexpr std::array <std::uint8_t, 8U> png{0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU};
                        constexpr std::array <std::uint8_t, 3U> jpeg{0xffU, 0xd8U, 0xffU};
                        auto const                             is_png = value -> encoded . size() >= png . size() && std::ranges::equal(
                                                                             png,
                                                                             value -> encoded | std::views::take(png . size())
                                                                            );
                        auto const is_jpeg = value -> encoded . size() >= jpeg . size() && std::ranges::equal(
                                                  jpeg,
                                                  value -> encoded | std::views::take(jpeg . size())
                                                 );
                        if (std::string_view const mime = source . mime_type != nullptr ? source . mime_type : "";
                            (!is_png && !is_jpeg) || (!mime . empty() && !((is_png && mime == "image/png") ||
                                                                           (is_jpeg && mime == "image/jpeg"))))
                            {
                            throw std::runtime_error("Only matching core PNG and JPEG glTF images are supported.");
                            }
                        entry = std::move(value);
                        }
                    return entry;
                    }

                TextureBinding texture(cgltf_texture_view const & source)
                    {
                    if (source . texture == nullptr)
                        {
                        return {};
                        }
                    if (source . texture -> image == nullptr || source . has_transform != 0 || source . texcoord < 0 || source . texcoord > 1)
                        {
                        throw std::runtime_error("glTF textures require a core image and untransformed TEXCOORD_0 or TEXCOORD_1.");
                        }
                    TextureBinding binding{.image = image(*source . texture -> image), .texcoord = static_cast <unsigned>(source . texcoord)};
                    if (cgltf_sampler const * sampler = source . texture -> sampler)
                        {
                        binding . address_u = address_mode(sampler -> wrap_s);
                        binding . address_v = address_mode(sampler -> wrap_t);
                        }
                    return binding;
                    }

                cgltf_data const &                               data_;
                SourcePayload &                                  payload_;
                std::vector <std::shared_ptr <ImageAsset const>> images_;
            };

        XMVECTOR normalized_or(XMVECTOR value, XMVECTOR fallback)
            {
            float const length_squared = XMVectorGetX(XMVector3LengthSq(value));
            return std::isfinite(length_squared) && length_squared > 1e-20F ? value / std::sqrt(length_squared) : fallback;
            }

        void generate_flat_normals(MeshAsset & mesh)
            {
            if (mesh . indices . size() > max_vertices)
                {
                throw std::runtime_error("Flat normals would exceed the glTF vertex limit.");
                }
            std::vector <MeshVertex> flat;
            flat . reserve(mesh . indices . size());
            for (std::size_t index = 0U; index < mesh . indices . size(); index += 3U)
                {
                auto       a      = mesh . vertices[mesh . indices[index]];
                auto       b      = mesh . vertices[mesh . indices[index + 1U]];
                auto       c      = mesh . vertices[mesh . indices[index + 2U]];
                auto const origin = XMLoadFloat3(&a . position);
                auto const normal = normalized_or(
                                                  XMVector3Cross(
                                                                 XMLoadFloat3(&b . position) - origin,
                                                                 XMLoadFloat3(&c . position) - origin
                                                                ),
                                                  XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F)
                                                 );
                XMStoreFloat3(&a . normal, normal);
                b . normal = c . normal = a . normal;
                static_cast <void>(flat . insert(flat . end(), {a, b, c}));
                }
            mesh . vertices = std::move(flat);
            std::iota(mesh . indices . begin(), mesh . indices . end(), std::uint32_t{});
            }

        void generate_tangents(MeshAsset & mesh, bool has_texture_coordinates, unsigned texcoord)
            {
            struct TangentFrame
                {
                XMFLOAT3 tangent{};
                XMFLOAT3 bitangent{};
                };
            std::vector <TangentFrame> sums(has_texture_coordinates ? mesh . vertices . size() : 0U);
            if (has_texture_coordinates)
                {
                for (std::size_t index = 0U; index < mesh . indices . size(); index += 3U)
                    {
                    auto const  a           = mesh . indices[index];
                    auto const  b           = mesh . indices[index + 1U];
                    auto const  c           = mesh . indices[index + 2U];
                    auto const  va          = mesh . vertices[a];
                    auto const  vb          = mesh . vertices[b];
                    auto const  vc          = mesh . vertices[c];
                    auto const  uv_a        = texcoord == 0U ? va . uv : va . uv1;
                    auto const  uv_b        = texcoord == 0U ? vb . uv : vb . uv1;
                    auto const  uv_c        = texcoord == 0U ? vc . uv : vc . uv1;
                    float const u1          = uv_b . x - uv_a . x, u2 = uv_c . x - uv_a . x;
                    float const v1          = uv_b . y - uv_a . y, v2 = uv_c . y - uv_a . y;
                    float const determinant = u1 * v2 - u2 * v1;
                    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12F)
                        {
                        continue;
                        }
                    auto const edge_a    = XMLoadFloat3(&vb . position) - XMLoadFloat3(&va . position);
                    auto const edge_b    = XMLoadFloat3(&vc . position) - XMLoadFloat3(&va . position);
                    auto const tangent   = (edge_a * v2 - edge_b * v1) / determinant;
                    auto const bitangent = (edge_b * u1 - edge_a * u2) / determinant;
                    for (auto const corner : {a, b, c})
                        {
                        auto & sum = sums[corner];
                        XMStoreFloat3(&sum . tangent, XMLoadFloat3(&sum . tangent) + tangent);
                        XMStoreFloat3(&sum . bitangent, XMLoadFloat3(&sum . bitangent) + bitangent);
                        }
                    }
                }
            for (std::size_t index = 0U; index < mesh . vertices . size(); ++index)
                {
                auto &     vertex     = mesh . vertices[index];
                auto const normal     = XMLoadFloat3(&vertex . normal);
                auto const axis       = std::abs(vertex . normal . x) < 0.8F ? XMVectorSet(1.0F, 0.0F, 0.0F, 0.0F) : XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F);
                auto const fallback   = XMVector3Normalize(XMVector3Cross(axis, normal));
                auto       tangent    = fallback;
                float      handedness = 1.0F;
                if (has_texture_coordinates)
                    {
                    auto const sum       = XMLoadFloat3(&sums[index] . tangent);
                    auto const projected = sum - normal * XMVector3Dot(sum, normal);
                    tangent              = normalized_or(projected, fallback);
                    auto const bitangent = XMLoadFloat3(&sums[index] . bitangent);
                    handedness           = XMVectorGetX(XMVector3Dot(XMVector3Cross(normal, tangent), bitangent)) < 0.0F ? -1.0F : 1.0F;
                    }
                XMStoreFloat4(&vertex . tangent, XMVectorSetW(tangent, handedness));
                }
            }

        std::shared_ptr <MeshAsset> read_mesh(cgltf_primitive const & primitive, SurfaceMaterial const & material)
            {
            if (primitive . type != cgltf_primitive_type_triangles || primitive . has_draco_mesh_compression != 0 ||
                primitive . targets_count != 0U)
                {
                throw std::runtime_error("Only static, uncompressed glTF triangle primitives are supported.");
                }
            if (cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0) != nullptr)
                {
                throw std::runtime_error("glTF COLOR_0 vertex colors are unsupported.");
                }
            auto const * positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
            auto const * normals   = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
            auto const * tangents  = cgltf_find_accessor(&primitive, cgltf_attribute_type_tangent, 0);
            auto const * uv0       = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
            auto const * uv1       = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 1);
            if (positions == nullptr || positions -> component_type != cgltf_component_type_r_32f || positions -> count > max_vertices)
                {
                throw std::runtime_error("A glTF primitive needs a supported floating-point POSITION accessor.");
                }
            auto const vertex_count = positions -> count;
            auto       mesh         = std::make_shared <MeshAsset>();
            mesh -> texcoord_mask   = static_cast <std::uint8_t>((uv0 != nullptr ? 1U : 0U) | (uv1 != nullptr ? 2U : 0U));
            mesh -> vertices . resize(vertex_count);
            for (auto const * binding : {
                 &material . base_color_texture,
                 &material . metallic_roughness_texture,
                 &material . normal_texture,
                 &material . occlusion_texture,
                 &material . emissive_texture,
                 &material . specular_texture,
                 &material . specular_color_texture,
                 &material . coat_texture,
                 &material . coat_roughness_texture,
                 &material . coat_normal_texture,
                 &material . sheen_color_texture,
                 &material . sheen_roughness_texture,
                 &material . transmission_texture,
                 &material . thickness_texture,
                 &material . diffuse_transmission_texture,
                 &material . diffuse_transmission_color_texture
                 })
                {
                if (binding -> image && (binding -> texcoord == 0U ? uv0 : uv1) == nullptr)
                    {
                    throw std::runtime_error("A textured glTF primitive is missing its requested UV set.");
                    }
                }
            if (auto const index_count = primitive . indices != nullptr ? primitive . indices -> count : vertex_count;
                index_count < 3U || index_count % 3U != 0U || index_count > max_indices)
                {
                throw std::runtime_error("A glTF triangle primitive needs a nonempty, complete index stream.");
                }
            if (primitive . indices != nullptr)
                {
                if (primitive . indices -> normalized != 0)
                    {
                    throw std::runtime_error("A glTF primitive has normalized indices.");
                    }
                mesh -> indices = read_indices(*primitive . indices);
                }
            else
                {
                mesh -> indices . resize(vertex_count);
                std::iota(mesh -> indices . begin(), mesh -> indices . end(), std::uint32_t{});
                }
            if (std::ranges::any_of(mesh -> indices, [vertex_count](std::uint32_t const index) { return index >= vertex_count; }))
                {
                throw std::runtime_error("A glTF primitive index is out of range.");
                }
            for (std::size_t index = 0U; index < mesh -> indices . size(); index += 3U)
                {
                std::swap(mesh -> indices[index + 1U], mesh -> indices[index + 2U]);
                }

            {
                auto const  values   = read_attribute(*positions, cgltf_type_vec3, vertex_count);
                constexpr float infinity = std::numeric_limits <float>::infinity();
                auto        minimum  = XMVectorReplicate(infinity);
                auto        maximum  = XMVectorReplicate(-infinity);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    mesh -> vertices[index] . position = {values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U]};
                    auto const point                   = XMLoadFloat3(&mesh -> vertices[index] . position);
                    minimum                            = XMVectorMin(minimum, point);
                    maximum                            = XMVectorMax(maximum, point);
                    }
                XMStoreFloat3(&mesh -> min, minimum);
                XMStoreFloat3(&mesh -> max, maximum);
            }
            if (normals != nullptr)
                {
                if (normals -> component_type != cgltf_component_type_r_32f)
                    {
                    throw std::runtime_error("A glTF NORMAL accessor must use floating-point components.");
                    }
                auto const values = read_attribute(*normals, cgltf_type_vec3, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    auto const normal = XMVectorSet(values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U], 0.0F);
                    XMStoreFloat3(&mesh -> vertices[index] . normal, normalized_or(normal, XMVectorSet(0.0F, 1.0F, 0.0F, 0.0F)));
                    }
                }
            for (auto const [source, member] : {std::pair{uv0, &MeshVertex::uv}, std::pair{uv1, &MeshVertex::uv1}})
                {
                if (source == nullptr)
                    {
                    continue;
                    }
                if (auto const component = source -> component_type; component != cgltf_component_type_r_32f &&
                    !(source -> normalized != 0 && (component == cgltf_component_type_r_8u || component == cgltf_component_type_r_16u)))
                    {
                    throw std::runtime_error("A glTF UV accessor must use float or normalized unsigned components.");
                    }
                auto const values = read_attribute(*source, cgltf_type_vec2, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    mesh -> vertices[index] .* member = {values[index * 2U], values[index * 2U + 1U]};
                    }
                }
            mesh -> tangent_texcoord = material . normal_texture . image ?
                                           material . normal_texture . texcoord :
                    (uv0 != nullptr || uv1 == nullptr || (normals != nullptr && tangents != nullptr) ? 0U : 1U);
            if (normals != nullptr && tangents != nullptr)
                {
                if (tangents -> component_type != cgltf_component_type_r_32f)
                    {
                    throw std::runtime_error("A glTF TANGENT accessor must use floating-point components.");
                    }
                auto const values = read_attribute(*tangents, cgltf_type_vec4, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    float const sign = values[index * 4U + 3U];
                    if (std::abs(sign) != 1.0F)
                        {
                        throw std::runtime_error("A glTF tangent handedness must be -1 or 1.");
                        }
                    mesh -> vertices[index] . tangent = {values[index * 4U], values[index * 4U + 1U], -values[index * 4U + 2U], -sign};
                    }
                }
            else
                {
                if (normals == nullptr)
                    {
                    generate_flat_normals(*mesh);
                    }
                auto const channel = mesh -> tangent_texcoord;
                generate_tangents(*mesh, (channel == 0U ? uv0 : uv1) != nullptr, channel);
                }
            return mesh;
            }

        char const * parse_error(cgltf_result result)
            {
            switch (result)
                {
                case cgltf_result_data_too_short:
                    return "The glTF data is incomplete.";
                case cgltf_result_unknown_format:
                    return "Expected glTF 2.0 or GLB.";
                case cgltf_result_invalid_json:
                    return "The glTF JSON is invalid.";
                case cgltf_result_out_of_memory:
                    return "Not enough memory to parse glTF.";
                case cgltf_result_legacy_gltf:
                    return "glTF 1.x is unsupported.";
                default:
                    return "The glTF document is invalid.";
                }
            }

        bool finite_affine(XMFLOAT4X4 const & matrix)
            {
            for (auto const & row : matrix . m)
                {
                if (!std::ranges::all_of(row, [](float const value) { return std::isfinite(value); }))
                    {
                    return false;
                    }
                }
            return matrix . _14 == 0.0F && matrix . _24 == 0.0F && matrix . _34 == 0.0F && matrix . _44 == 1.0F;
            }

        struct SourceIdentity
            {
            std::string name, key;
            };

        template <class Entry> std::vector <SourceIdentity> identify_sources(std::span <Entry const> source, std::string_view const label)
            {
            std::vector <SourceIdentity>                  result;
            std::unordered_map <std::string, std::size_t> counts;
            result . reserve(source . size());
            for (auto const & entry : source)
                {
                auto name = decoded_json_string(entry . name);
                if (std::ranges::any_of(name, [](unsigned char const c) { return c < 32U; }))
                    {
                    name . clear();
                    }
                if (!name . empty())
                    {
                    ++counts[name];
                    }
                result . push_back({.name = std::move(name), .key = {}});
                }
            for (std::size_t i = 0U; i < result . size(); ++i)
                {
                auto & [name, key] = result[i];
                key                = !name . empty() && counts . at(name) == 1U ? "name:" + name : "index:" + std::to_string(i);
                if (name . empty())
                    {
                    name = std::string(label) + " " + std::to_string(i + 1U);
                    }
                }
            return result;
            }

        GltfAsset read_scene(cgltf_data const & data, MaterialReader & materials)
            {
            auto const reflect  = XMMatrixScaling(1.0F, 1.0F, -1.0F);
            constexpr auto identity = XMFLOAT4X4(
                                             1.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             1.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             1.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             0.0F,
                                             1.0F
                                            );
            std::vector <std::size_t>                     bases(data . meshes_count);
            std::vector <std::string>                     names(data . meshes_count);
            std::unordered_map <std::string, std::size_t> name_counts;
            std::size_t                                   total_primitives = 0U;
            for (std::size_t index = 0U; index < data . meshes_count; ++index)
                {
                bases[index] = total_primitives;
                names[index] = decoded_json_string(data . meshes[index] . name);
                if (!names[index] . empty())
                    {
                    ++name_counts[names[index]];
                    }
                if (data . meshes[index] . primitives_count > max_vertices - total_primitives)
                    {
                    throw std::runtime_error("The glTF file exceeds the primitive count limit.");
                    }
                total_primitives += data . meshes[index] . primitives_count;
                }

            struct PendingNode
                {
                cgltf_node const *          node;
                XMFLOAT4X4                  parent;
                std::optional <std::size_t> parent_node;
                };
            std::vector <PendingNode> pending;
            auto const * scene = data . scene;
            if (scene == nullptr && data . scenes_count != 0U)
                {
                scene = data . scenes;
                }
            if (scene != nullptr)
                {
                for (std::size_t index = scene -> nodes_count; index != 0U; --index)
                    {
                    pending . push_back({.node = scene -> nodes[index - 1U], .parent = identity, .parent_node = {}});
                    }
                }
            else
                {
                for (std::size_t index = data . nodes_count; index != 0U; --index)
                    {
                    if (data . nodes[index - 1U] . parent == nullptr)
                        {
                        pending . push_back({.node = &data . nodes[index - 1U], .parent = identity, .parent_node = {}});
                        }
                    }
                }

            GltfAsset result;
            result . meshes . resize(total_primitives);
            result . material_sources . resize(total_primitives);
            result . mesh_sources . resize(data . meshes_count);
            auto const mesh_sources     = identify_sources(std::span <cgltf_mesh const>(data . meshes, data . meshes_count), "Mesh");
            auto const material_sources = identify_sources(
                                                           std::span <cgltf_material const>(data . materials, data . materials_count),
                                                           "Material"
                                                          );
            std::unordered_map <cgltf_material const *, std::shared_ptr <SurfaceMaterial const>> surfaces;
            std::vector <std::uint8_t>                                                           visited(data . nodes_count);
            std::size_t                                                                          vertices = 0U;
            std::size_t                                                                          indices  = 0U;
            while (!pending . empty())
                {
                auto const [node, parent, parent_node] = pending . back();
                pending . pop_back();
                auto const node_index = cgltf_node_index(&data, node);
                if (visited[node_index] != 0U)
                    {
                    throw std::runtime_error("A glTF scene references a node more than once.");
                    }
                visited[node_index] = 1U;

                std::array < float, 16U > source{};
                cgltf_node_transform_local(node, source . data());
                XMFLOAT4X4 const local(source . data());
                XMFLOAT4X4       world{};
                auto const       converted = reflect * XMLoadFloat4x4(&local) * reflect;
                auto const       transform = converted * XMLoadFloat4x4(&parent);
                XMStoreFloat4x4(&world, transform);
                if (!finite_affine(local) || !finite_affine(world))
                    {
                    throw std::runtime_error("A glTF node has an invalid affine transform.");
                    }
                if (node -> skin != nullptr || node -> has_mesh_gpu_instancing != 0)
                    {
                    throw std::runtime_error("glTF skins and EXT_mesh_gpu_instancing are unsupported.");
                    }

                GltfNode imported{.name = decoded_json_string(node -> name), .parent = parent_node, .mesh = {}, .transform = {}};
                XMStoreFloat4x4(&imported . transform, converted);
                if (node -> mesh != nullptr)
                    {
                    if (float const determinant = XMVectorGetX(XMMatrixDeterminant(transform));
                        !std::isfinite(determinant) || determinant == 0.0F)
                        {
                        throw std::runtime_error("An imported glTF mesh has a singular transform.");
                        }
                    auto const   source_mesh = cgltf_mesh_index(&data, node -> mesh);
                    auto const & mesh_name   = names[source_mesh];
                    auto         name        = imported . name;
                    if (name . empty())
                        {
                        name = mesh_name;
                        }
                    if (name . empty())
                        {
                        name = "Mesh " + std::to_string(node_index + 1U);
                        }
                    imported . name     = name;
                    imported . mesh     = source_mesh;
                    auto & catalog_mesh = result . mesh_sources[source_mesh];
                    catalog_mesh . name = mesh_sources[source_mesh] . name;
                    catalog_mesh . key  = mesh_sources[source_mesh] . key;
                    auto const base     = bases[source_mesh];
                    for (std::size_t index = 0U; index < node -> mesh -> primitives_count; ++index)
                        {
                        auto const mesh_index = base + index;
                        if (auto & mesh = result . meshes[mesh_index]; mesh == nullptr)
                            {
                            auto const & source_primitive = node -> mesh -> primitives[index];
                            auto const   [surface, fresh] = surfaces . try_emplace(source_primitive . material);
                            if (fresh)
                                {
                                surface -> second = std::make_shared <SurfaceMaterial const>(materials . read(source_primitive . material));
                                }
                            auto primitive = read_mesh(source_primitive, *surface -> second);
                            catalog_mesh . primitives . push_back(mesh_index);
                            auto const material_identity = source_primitive . material != nullptr ?
                                    material_sources[cgltf_material_index(&data, source_primitive . material)] :
                                    SourceIdentity{.name = "Default material", .key = "default"};
                            result . material_sources[mesh_index] = {
                                    .name = material_identity . name,
                                    .key = material_identity . key,
                                    .surface = surface -> second
                                    };
                            primitive -> source_mesh_name         = mesh_name;
                            primitive -> source_primitive_index   = index;
                            primitive -> source_name_unique       = !mesh_name . empty() && name_counts . at(mesh_name) == 1U &&
                                                                    std::ranges::none_of(
                                                                                         mesh_name,
                                                                                         [](unsigned char const value) { return value < 32U; }
                                                                                        );
                            mesh = std::move(primitive);
                            if (mesh -> vertices . size() > max_vertices - vertices || mesh -> indices . size() > max_indices - indices)
                                {
                                throw std::runtime_error("The glTF scene exceeds the importer geometry limit.");
                                }
                            vertices += mesh -> vertices . size();
                            indices  += mesh -> indices . size();
                            }
                        result . instances . push_back(
                                                       {
                                                       .name = node -> mesh -> primitives_count == 1U ?
                                                           name :
                                                           name + " / " + std::to_string(index + 1U),
                                                       .mesh = mesh_index,
                                                       .transform = world
                                                       }
                                                      );
                        }
                    }

                if (imported . name . empty())
                    {
                    imported . name = "Node " + std::to_string(node_index + 1U);
                    }
                auto const imported_index = result . nodes . size();
                result . nodes . push_back(std::move(imported));
                for (std::size_t index = node -> children_count; index != 0U; --index)
                    {
                    pending . push_back({.node = node -> children[index - 1U], .parent = world, .parent_node = imported_index});
                    }
                }

            if (result . instances . empty())
                {
                throw std::runtime_error("The selected glTF scene has no triangle meshes.");
                }
            auto const image_sources = identify_sources(std::span <cgltf_image const>(data . images, data . images_count), "Texture");
            for (std::size_t i = 0U; i < materials . images() . size(); ++i)
                {
                if (auto const & image = materials . images()[i])
                    {
                    result . images . push_back({.image = image, .name = image_sources[i] . name, .key = image_sources[i] . key});
                    }
                }
            return result;
            }
        } // namespace

    GltfAsset load_gltf(
            std::filesystem::path const & path,
            GltfSourceFile const &        observe,
            bool                          include_unused_external_images
            ) try
        {
        auto const bytes = read_bytes(path, max_payload_bytes);
        if (observe)
            {
            observe(path . filename(), bytes);
            }
        constexpr cgltf_options options{};
        cgltf_data *        parsed = nullptr;
        if (auto const result = cgltf_parse(&options, bytes . data(), bytes . size(), &parsed); result != cgltf_result_success)
            {
            throw std::runtime_error(parse_error(result));
            }
        std::vector <Bytes>                                       buffers;
        std::unique_ptr <cgltf_data, decltype(&cgltf_free)> const data(parsed, &cgltf_free);
        if (decoded_json_string(data -> asset . version) != "2.0" ||
            (data -> asset . min_version != nullptr && decoded_json_string(data -> asset . min_version) != "2.0"))
            {
            throw std::runtime_error("Only glTF asset version 2.0 is supported.");
            }
        constexpr std::string_view supported_extensions[]{
                "KHR_materials_emissive_strength",
                "KHR_materials_ior",
                "KHR_materials_specular",
                "KHR_materials_clearcoat",
                "KHR_materials_sheen",
                "KHR_materials_transmission",
                "KHR_materials_volume",
                "KHR_materials_diffuse_transmission",
                "KHR_materials_dispersion",
                "KHR_materials_unlit",
                // Asset metadata does not affect rendering. Accept both the archived and current names.
                "KHR_xmp",
                "KHR_xmp_json_ld",
                };
        for (auto const * extension : std::span(data -> extensions_required, data -> extensions_required_count))
            {
            if (auto const name = decoded_json_string(extension); !std::ranges::contains(supported_extensions, name))
                {
                throw std::runtime_error("Required glTF extension is unsupported: " + name);
                }
            }
        for (auto const * extension : std::span(data -> extensions_used, data -> extensions_used_count))
            {
            if (auto const name = decoded_json_string(extension);
                name . starts_with("KHR_materials_") && !std::ranges::contains(supported_extensions, name))
                {
                core::log_format(
                                 core::LogLevel::Warning,
                                 "assets",
                                 "glTF optional material extension {} is unsupported. Using supported material inputs.",
                                 name
                                );
                }
            }
        if (std::ranges::any_of(
                                std::span(data -> materials, data -> materials_count),
                                [](cgltf_material const & material)
                                    {
                                    return material . has_ior != 0 && material . ior . ior == 0.0F &&
                                           material . has_transmission != 0 && material . transmission . transmission_factor > 0.0F;
                                    }
                               ))
            {
            core::log(
                      core::LogLevel::Warning,
                      "assets",
                      "glTF IOR zero uses reflection-only compatibility mode for specular transmission."
                     );
            }
        SourcePayload payload(path . parent_path(), observe);
        load_buffers(*data, payload, buffers);
        check_accessors(*data);
        if (auto const result = cgltf_validate(data . get()); result != cgltf_result_success)
            {
            throw std::runtime_error(parse_error(result));
            }
        MaterialReader materials(*data, payload);
        auto           asset = read_scene(*data, materials);
        if (include_unused_external_images)
            {
            for (auto const & image : std::span(data -> images, data -> images_count))
                {
                payload . include_external(image . uri);
                }
            }
        core::log_path(core::LogLevel::Info, "assets", "Loaded glTF asset", path);
        return asset;
        }
    catch (std::exception const & error)
        {
        core::log_path(core::LogLevel::Error, "assets", "Could not load glTF asset", path, error . what());
        throw;
        }
    } // namespace tajs::assets
