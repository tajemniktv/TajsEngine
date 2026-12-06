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

        std::string utf8_path(const std::filesystem::path & path)
            {
            const auto value = path . u8string();
            return {reinterpret_cast <const char *>(value . data()), value . size()};
            }

        Bytes read_bytes(const std::filesystem::path & path, std::size_t limit)
            {
            std::ifstream input(path, std::ios::binary | std::ios::ate);
            if (!input)
                {
                throw std::runtime_error("Could not open glTF source or a referenced local file: " + utf8_path(path));
                }
            const auto size = input . tellg();
            if (size < 0 || static_cast <std::uint64_t>(size) > limit)
                {
                throw std::runtime_error("A glTF file exceeds the importer payload limit.");
                }
            Bytes bytes(static_cast <std::size_t>(size));
            input . seekg(0);
            if (!input . read(reinterpret_cast <char *>(bytes . data()), static_cast <std::streamsize>(bytes . size())))
                {
                throw std::runtime_error("Could not read glTF source or a referenced local file.");
                }
            return bytes;
            }

        int hex_digit(char digit)
            {
            constexpr std::string_view digits = "0123456789abcdef";
            const auto                 found  = digits . find(digit >= 'A' && digit <= 'F' ? static_cast <char>(digit - 'A' + 'a') : digit);
            return found == std::string_view::npos ? -1 : static_cast <int>(found);
            }

        std::string decoded_json_string(const char * value)
            {
            if (value == nullptr)
                {
                return {};
                }
            std::u8string          result;
            const std::string_view source(value);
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
                if (const auto escape = escapes . find(source[index]); escape != std::string_view::npos)
                    {
                    result . push_back(replacements[escape]);
                    continue;
                    }
                const auto read_code_unit = [&]
                    {
                    if (source[index] != 'u' || source . size() - index <= 4U)
                        {
                        throw std::runtime_error("A glTF JSON string contains an invalid escape.");
                        }
                    unsigned code_unit = 0U;
                    for (unsigned hex = 0U; hex < 4U; ++hex)
                        {
                        const int digit = hex_digit(source[++index]);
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
                    if (source . size() - index <= 2 || source[index + 1] != '\\')
                        {
                        throw std::runtime_error("A glTF JSON string contains an unpaired surrogate.");
                        }
                    index += 2;
                    const auto tail = read_code_unit();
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
                    const unsigned tail_bytes = code_point <= 0x7ffU ? 1U : code_point <= 0xffffU ? 2U : 3U;
                    const unsigned leading    = tail_bytes == 1U ? 0xc0U : tail_bytes == 2U ? 0xe0U : 0xf0U;
                    result . push_back(static_cast <char8_t>(leading | (code_point >> (tail_bytes * 6U))));
                    for (unsigned tail = tail_bytes; tail > 0U; --tail)
                        {
                        result . push_back(static_cast <char8_t>(0x80U | ((code_point >> ((tail - 1U) * 6U)) & 0x3fU)));
                        }
                    }
                }
            return {reinterpret_cast <const char *>(result . data()), result . size()};
            }

        std::filesystem::path relative_uri_path(std::string_view uri)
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
                    const int high = hex_digit(uri[index + 1U]);
                    const int low  = hex_digit(uri[index + 2U]);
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
            const auto path = std::filesystem::path(std::u8string(decoded . begin(), decoded . end()));
            if (path . empty() || path . has_root_path())
                {
                throw std::runtime_error("A glTF external reference must be a local relative path.");
                }
            return path;
            }

        Bytes decode_data_uri(std::string_view uri, std::size_t limit)
            {
            constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
            const auto                 comma    = uri . find(',');
            if (comma == std::string_view::npos || !uri . substr(0U, comma) . ends_with(";base64"))
                {
                throw std::runtime_error("Expected a base64 glTF data URI.");
                }
            auto       encoded    = uri . substr(comma + 1U);
            const auto coded_size = encoded . size();
            if (const auto padding = encoded . find('='); padding != std::string_view::npos)
                {
                const auto suffix = encoded . substr(padding);
                if (coded_size % 4U != 0U || (suffix != "=" && suffix != "=="))
                    {
                    throw std::runtime_error("Malformed base64 padding in a glTF data URI.");
                    }
                encoded = encoded . substr(0U, padding);
                }
            if (encoded . size() % 4U == 1U)
                {
                throw std::runtime_error("Malformed base64 length in a glTF data URI.");
                }
            const auto decoded_size = encoded . size() / 4U * 3U + encoded . size() % 4U * 3U / 4U;
            if (decoded_size > limit)
                {
                throw std::runtime_error("A glTF data URI exceeds the importer payload limit.");
                }
            Bytes decoded;
            decoded . reserve(decoded_size);
            unsigned bits  = 0U;
            unsigned value = 0U;
            for (const char character : encoded)
                {
                const auto digit = alphabet . find(character);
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
                explicit SourcePayload(std::filesystem::path directory, const GltfSourceFile & observe)
                    : directory_(std::move(directory)),
                      observe_(observe) {}

                Bytes read(const char * value)
                    {
                    const auto uri = decoded_json_string(value);
                    if (uri . starts_with("data:"))
                        {
                        auto bytes = decode_data_uri(uri, remaining_);
                        remaining_ -= bytes . size();
                        return bytes;
                        }
                    const auto path  = relative_uri_path(uri);
                    auto       bytes = read_bytes(directory_ / path, remaining_);
                    if (observe_)
                        {
                        const auto name = path . lexically_normal();
                        observe_(name, bytes);
                        observed_ . insert(name);
                        }
                    remaining_ -= bytes . size();
                    return bytes;
                    }

                Bytes copy(const std::uint8_t * data, std::size_t size)
                    {
                    if (size > remaining_)
                        {
                        throw std::runtime_error("Embedded glTF images exceed the importer payload limit.");
                        }
                    remaining_ -= size;
                    return {data, data + size};
                    }

                void include_external(const char * value)
                    {
                    const auto uri = decoded_json_string(value);
                    if (!observe_ || uri . empty() || uri . starts_with("data:"))
                        return;
                    const auto path = relative_uri_path(uri) . lexically_normal();
                    if (!observed_ . contains(path))
                        static_cast <void>(read(value));
                    }

            private:
                std::filesystem::path                      directory_;
                const GltfSourceFile &                     observe_;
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
                if (buffer . uri)
                    {
                    buffers[index] = payload . read(buffer . uri);
                    if (buffers[index] . size() < buffer . size)
                        {
                        throw std::runtime_error("A glTF buffer is shorter than declared.");
                        }
                    buffer . data = buffers[index] . data();
                    }
                else if (index == 0U && data . bin && data . bin_size >= buffer . size)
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
                const cgltf_buffer_view & view,
                std::size_t               offset,
                std::size_t               stride,
                std::size_t               count,
                std::size_t               element,
                std::size_t               component
                )
            {
            const bool aligned = component != 0U && offset % component == 0U && view . offset % component == 0U &&
                                 stride % component == 0U;
            if (!aligned || count == 0U || offset > view . size || element > view . size - offset || stride < element ||
                count - 1U > (view . size - offset - element) / stride)
                {
                throw std::runtime_error("A glTF accessor is misaligned or exceeds its buffer view.");
                }
            }

        void check_accessors(const cgltf_data & data)
            {
            for (const auto & view : std::span(data . buffer_views, data . buffer_views_count))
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
            for (const auto & accessor : std::span(data . accessors, data . accessors_count))
                {
                const auto size      = cgltf_calc_size(accessor . type, accessor . component_type);
                const auto component = cgltf_component_size(accessor . component_type);
                if (accessor . type == cgltf_type_invalid || size == 0U || component == 0U || accessor . count == 0U ||
                    accessor . count > max_indices || (accessor . normalized != 0 && accessor . component_type == cgltf_component_type_r_32f))
                    {
                    throw std::runtime_error("A glTF accessor has invalid element storage.");
                    }
                if (accessor . buffer_view)
                    {
                    check_span(*accessor . buffer_view, accessor . offset, accessor . stride, accessor . count, size, component);
                    }
                if (accessor . is_sparse != 0)
                    {
                    const auto & sparse     = accessor . sparse;
                    const auto   index_size = cgltf_component_size(sparse . indices_component_type);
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
                bool                 normalized,
                std::size_t          offset,
                std::size_t          count
                )
            {
            cgltf_accessor result{};
            result . buffer_view    = view;
            result . type           = type;
            result . component_type = component;
            result . normalized     = normalized;
            result . offset         = offset;
            result . count          = count;
            result . stride         = cgltf_calc_size(type, component);
            return result;
            }

        std::vector <std::uint32_t> read_indices(const cgltf_accessor & accessor)
            {
            std::vector <std::uint32_t> indices(accessor . count);
            auto                        base = accessor;
            base . is_sparse                 = false;
            if (base . buffer_view && cgltf_accessor_unpack_indices(&base, indices . data(), sizeof(indices . front()), indices . size()) !=
                indices . size())
                {
                throw std::runtime_error("Could not decode glTF indices.");
                }
            if (accessor . is_sparse != 0)
                {
                const auto & sparse          = accessor . sparse;
                const auto   offset_accessor = view_accessor(
                                                             sparse . indices_buffer_view,
                                                             cgltf_type_scalar,
                                                             sparse . indices_component_type,
                                                             false,
                                                             sparse . indices_byte_offset,
                                                             sparse . count
                                                            );
                const auto value_accessor = view_accessor(
                                                          sparse . values_buffer_view,
                                                          cgltf_type_scalar,
                                                          accessor . component_type,
                                                          false,
                                                          sparse . values_byte_offset,
                                                          sparse . count
                                                         );
                const auto offsets = read_indices(offset_accessor);
                const auto values  = read_indices(value_accessor);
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

        std::vector <float> read_attribute(const cgltf_accessor & accessor, cgltf_type type, std::size_t count)
            {
            if (accessor . type != type || accessor . count != count)
                {
                throw std::runtime_error("A glTF vertex attribute has an unexpected type or count.");
                }
            const auto          components = cgltf_num_components(type);
            std::vector <float> values(count * components);
            auto                base = accessor;
            base . is_sparse         = false;
            if (cgltf_accessor_unpack_floats(&base, values . data(), values . size()) != values . size())
                {
                throw std::runtime_error("Could not decode a glTF vertex attribute.");
                }
            if (accessor . is_sparse != 0)
                {
                const auto & sparse          = accessor . sparse;
                const auto   offset_accessor = view_accessor(
                                                             sparse . indices_buffer_view,
                                                             cgltf_type_scalar,
                                                             sparse . indices_component_type,
                                                             false,
                                                             sparse . indices_byte_offset,
                                                             sparse . count
                                                            );
                const auto value_accessor = view_accessor(
                                                          sparse . values_buffer_view,
                                                          type,
                                                          accessor . component_type,
                                                          accessor . normalized != 0,
                                                          sparse . values_byte_offset,
                                                          sparse . count
                                                         );
                const auto offsets      = read_indices(offset_accessor);
                const auto replacements = read_attribute(value_accessor, type, sparse . count);
                for (std::size_t index = 0U; index < offsets . size(); ++index)
                    {
                    if (offsets[index] >= count || (index != 0U && offsets[index] <= offsets[index - 1U]))
                        {
                        throw std::runtime_error("Invalid glTF sparse accessor offsets.");
                        }
                    std::copy_n(replacements . data() + index * components, components, values . data() + offsets[index] * components);
                    }
                }
            if (!std::ranges::all_of(values, [](float value) { return std::isfinite(value); }))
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
                MaterialReader(const cgltf_data & data, SourcePayload & payload)
                    : data_(data),
                      payload_(payload),
                      images_(data . images_count) {}

                const auto & images() const { return images_; }

                SurfaceMaterial read(const cgltf_material * source)
                    {
                    SurfaceMaterial material;
                    material . base_color   = {1.0f, 1.0f, 1.0f};
                    material . roughness    = 1.0f;
                    material . metallic     = 1.0f;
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
                    const auto & pbr              = source -> pbr_metallic_roughness;
                    material . base_color         = {pbr . base_color_factor[0], pbr . base_color_factor[1], pbr . base_color_factor[2]};
                    material . opacity            = pbr . base_color_factor[3];
                    material . roughness          = pbr . roughness_factor;
                    material . metallic           = pbr . metallic_factor;
                    material . double_sided       = source -> double_sided != 0;
                    material . alpha_cutoff       = source -> alpha_mode == cgltf_alpha_mode_mask ? source -> alpha_cutoff : 0.0f;
                    material . normal_scale       = source -> normal_texture . texture != nullptr ? source -> normal_texture . scale : 1.0f;
                    material . occlusion_strength = source -> occlusion_texture . texture != nullptr ?
                            source -> occlusion_texture . scale : 1.0f;
                    material . unlit              = source -> unlit != 0;
                    const float strength          = source -> has_emissive_strength != 0 ?
                            source -> emissive_strength . emissive_strength : 1.0f;
                    if (!std::isfinite(strength) || strength < 0.0f)
                        {
                        throw std::runtime_error("A glTF emissive strength must be finite and nonnegative.");
                        }
                    material . emission = {
                            source -> emissive_factor[0] * strength,
                            source -> emissive_factor[1] * strength,
                            source -> emissive_factor[2] * strength
                            };

                    const std::array unit_values{
                            material . base_color . x,
                            material . base_color . y,
                            material . base_color . z,
                            material . opacity,
                            material . roughness,
                            material . metallic,
                            material . occlusion_strength
                            };
                    const std::array emission{material . emission . x, material . emission . y, material . emission . z};
                    if (!std::ranges::all_of(unit_values, [](float x) { return x >= 0.0f && x <= 1.0f; }) ||
                        !std::ranges::all_of(emission, [](float x) { return std::isfinite(x) && x >= 0.0f; }) ||
                        !std::isfinite(material . normal_scale) || !std::isfinite(material . alpha_cutoff) || material . alpha_cutoff < 0.0f)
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
                void read_optical_extensions(const cgltf_material & source, SurfaceMaterial & material)
                    {
                    const auto color = [](const float (& factor)[3]) { return XMFLOAT3{factor[0], factor[1], factor[2]}; };
                    if (source . has_ior != 0)
                        {
                        material . index_of_refraction = source . ior . ior;
                        }
                    if (source . has_specular != 0)
                        {
                        const auto & specular             = source . specular;
                        material . specular_factor        = specular . specular_factor;
                        material . specular_color         = color(specular . specular_color_factor);
                        material . specular_texture       = texture(specular . specular_texture);
                        material . specular_color_texture = texture(specular . specular_color_texture);
                        }
                    if (source . has_clearcoat != 0)
                        {
                        const auto & coat            = source . clearcoat;
                        material . coat              = coat . clearcoat_factor;
                        material . coat_roughness    = coat . clearcoat_roughness_factor;
                        material . coat_normal_scale = coat . clearcoat_normal_texture . texture != nullptr ?
                                                           coat . clearcoat_normal_texture . scale :
                                                           1.0f;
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
                        const auto & volume          = source . volume;
                        material . thickness_m       = volume . thickness_factor;
                        material . attenuation_color = color(volume . attenuation_color);
                        if (!(volume . attenuation_distance > 0.0f) || !std::isfinite(volume . attenuation_distance))
                            {
                            throw std::runtime_error("A glTF volume needs a positive attenuation distance.");
                            }
                        // cgltf represents the omitted (infinite) distance by FLT_MAX.
                        material . attenuation_distance_m = volume . attenuation_distance == std::numeric_limits <float>::max() ?
                                                                0.0f :
                                                                volume . attenuation_distance;
                        material . thickness_texture = texture(volume . thickness_texture);
                        }
                    if (source . has_diffuse_transmission != 0)
                        {
                        const auto & diffuse                          = source . diffuse_transmission;
                        material . diffuse_transmission               = diffuse . diffuse_transmission_factor;
                        material . diffuse_transmission_color         = color(diffuse . diffuse_transmission_color_factor);
                        material . diffuse_transmission_texture       = texture(diffuse . diffuse_transmission_texture);
                        material . diffuse_transmission_color_texture = texture(diffuse . diffuse_transmission_color_texture);
                        }
                    if (source . has_dispersion != 0)
                        {
                        material . dispersion = source . dispersion . dispersion;
                        }

                    const std::array normalized{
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
                    const std::array positive{
                            material . specular_color . x,
                            material . specular_color . y,
                            material . specular_color . z,
                            material . thickness_m,
                            material . dispersion
                            };
                    const float ior = material . index_of_refraction;
                    if (!std::ranges::all_of(normalized, [](float x) { return x >= 0.0f && x <= 1.0f; }) ||
                        !std::ranges::all_of(positive, [](float x) { return std::isfinite(x) && x >= 0.0f; }) ||
                        !std::isfinite(ior) || (ior != 0.0f && ior < 1.0f) || !std::isfinite(material . coat_normal_scale))
                        {
                        throw std::runtime_error("A glTF material extension has an out-of-range factor.");
                        }
                    }

                std::shared_ptr <const ImageAsset> image(const cgltf_image & source)
                    {
                    auto & entry = images_[cgltf_image_index(&data_, &source)];
                    if (!entry)
                        {
                        auto value = std::make_shared <ImageAsset>();
                        if (source . uri && source . buffer_view == nullptr)
                            {
                            value -> encoded = payload_ . read(source . uri);
                            }
                        else if (source . uri == nullptr && source . buffer_view && source . buffer_view -> size != 0U)
                            {
                            value -> encoded = payload_ . copy(cgltf_buffer_view_data(source . buffer_view), source . buffer_view -> size);
                            }
                        else
                            {
                            throw std::runtime_error("A glTF image needs a URI or an embedded buffer view.");
                            }
                        constexpr std::array <std::uint8_t, 8U> png{0x89U, 0x50U, 0x4eU, 0x47U, 0x0dU, 0x0aU, 0x1aU, 0x0aU};
                        constexpr std::array <std::uint8_t, 3U> jpeg{0xffU, 0xd8U, 0xffU};
                        const auto                             is_png = value -> encoded . size() >= png . size() && std::ranges::equal(
                                                                             png,
                                                                             value -> encoded | std::views::take(png . size())
                                                                            );
                        const auto is_jpeg = value -> encoded . size() >= jpeg . size() && std::ranges::equal(
                                                  jpeg,
                                                  value -> encoded | std::views::take(jpeg . size())
                                                 );
                        const std::string_view mime = source . mime_type != nullptr ? source . mime_type : "";
                        if ((!is_png && !is_jpeg) || (!mime . empty() && !((is_png && mime == "image/png") ||
                                                                           (is_jpeg && mime == "image/jpeg"))))
                            {
                            throw std::runtime_error("Only matching core PNG and JPEG glTF images are supported.");
                            }
                        entry = std::move(value);
                        }
                    return entry;
                    }

                TextureBinding texture(const cgltf_texture_view & source)
                    {
                    if (source . texture == nullptr)
                        {
                        return {};
                        }
                    if (source . texture -> image == nullptr || source . has_transform != 0 || source . texcoord < 0 || source . texcoord > 1)
                        {
                        throw std::runtime_error("glTF textures require a core image and untransformed TEXCOORD_0 or TEXCOORD_1.");
                        }
                    TextureBinding binding{image(*source . texture -> image), static_cast <unsigned>(source . texcoord)};
                    if (const cgltf_sampler * sampler = source . texture -> sampler)
                        {
                        binding . address_u = address_mode(sampler -> wrap_s);
                        binding . address_v = address_mode(sampler -> wrap_t);
                        }
                    return binding;
                    }

                const cgltf_data &                               data_;
                SourcePayload &                                  payload_;
                std::vector <std::shared_ptr <const ImageAsset>> images_;
            };

        XMVECTOR normalized_or(XMVECTOR value, XMVECTOR fallback)
            {
            const float length_squared = XMVectorGetX(XMVector3LengthSq(value));
            return std::isfinite(length_squared) && length_squared > 1e-20f ? value / std::sqrt(length_squared) : fallback;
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
                const auto origin = XMLoadFloat3(&a . position);
                const auto normal = normalized_or(
                                                  XMVector3Cross(
                                                                 XMLoadFloat3(&b . position) - origin,
                                                                 XMLoadFloat3(&c . position) - origin
                                                                ),
                                                  XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)
                                                 );
                XMStoreFloat3(&a . normal, normal);
                b . normal = c . normal = a . normal;
                flat . insert(flat . end(), {a, b, c});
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
                    const auto  a           = mesh . indices[index];
                    const auto  b           = mesh . indices[index + 1U];
                    const auto  c           = mesh . indices[index + 2U];
                    const auto  va          = mesh . vertices[a];
                    const auto  vb          = mesh . vertices[b];
                    const auto  vc          = mesh . vertices[c];
                    const auto  uv_a        = texcoord == 0U ? va . uv : va . uv1;
                    const auto  uv_b        = texcoord == 0U ? vb . uv : vb . uv1;
                    const auto  uv_c        = texcoord == 0U ? vc . uv : vc . uv1;
                    const float u1          = uv_b . x - uv_a . x, u2 = uv_c . x - uv_a . x;
                    const float v1          = uv_b . y - uv_a . y, v2 = uv_c . y - uv_a . y;
                    const float determinant = u1 * v2 - u2 * v1;
                    if (!std::isfinite(determinant) || std::abs(determinant) < 1e-12f)
                        {
                        continue;
                        }
                    const auto edge_a    = XMLoadFloat3(&vb . position) - XMLoadFloat3(&va . position);
                    const auto edge_b    = XMLoadFloat3(&vc . position) - XMLoadFloat3(&va . position);
                    const auto tangent   = (edge_a * v2 - edge_b * v1) / determinant;
                    const auto bitangent = (edge_b * u1 - edge_a * u2) / determinant;
                    for (const auto corner : {a, b, c})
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
                const auto normal     = XMLoadFloat3(&vertex . normal);
                const auto axis       = std::abs(vertex . normal . x) < 0.8f ? XMVectorSet(1.0f, 0.0f, 0.0f, 0.0f) : XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f);
                const auto fallback   = XMVector3Normalize(XMVector3Cross(axis, normal));
                auto       tangent    = fallback;
                float      handedness = 1.0f;
                if (has_texture_coordinates)
                    {
                    const auto sum       = XMLoadFloat3(&sums[index] . tangent);
                    const auto projected = sum - normal * XMVector3Dot(sum, normal);
                    tangent              = normalized_or(projected, fallback);
                    const auto bitangent = XMLoadFloat3(&sums[index] . bitangent);
                    handedness           = XMVectorGetX(XMVector3Dot(XMVector3Cross(normal, tangent), bitangent)) < 0.0f ? -1.0f : 1.0f;
                    }
                XMStoreFloat4(&vertex . tangent, XMVectorSetW(tangent, handedness));
                }
            }

        std::shared_ptr <MeshAsset> read_mesh(const cgltf_primitive & primitive, const SurfaceMaterial & material)
            {
            if (primitive . type != cgltf_primitive_type_triangles || primitive . has_draco_mesh_compression != 0 ||
                primitive . targets_count != 0U)
                {
                throw std::runtime_error("Only static, uncompressed glTF triangle primitives are supported.");
                }
            if (cgltf_find_accessor(&primitive, cgltf_attribute_type_color, 0))
                {
                throw std::runtime_error("glTF COLOR_0 vertex colors are unsupported.");
                }
            const auto * positions = cgltf_find_accessor(&primitive, cgltf_attribute_type_position, 0);
            const auto * normals   = cgltf_find_accessor(&primitive, cgltf_attribute_type_normal, 0);
            const auto * tangents  = cgltf_find_accessor(&primitive, cgltf_attribute_type_tangent, 0);
            const auto * uv0       = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 0);
            const auto * uv1       = cgltf_find_accessor(&primitive, cgltf_attribute_type_texcoord, 1);
            if (positions == nullptr || positions -> component_type != cgltf_component_type_r_32f || positions -> count > max_vertices)
                {
                throw std::runtime_error("A glTF primitive needs a supported floating-point POSITION accessor.");
                }
            const auto vertex_count = positions -> count;
            auto       mesh         = std::make_shared <MeshAsset>();
            mesh -> texcoord_mask   = static_cast <std::uint8_t>((uv0 != nullptr ? 1U : 0U) | (uv1 != nullptr ? 2U : 0U));
            mesh -> vertices . resize(vertex_count);
            for (const auto * binding : {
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
            const auto index_count = primitive . indices != nullptr ? primitive . indices -> count : vertex_count;
            if (index_count < 3U || index_count % 3U != 0U || index_count > max_indices)
                {
                throw std::runtime_error("A glTF triangle primitive needs a nonempty, complete index stream.");
                }
            if (primitive . indices)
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
            if (std::ranges::any_of(mesh -> indices, [vertex_count](std::uint32_t index) { return index >= vertex_count; }))
                {
                throw std::runtime_error("A glTF primitive index is out of range.");
                }
            for (std::size_t index = 0U; index < mesh -> indices . size(); index += 3U)
                {
                std::swap(mesh -> indices[index + 1U], mesh -> indices[index + 2U]);
                }

            {
                const auto  values   = read_attribute(*positions, cgltf_type_vec3, vertex_count);
                const float infinity = std::numeric_limits <float>::infinity();
                auto        minimum  = XMVectorReplicate(infinity);
                auto        maximum  = XMVectorReplicate(-infinity);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    mesh -> vertices[index] . position = {values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U]};
                    const auto point                   = XMLoadFloat3(&mesh -> vertices[index] . position);
                    minimum                            = XMVectorMin(minimum, point);
                    maximum                            = XMVectorMax(maximum, point);
                    }
                XMStoreFloat3(&mesh -> min, minimum);
                XMStoreFloat3(&mesh -> max, maximum);
            }
            if (normals)
                {
                if (normals -> component_type != cgltf_component_type_r_32f)
                    {
                    throw std::runtime_error("A glTF NORMAL accessor must use floating-point components.");
                    }
                const auto values = read_attribute(*normals, cgltf_type_vec3, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    const auto normal = XMVectorSet(values[index * 3U], values[index * 3U + 1U], -values[index * 3U + 2U], 0.0f);
                    XMStoreFloat3(&mesh -> vertices[index] . normal, normalized_or(normal, XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f)));
                    }
                }
            for (const auto [source, member] : {std::pair{uv0, &MeshVertex::uv}, std::pair{uv1, &MeshVertex::uv1}})
                {
                if (source == nullptr)
                    {
                    continue;
                    }
                const auto component = source -> component_type;
                if (component != cgltf_component_type_r_32f &&
                    !(source -> normalized != 0 && (component == cgltf_component_type_r_8u || component == cgltf_component_type_r_16u)))
                    {
                    throw std::runtime_error("A glTF UV accessor must use float or normalized unsigned components.");
                    }
                const auto values = read_attribute(*source, cgltf_type_vec2, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    mesh -> vertices[index] .* member = {values[index * 2U], values[index * 2U + 1U]};
                    }
                }
            mesh -> tangent_texcoord = material . normal_texture . image ?
                                           material . normal_texture . texcoord :
                                           (uv0 || uv1 == nullptr || (normals && tangents) ? 0U : 1U);
            if (normals && tangents)
                {
                if (tangents -> component_type != cgltf_component_type_r_32f)
                    {
                    throw std::runtime_error("A glTF TANGENT accessor must use floating-point components.");
                    }
                const auto values = read_attribute(*tangents, cgltf_type_vec4, vertex_count);
                for (std::size_t index = 0U; index < vertex_count; ++index)
                    {
                    const float sign = values[index * 4U + 3U];
                    if (std::abs(sign) != 1.0f)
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
                const auto channel = mesh -> tangent_texcoord;
                generate_tangents(*mesh, (channel == 0U ? uv0 : uv1) != nullptr, channel);
                }
            return mesh;
            }

        const char * parse_error(cgltf_result result)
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

        bool finite_affine(const XMFLOAT4X4 & matrix)
            {
            for (const auto & row : matrix . m)
                {
                if (!std::ranges::all_of(row, [](float value) { return std::isfinite(value); }))
                    {
                    return false;
                    }
                }
            return matrix . _14 == 0.0f && matrix . _24 == 0.0f && matrix . _34 == 0.0f && matrix . _44 == 1.0f;
            }

        struct SourceIdentity
            {
            std::string name, key;
            };

        template <class Entry> std::vector <SourceIdentity> identify_sources(std::span <const Entry> source, std::string_view label)
            {
            std::vector <SourceIdentity>                  result;
            std::unordered_map <std::string, std::size_t> counts;
            result . reserve(source . size());
            for (const auto & entry : source)
                {
                auto name = decoded_json_string(entry . name);
                if (std::ranges::any_of(name, [](unsigned char c) { return c < 32U; }))
                    name . clear();
                if (!name . empty())
                    ++counts[name];
                result . push_back({std::move(name), {}});
                }
            for (std::size_t i = 0U; i < result . size(); ++i)
                {
                auto & [name, key] = result[i];
                key                = !name . empty() && counts . at(name) == 1U ? "name:" + name : "index:" + std::to_string(i);
                if (name . empty())
                    name = std::string(label) + " " + std::to_string(i + 1U);
                }
            return result;
            }

        GltfAsset read_scene(const cgltf_data & data, MaterialReader & materials)
            {
            const auto reflect  = XMMatrixScaling(1.0f, 1.0f, -1.0f);
            const auto identity = XMFLOAT4X4(
                                             1.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             1.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             1.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             0.0f,
                                             1.0f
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
                const cgltf_node *          node;
                XMFLOAT4X4                  parent;
                std::optional <std::size_t> parent_node;
                };
            std::vector <PendingNode> pending;
            const auto * scene = data . scene;
            if (scene == nullptr && data . scenes_count != 0U)
                scene = data . scenes;
            if (scene != nullptr)
                {
                for (std::size_t index = scene -> nodes_count; index != 0U; --index)
                    {
                    pending . push_back({scene -> nodes[index - 1U], identity, {}});
                    }
                }
            else
                {
                for (std::size_t index = data . nodes_count; index != 0U; --index)
                    {
                    if (data . nodes[index - 1U] . parent == nullptr)
                        {
                        pending . push_back({&data . nodes[index - 1U], identity, {}});
                        }
                    }
                }

            GltfAsset result;
            result . meshes . resize(total_primitives);
            result . material_sources . resize(total_primitives);
            result . mesh_sources . resize(data . meshes_count);
            const auto mesh_sources     = identify_sources(std::span <const cgltf_mesh>(data . meshes, data . meshes_count), "Mesh");
            const auto material_sources = identify_sources(
                                                           std::span <const cgltf_material>(data . materials, data . materials_count),
                                                           "Material"
                                                          );
            std::unordered_map <const cgltf_material *, std::shared_ptr <const SurfaceMaterial>> surfaces;
            std::vector <std::uint8_t>                                                           visited(data . nodes_count);
            std::size_t                                                                          vertices = 0U;
            std::size_t                                                                          indices  = 0U;
            while (!pending . empty())
                {
                const auto [node, parent, parent_node] = pending . back();
                pending . pop_back();
                const auto node_index = cgltf_node_index(&data, node);
                if (visited[node_index] != 0U)
                    {
                    throw std::runtime_error("A glTF scene references a node more than once.");
                    }
                visited[node_index] = 1U;

                std::array < float, 16U > source{};
                cgltf_node_transform_local(node, source . data());
                const XMFLOAT4X4 local(source . data());
                XMFLOAT4X4       world;
                const auto       converted = reflect * XMLoadFloat4x4(&local) * reflect;
                const auto       transform = converted * XMLoadFloat4x4(&parent);
                XMStoreFloat4x4(&world, transform);
                if (!finite_affine(local) || !finite_affine(world))
                    {
                    throw std::runtime_error("A glTF node has an invalid affine transform.");
                    }
                if (node -> skin || node -> has_mesh_gpu_instancing != 0)
                    {
                    throw std::runtime_error("glTF skins and EXT_mesh_gpu_instancing are unsupported.");
                    }

                GltfNode imported{.name = decoded_json_string(node -> name), .parent = parent_node, .mesh = {}, .transform = {}};
                XMStoreFloat4x4(&imported . transform, converted);
                if (node -> mesh)
                    {
                    const float determinant = XMVectorGetX(XMMatrixDeterminant(transform));
                    if (!std::isfinite(determinant) || determinant == 0.0f)
                        {
                        throw std::runtime_error("An imported glTF mesh has a singular transform.");
                        }
                    const auto   source_mesh = cgltf_mesh_index(&data, node -> mesh);
                    const auto & mesh_name   = names[source_mesh];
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
                    const auto base     = bases[source_mesh];
                    for (std::size_t index = 0U; index < node -> mesh -> primitives_count; ++index)
                        {
                        const auto mesh_index = base + index;
                        auto &     mesh       = result . meshes[mesh_index];
                        if (!mesh)
                            {
                            const auto & source_primitive = node -> mesh -> primitives[index];
                            const auto   [surface, fresh] = surfaces . try_emplace(source_primitive . material);
                            if (fresh)
                                surface -> second = std::make_shared <const SurfaceMaterial>(materials . read(source_primitive . material));
                            auto primitive = read_mesh(source_primitive, *surface -> second);
                            catalog_mesh . primitives . push_back(mesh_index);
                            const auto material_identity = source_primitive . material != nullptr ?
                                    material_sources[cgltf_material_index(&data, source_primitive . material)] :
                                    SourceIdentity{"Default material", "default"};
                            result . material_sources[mesh_index] = {material_identity . name, material_identity . key, surface -> second};
                            primitive -> source_mesh_name         = mesh_name;
                            primitive -> source_primitive_index   = index;
                            primitive -> source_name_unique       = !mesh_name . empty() && name_counts . at(mesh_name) == 1U &&
                                                                    std::ranges::none_of(
                                                                                         mesh_name,
                                                                                         [](unsigned char value) { return value < 32U; }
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
                                                       node -> mesh -> primitives_count == 1U ?
                                                           name :
                                                           name + " / " + std::to_string(index + 1U),
                                                       mesh_index,
                                                       world
                                                       }
                                                      );
                        }
                    }

                if (imported . name . empty())
                    imported . name = "Node " + std::to_string(node_index + 1U);
                const auto imported_index = result . nodes . size();
                result . nodes . push_back(std::move(imported));
                for (std::size_t index = node -> children_count; index != 0U; --index)
                    {
                    pending . push_back({node -> children[index - 1U], world, imported_index});
                    }
                }

            if (result . instances . empty())
                {
                throw std::runtime_error("The selected glTF scene has no triangle meshes.");
                }
            const auto image_sources = identify_sources(std::span <const cgltf_image>(data . images, data . images_count), "Texture");
            for (std::size_t i = 0U; i < materials . images() . size(); ++i)
                {
                if (const auto & image = materials . images()[i])
                    result . images . push_back({image, image_sources[i] . name, image_sources[i] . key});
                }
            return result;
            }
        } // namespace

    GltfAsset load_gltf(
            const std::filesystem::path & path,
            const GltfSourceFile &        observe,
            bool                          include_unused_external_images
            ) try
        {
        const auto bytes = read_bytes(path, max_payload_bytes);
        if (observe)
            observe(path . filename(), bytes);
        const cgltf_options options{};
        cgltf_data *        parsed = nullptr;
        if (const auto result = cgltf_parse(&options, bytes . data(), bytes . size(), &parsed); result != cgltf_result_success)
            {
            throw std::runtime_error(parse_error(result));
            }
        std::vector <Bytes>                                       buffers;
        const std::unique_ptr <cgltf_data, decltype(&cgltf_free)> data(parsed, &cgltf_free);
        if (decoded_json_string(data -> asset . version) != "2.0" ||
            (data -> asset . min_version && decoded_json_string(data -> asset . min_version) != "2.0"))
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
        for (const auto * extension : std::span(data -> extensions_required, data -> extensions_required_count))
            {
            const auto name = decoded_json_string(extension);
            if (!std::ranges::contains(supported_extensions, name))
                {
                throw std::runtime_error("Required glTF extension is unsupported: " + name);
                }
            }
        for (const auto * extension : std::span(data -> extensions_used, data -> extensions_used_count))
            {
            const auto name = decoded_json_string(extension);
            if (name . starts_with("KHR_materials_") && !std::ranges::contains(supported_extensions, name))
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
                                [](const cgltf_material & material)
                                    {
                                    return material . has_ior != 0 && material . ior . ior == 0.0f &&
                                           material . has_transmission != 0 && material . transmission . transmission_factor > 0.0f;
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
        if (const auto result = cgltf_validate(data . get()); result != cgltf_result_success)
            {
            throw std::runtime_error(parse_error(result));
            }
        MaterialReader materials(*data, payload);
        auto           asset = read_scene(*data, materials);
        if (include_unused_external_images)
            {
            for (const auto & image : std::span(data -> images, data -> images_count))
                payload . include_external(image . uri);
            }
        core::log_path(core::LogLevel::Info, "assets", "Loaded glTF asset", path);
        return asset;
        }
    catch (const std::exception & error)
        {
        core::log_path(core::LogLevel::Error, "assets", "Could not load glTF asset", path, error . what());
        throw;
        }
    } // namespace tajs::assets
