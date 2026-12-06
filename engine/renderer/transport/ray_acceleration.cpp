#include "engine/renderer/transport/ray_acceleration.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <unordered_set>

namespace tajs::renderer
    {
    namespace
        {
        using namespace DirectX;

        constexpr unsigned max_tree_depth = 31U;
        constexpr unsigned blas_leaf_size = 4U;
        constexpr auto     no_node        = std::numeric_limits <std::uint32_t>::max();
        constexpr auto     infinity       = std::numeric_limits <float>::infinity();

        std::uint32_t pack_normal(XMFLOAT3 const normal)
            {
            float const scale = std::abs(normal . x) + std::abs(normal . y) + std::abs(normal . z);
            if (!(scale > 0.0F) || !std::isfinite(scale))
                {
                return 0x80008000U; // Reserved value outside the signed normalized range.
                }
            float x = normal . x / scale;
            float y = normal . y / scale;
            if (normal . z < 0.0F)
                {
                auto const folded_x = std::copysign(1.0F - std::abs(y), x < 0.0F ? -1.0F : 1.0F);
                y                   = std::copysign(1.0F - std::abs(x), y < 0.0F ? -1.0F : 1.0F);
                x                   = folded_x;
                }
            auto const encode = [](float const value)
                {
                return static_cast <std::uint16_t>(std::lround(value * 32'767.0F));
                };
            return static_cast <std::uint32_t>(encode(x)) | (static_cast <std::uint32_t>(encode(y)) << 16);
            }

        constexpr bool leaf(RayBvhNode const & node)
            {
            return (node . right_or_count & ray_bvh_leaf_flag) != 0U;
            }

        struct Bounds
            {
            XMFLOAT3 low{infinity, infinity, infinity};
            XMFLOAT3 high{-infinity, -infinity, -infinity};

            void extend(XMFLOAT3 const & minimum, XMFLOAT3 const & maximum)
                {
                XMStoreFloat3(&low, XMVectorMin(XMLoadFloat3(&low), XMLoadFloat3(&minimum)));
                XMStoreFloat3(&high, XMVectorMax(XMLoadFloat3(&high), XMLoadFloat3(&maximum)));
                }

            [[nodiscard]] XMFLOAT3 center() const
                {
                XMFLOAT3 result{};
                XMStoreFloat3(&result, XMLoadFloat3(&low) * 0.5F + XMLoadFloat3(&high) * 0.5F);
                return result;
                }
            };

        struct BuildItem
            {
            Bounds        bounds;
            XMFLOAT3      center;
            std::uint32_t index;
            };

        struct Tree
            {
            std::vector <RayBvhNode>    nodes;
            std::vector <std::uint32_t> leaf_order;
            };

        std::uint32_t build_node(Tree & tree, std::span <BuildItem> items, unsigned const depth, unsigned const leaf_size)
            {
            Bounds bounds;
            Bounds centers;
            for (auto const & item : items)
                {
                bounds . extend(item . bounds . low, item . bounds . high);
                centers . extend(item . center, item . center);
                }
            auto const node_index = static_cast <std::uint32_t>(tree . nodes . size());
            tree . nodes . push_back({.minimum = bounds . low, .left_or_first = 0U, .maximum = bounds . high, .right_or_count = 0U});
            if (items . size() <= leaf_size)
                {
                std::ranges::sort(items, {}, &BuildItem::index);
                tree . nodes[node_index] . left_or_first  = static_cast <std::uint32_t>(tree . leaf_order . size());
                tree . nodes[node_index] . right_or_count = ray_bvh_leaf_flag | static_cast <std::uint32_t>(items . size());
                for (auto const & item : items)
                    {
                    tree . leaf_order . push_back(item . index);
                    }
                return node_index;
                }
            if (depth >= max_tree_depth)
                {
                throw std::length_error("Ray acceleration tree exceeds the supported traversal depth.");
                }

            std::array const extent{
                    centers . high . x - centers . low . x,
                    centers . high . y - centers . low . y,
                    centers . high . z - centers . low . z
                    };
            auto const axis = static_cast <std::size_t>(std::ranges::max_element(extent) - extent . begin());
            auto const key  = [axis](BuildItem const & item)
                {
                std::array const coordinates{item . center . x, item . center . y, item . center . z};
                return std::pair{coordinates[axis], item . index};
                };
            auto const middle = (items . end() - items . begin()) / 2;
            std::ranges::nth_element(items, items . begin() + middle, {}, key);
            auto const split                          = static_cast <std::size_t>(middle);
            auto const left                           = build_node(tree, items . first(split), depth + 1U, leaf_size);
            auto const right                          = build_node(tree, items . subspan(split), depth + 1U, leaf_size);
            tree . nodes[node_index] . left_or_first  = left;
            tree . nodes[node_index] . right_or_count = right;
            return node_index;
            }

        Tree build_tree(std::span <BuildItem> const items, unsigned const leaf_size)
            {
            Tree tree;
            if (!items . empty())
                {
                tree . nodes . reserve(leaf_size == 1U ? items . size() * 2U - 1U : items . size() / 2U + 1U);
                tree . leaf_order . reserve(items . size());
                static_cast <void>(build_node(tree, items, 0U, leaf_size));
                }
            return tree;
            }

        bool finite(XMFLOAT3 const value)
            {
            return std::isfinite(value . x) && std::isfinite(value . y) && std::isfinite(value . z);
            }

        bool finite(XMFLOAT4X4 const & matrix)
            {
            return std::ranges::all_of(
                                       matrix . m,
                                       [](auto const & row)
                                           {
                                           return std::ranges::all_of(row, [](float const value) { return std::isfinite(value); });
                                           }
                                      );
            }

        bool same_transform(XMFLOAT4X4 const & left, XMFLOAT4X4 const & right)
            {
            return std::ranges::equal(
                                      left . m,
                                      right . m,
                                      [](auto const & a, auto const & b)
                                          {
                                          return std::ranges::equal(a, b);
                                          }
                                     );
            }

        struct PreparedInstance
            {
            RayGpuInstance record;
            Bounds         bounds;
            };

        PreparedInstance prepare_instance(RayInstanceInput const & input, std::uint32_t const blas_root)
            {
            auto const & matrix = input . local_to_world;
            if (!finite(matrix) || matrix . _14 != 0.0F || matrix . _24 != 0.0F || matrix . _34 != 0.0F || matrix . _44 != 1.0F)
                {
                throw std::invalid_argument("A ray instance requires a finite affine transform.");
                }
            auto const  transform = XMLoadFloat4x4(&matrix);
            XMVECTOR    determinant{};
            auto const  inverse           = XMMatrixInverse(&determinant, transform);
            float const determinant_value = XMVectorGetX(determinant);

            PreparedInstance result{};
            XMStoreFloat4x4(&result . record . world_to_local, inverse);
            if (!std::isfinite(determinant_value) || determinant_value == 0.0F || !finite(result . record . world_to_local))
                {
                throw std::invalid_argument("A ray instance requires an invertible transform.");
                }
            result . record . blas_root        = blas_root;
            result . record . orientation_sign = determinant_value > 0.0F ? 1 : -1;
            result . record . casts_shadows    = input . casts_shadows ? 1U : 0U;
            auto const & root                  = input . blas -> nodes() . front();
            for (unsigned corner = 0U; corner < 8U; ++corner)
                {
                auto const local = XMVectorSet(
                                               (corner & 1U) != 0U ? root . maximum . x : root . minimum . x,
                                               (corner & 2U) != 0U ? root . maximum . y : root . minimum . y,
                                               (corner & 4U) != 0U ? root . maximum . z : root . minimum . z,
                                               1.0F
                                              );
                XMFLOAT3 world{};
                XMStoreFloat3(&world, XMVector3Transform(local, transform));
                if (!finite(world))
                    {
                    throw std::invalid_argument("A ray instance exceeds the finite world bounds.");
                    }
                result . bounds . extend(world, world);
                }
            auto const expand = [](float const value, float const direction)
                {
                float const next = std::nextafter(value, direction);
                return std::isfinite(next) ? next : value;
                };
            auto & low  = result . bounds . low;
            auto & high = result . bounds . high;
            low         = {expand(low . x, -infinity), expand(low . y, -infinity), expand(low . z, -infinity)};
            high        = {expand(high . x, infinity), expand(high . y, infinity), expand(high . z, infinity)};
            return result;
            }

        void append_blas(RayBlas const & blas, std::vector <RayBvhNode> & nodes, std::vector <RayGeometryTriangle> & triangles)
            {
            auto const mesh_nodes     = blas . nodes();
            auto const mesh_triangles = blas . triangles();
            if (mesh_nodes . size() >= ray_bvh_leaf_flag - nodes . size() ||
                mesh_triangles . size() >= ray_bvh_leaf_flag - triangles . size())
                {
                throw std::length_error("The packed mesh BLAS streams exceed the ray acceleration index range.");
                }
            auto const node_base     = static_cast <std::uint32_t>(nodes . size());
            auto const triangle_base = static_cast <std::uint32_t>(triangles . size());
            for (auto node : mesh_nodes)
                {
                if (leaf(node))
                    {
                    node . left_or_first += triangle_base;
                    }
                else
                    {
                    node . left_or_first  += node_base;
                    node . right_or_count += node_base;
                    }
                nodes . push_back(node);
                }
            static_cast <void>(triangles . insert(triangles . end(), mesh_triangles . begin(), mesh_triangles . end()));
            }

        void set_bounds(RayBvhNode & node, Bounds const & bounds)
            {
            node . minimum = bounds . low;
            node . maximum = bounds . high;
            }

        RayQuery local_ray(RayQuery const & world, XMFLOAT4X4 const & inverse)
            {
            auto const matrix = XMLoadFloat4x4(&inverse);
            auto       result = world;
            XMStoreFloat3(&result . origin, XMVector3Transform(XMLoadFloat3(&world . origin), matrix));
            // Keep direction unnormalized so the world and local rays share t.
            XMStoreFloat3(&result . direction, XMVector3TransformNormal(XMLoadFloat3(&world . direction), matrix));
            return result;
            }

        bool intersect_bounds(RayQuery const & ray, RayBvhNode const & node, float maximum, float & entry)
            {
            std::array const origins{ray . origin . x, ray . origin . y, ray . origin . z};
            std::array const directions{ray . direction . x, ray . direction . y, ray . direction . z};
            std::array const minima{node . minimum . x, node . minimum . y, node . minimum . z};
            std::array const maxima{node . maximum . x, node . maximum . y, node . maximum . z};
            entry = ray . minimum;
            for (unsigned axis = 0U; axis < 3U; ++axis)
                {
                if (directions[axis] == 0.0F)
                    {
                    if (origins[axis] < minima[axis] || origins[axis] > maxima[axis])
                        {
                        return false;
                        }
                    continue;
                    }
                float const a = (minima[axis] - origins[axis]) / directions[axis];
                float const b = (maxima[axis] - origins[axis]) / directions[axis];
                entry         = std::max(entry, std::min(a, b));
                maximum       = std::min(maximum, std::max(a, b));
                if (maximum < entry)
                    {
                    return false;
                    }
                }
            return true;
            }

        bool intersect_triangle(
                RayQuery const &            ray,
                RayGeometryTriangle const & triangle,
                float const                 maximum,
                float &                     distance,
                XMFLOAT2 &                  barycentrics
                )
            {
            auto const  a             = XMLoadFloat3(&triangle . a);
            auto const  edge_ab       = XMLoadFloat3(&triangle . b) - a;
            auto const  edge_ac       = XMLoadFloat3(&triangle . c) - a;
            auto const  direction     = XMLoadFloat3(&ray . direction);
            auto const  perpendicular = XMVector3Cross(direction, edge_ac);
            float const determinant   = XMVectorGetX(XMVector3Dot(edge_ab, perpendicular));
            if (determinant == 0.0F || !std::isfinite(determinant))
                {
                return false;
                }
            auto const  origin       = XMLoadFloat3(&ray . origin) - a;
            auto const  origin_cross = XMVector3Cross(origin, edge_ab);
            float const u            = XMVectorGetX(XMVector3Dot(origin, perpendicular)) / determinant;
            float const v            = XMVectorGetX(XMVector3Dot(direction, origin_cross)) / determinant;
            float const t            = XMVectorGetX(XMVector3Dot(edge_ac, origin_cross)) / determinant;
            if (!(u >= 0.0F && v >= 0.0F && u + v <= 1.0F && t >= ray . minimum && t <= maximum) || !std::isfinite(t))
                {
                return false;
                }
            distance     = t;
            barycentrics = {u, v};
            return true;
            }

        template <class VisitLeaf> bool walk(
                std::span <RayBvhNode const> const nodes,
                std::uint32_t                      root,
                RayQuery const &                   ray,
                float const &                      maximum,
                VisitLeaf                          visit_leaf
                )
            {
            struct Work
                {
                std::uint32_t node;
                float         entry;
                };
            float entry = 0.0F;
            if (!intersect_bounds(ray, nodes[root], maximum, entry))
                {
                return false;
                }
            std::array <Work, max_tree_depth + 1U> stack{};
            std::size_t                           pending = 1U;
            stack[0U]                                      = {root, entry};
            while (pending != 0U)
                {
                auto const work = stack[--pending];
                if (work . entry > maximum)
                    {
                    continue;
                    }
                auto const & node = nodes[work . node];
                if (leaf(node))
                    {
                    if (visit_leaf(node . left_or_first, node . right_or_count & ~ray_bvh_leaf_flag))
                        {
                        return true;
                        }
                    continue;
                    }
                auto const left  = node . left_or_first;
                auto const right = node . right_or_count;
                float      left_entry  = 0.0F;
                float      right_entry = 0.0F;
                bool const intersects_left  = intersect_bounds(ray, nodes[left], maximum, left_entry);
                if (bool const intersects_right = intersect_bounds(ray, nodes[right], maximum, right_entry); intersects_left && intersects_right)
                    {
                    bool const first_left = left_entry <= right_entry;
                    stack[pending++]      = first_left ? Work{right, right_entry} : Work{left, left_entry};
                    stack[pending++]      = first_left ? Work{left, left_entry} : Work{right, right_entry};
                    }
                else if (intersects_left)
                    {
                    stack[pending++] = {left, left_entry};
                    }
                else if (intersects_right)
                    {
                    stack[pending++] = {right, right_entry};
                    }
                }
            return false;
            }
        } // namespace

    std::shared_ptr <RayBlas const> build_ray_blas(
            std::span <assets::MeshVertex const> const vertices,
            std::span <std::uint32_t const> const indices
            )
        {
        if (indices . empty() || indices . size() % 3U != 0U)
            {
            throw std::invalid_argument("A ray mesh requires a nonempty triangle index stream.");
            }
        auto const triangle_count = indices . size() / 3U;
        if (triangle_count >= ray_bvh_leaf_flag / 2U)
            {
            throw std::length_error("The triangle stream exceeds the ray acceleration index range.");
            }
        std::vector <BuildItem> items;
        items . reserve(triangle_count);
        for (std::size_t index = 0U; index < triangle_count; ++index)
            {
            Bounds bounds;
            for (std::size_t corner = 0U; corner < 3U; ++corner)
                {
                auto const vertex = indices[index * 3U + corner];
                if (vertex >= vertices . size() || !finite(vertices[vertex] . position))
                    {
                    throw std::invalid_argument("A ray mesh references an invalid vertex.");
                    }
                auto const position = vertices[vertex] . position;
                bounds . extend(position, position);
                }
            items . push_back({.bounds = bounds, .center = bounds . center(), .index = static_cast <std::uint32_t>(index)});
            }

        auto tree        = build_tree(items, blas_leaf_size);
        auto result      = std::make_shared <RayBlas>();
        result -> nodes_ = std::move(tree . nodes);
        result -> triangles_ . reserve(triangle_count);
        for (auto const index : tree . leaf_order)
            {
            auto const triangle = indices . subspan(static_cast <std::size_t>(index) * 3U, 3U);
            auto const & a = vertices[triangle[0U]];
            auto const & b = vertices[triangle[1U]];
            auto const & c = vertices[triangle[2U]];
            result -> triangles_ . push_back(
                                             {
                                             .a = a . position,
                                             .source_triangle = index,
                                             .b = b . position,
                                             .normal_a = pack_normal(a . normal),
                                             .c = c . position,
                                             .normal_b = pack_normal(b . normal),
                                             .uv0_a = a . uv,
                                             .uv0_b = b . uv,
                                             .uv0_c = c . uv,
                                             .uv1_a = a . uv1,
                                             .uv1_b = b . uv1,
                                             .uv1_c = c . uv1,
                                             .normal_c = pack_normal(c . normal)
                                             }
                                            );
            }
        return result;
        }

    RayAccelerationUpdate RayAcceleration::set_instances(std::span <RayInstanceInput const> inputs)
        {
        if (inputs . size() >= ray_bvh_leaf_flag / 2U)
            {
            throw std::length_error("The instance stream exceeds the ray acceleration index range.");
            }
        bool const topology_changed = !std::ranges::equal(
                                                          inputs,
                                                          sources_,
                                                          [](auto const & a, auto const & b)
                                                              {
                                                              return a . blas . get() == b . blas . get() && a . key == b . key;
                                                              }
                                                         );
        if (!topology_changed)
            {
            struct Change
                {
                std::size_t      instance;
                PreparedInstance prepared;
                };
            std::vector <Change>      changes;
            std::vector <std::size_t> shadow_changes;
            for (std::size_t index = 0U; index < inputs . size(); ++index)
                {
                if (!same_transform(inputs[index] . local_to_world, sources_[index] . local_to_world))
                    {
                    changes . push_back({.instance = index, .prepared = prepare_instance(inputs[index], instances_[index] . blas_root)});
                    }
                if (inputs[index] . casts_shadows != sources_[index] . casts_shadows)
                    {
                    shadow_changes . push_back(index);
                    }
                }
            auto const publish_shadow_flags = [&]
                {
                for (auto const index : shadow_changes)
                    {
                    sources_[index] . casts_shadows   = inputs[index] . casts_shadows;
                    instances_[index] . casts_shadows = inputs[index] . casts_shadows ? 1U : 0U;
                    }
                };
            if (changes . empty())
                {
                publish_shadow_flags();
                return {.instances_changed = !shadow_changes . empty()};
                }

            enum class RefitState : std::uint8_t { Clean, Dirty };
            std::vector <RefitState>    states(tlas_nodes_ . size(), RefitState::Clean);
            std::vector <std::uint32_t> parents;
            for (auto const & entry : changes)
                {
                auto parent = tlas_parents_[tlas_leaves_[entry . instance]];
                while (parent != no_node && states[parent] == RefitState::Clean)
                    {
                    states[parent] = RefitState::Dirty;
                    parents . push_back(parent);
                    parent = tlas_parents_[parent];
                    }
                }
            std::ranges::sort(parents, std::greater{});
            for (auto const & entry : changes)
                {
                set_bounds(tlas_nodes_[tlas_leaves_[entry . instance]], entry . prepared . bounds);
                instances_[entry . instance]                = entry . prepared . record;
                sources_[entry . instance] . local_to_world = inputs[entry . instance] . local_to_world;
                }
            // The tree is in preorder, so a changed child always precedes its parent in this update.
            for (auto const index : parents)
                {
                auto &       node  = tlas_nodes_[index];
                auto const & left  = tlas_nodes_[node . left_or_first];
                auto const & right = tlas_nodes_[node . right_or_count];
                Bounds       bounds{.low = left . minimum, .high = left . maximum};
                bounds . extend(right . minimum, right . maximum);
                set_bounds(node, bounds);
                }
            publish_shadow_flags();
            return {.tlas_refitted = true, .instances_changed = true};
            }

        std::unordered_set <RayBlas const *> referenced;
        for (auto const & input : inputs)
            {
            if (input . blas == nullptr || input . blas -> nodes() . empty())
                {
                throw std::invalid_argument("A ray instance requires a mesh BLAS.");
                }
            static_cast <void>(referenced . insert(input . blas . get()));
            }
        bool const repack = referenced . size() != roots_ . size() ||
                            !std::ranges::all_of(referenced, [this](auto const * blas) { return roots_ . contains(blas); });
        std::unordered_map <RayBlas const *, std::uint32_t> next_roots;
        std::vector <RayBvhNode>                            next_blas_nodes;
        std::vector <RayGeometryTriangle>                   next_triangles;
        if (repack)
            {
            for (auto const & input : inputs)
                {
                if (auto const * blas = input . blas . get();
                    next_roots . try_emplace(blas, static_cast <std::uint32_t>(next_blas_nodes . size())) . second)
                    {
                    append_blas(*blas, next_blas_nodes, next_triangles);
                    }
                }
            }

        auto const &                 roots = repack ? next_roots : roots_;
        std::vector <RayGpuInstance> next_instances;
        std::vector <BuildItem>      items;
        next_instances . reserve(inputs . size());
        items . reserve(inputs . size());
        for (std::size_t index = 0U; index < inputs . size(); ++index)
            {
            auto const prepared = prepare_instance(inputs[index], roots . at(inputs[index] . blas . get()));
            next_instances . push_back(prepared . record);
            items . push_back({.bounds = prepared . bounds, .center = prepared . bounds . center(), .index = static_cast <std::uint32_t>(index)});
            }
        auto                        tree = build_tree(items, 1U);
        std::vector next_parents(tree . nodes . size(), no_node);
        std::vector <std::uint32_t> next_leaves(inputs . size());
        for (std::uint32_t index = 0U; index < tree . nodes . size(); ++index)
            {
            if (auto & node = tree . nodes[index]; leaf(node))
                {
                node . left_or_first              = tree . leaf_order[node . left_or_first];
                next_leaves[node . left_or_first] = index;
                }
            else
                {
                next_parents[node . left_or_first]  = index;
                next_parents[node . right_or_count] = index;
                }
            }
        std::vector next_sources(inputs . begin(), inputs . end());
        if (repack)
            {
            roots_      = std::move(next_roots);
            blas_nodes_ = std::move(next_blas_nodes);
            triangles_  = std::move(next_triangles);
            }
        sources_      = std::move(next_sources);
        instances_    = std::move(next_instances);
        tlas_nodes_   = std::move(tree . nodes);
        tlas_parents_ = std::move(next_parents);
        tlas_leaves_  = std::move(next_leaves);
        return {.blas_changed = repack, .tlas_rebuilt = true, .instances_changed = true};
        }

    std::optional <RayHit> RayAcceleration::trace(RayQuery const & ray, bool const first_hit) const
        {
        if (tlas_nodes_ . empty() || !finite(ray . origin) || !finite(ray . direction) ||
            (ray . direction . x == 0.0F && ray . direction . y == 0.0F && ray . direction . z == 0.0F) ||
            !std::isfinite(ray . minimum) || std::isnan(ray . maximum) || ray . minimum > ray . maximum)
            {
            return std::nullopt;
            }
        auto                   maximum = ray . maximum;
        std::optional <RayHit> hit;
        static_cast <void>(walk(
             tlas_nodes_,
             0U,
             ray,
             maximum,
             [&](std::uint32_t const instance_index, std::uint32_t)
                 {
                 auto const & instance = instances_[instance_index];
                 auto const   local    = local_ray(ray, instance . world_to_local);
                 return walk(
                             blas_nodes_,
                             instance . blas_root,
                             local,
                             maximum,
                             [&](std::uint32_t const first, std::uint32_t const count)
                                 {
                                 for (std::uint32_t index = first; index < first + count; ++index)
                                     {
                                     XMFLOAT2 uv{};
                                     if (float distance = 0.0F; intersect_triangle(local, triangles_[index], maximum, distance, uv))
                                         {
                                         hit     = RayHit{.instance = instance_index, .triangle = index, .distance = distance, .barycentrics = uv};
                                         maximum = distance;
                                         if (first_hit)
                                             {
                                             return true;
                                             }
                                         }
                                     }
                                 return false;
                                 }
                            );
                 }
            ));
        return hit;
        }

    std::optional <RayHit> RayAcceleration::trace_nearest(RayQuery const & ray) const
        {
        return trace(ray, false);
        }

    bool RayAcceleration::trace_any(RayQuery const & ray) const
        {
        return trace(ray, true) . has_value();
        }
    } // namespace tajs::renderer
