// Copyright 2026 Photospider Authors
#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

#include "08-transform/sampling_kernels.hpp"
#include "common/registry.hpp"

namespace ps::plugin_internal::transform {
namespace {
enum class SamplerKind { Nearest, Filtered, Ewa };
struct SamplerProgram final : Program {
  SamplerKind kind;
  Frame source;
  ElementType type;
  unsigned source_member;
  std::uint64_t channels, height, width;
  unsigned map_member, valid_member, border_port, fill_port;
  Boundary bx, by;
  FilterOptions reconstruction;
  double max_anisotropy = 8;
  SamplerProgram(SamplerKind k, const std::vector<OperationMetadata>& in,
                 const Parameters& p)
      : kind(k),
        source(frame(p, "source_frame")),
        map_member(named_tensor(in[1], "map")),
        valid_member(named_tensor(in[2], "valid")),
        border_port(k == SamplerKind::Ewa ? 5 : 3),
        fill_port(border_port + 1),
        bx(boundary(generation::text(p, "boundary_x"))),
        by(boundary(generation::text(p, "boundary_y"))) {
    source_member = named_tensor(in[0], "values");
    const auto& image = in[0].result_schema->tensors[source_member];
    image_shape(image, source);
    type = image.descriptor.element_type;
    channels = image.descriptor.shape[2];
    require(kind == SamplerKind::Nearest || generation::floating(type),
            "raw filtered sampling requires Float32/64");
    const auto& map = in[1].result_schema->tensors[map_member];
    const auto& dims = map.descriptor.shape;
    require(dims.size() == 3 && dims[2] == 2 &&
                generation::floating(map.descriptor.element_type),
            "raw sampler requires Float32/64 map[H,W,2]");
    height = dims[0];
    width = dims[1];
    check_shape(in[2].result_schema->tensors[valid_member], {height, width},
                ElementType::UInt8);
    check_shape(one_tensor(in[border_port]), {channels}, type);
    check_shape(one_tensor(in[fill_port]), {channels}, type);
    if (kind == SamplerKind::Filtered)
      reconstruction = filter(p);
    if (kind == SamplerKind::Ewa) {
      const auto& jacobian = one_tensor(in[3]);
      require(jacobian.descriptor.shape ==
                      std::vector<std::uint64_t>{height, width, 2, 2} &&
                  generation::floating(jacobian.descriptor.element_type),
              "EWA requires Float32/64 Jacobian[H,W,2,2]");
      check_shape(one_tensor(in[4]), {height, width}, ElementType::UInt8);
      max_anisotropy = generation::real(p, "max_anisotropy", 8);
    }
    generation::add_output(this, sample_schema(type, height, width, channels));
  }
  std::vector<ReadRegion> member_support(unsigned, unsigned member,
                                         const Region& out) const override {
    if (member == 1) {
      const auto& d = out.dimensions();
      std::vector<ReadRegion> masks{{2, valid_member, Region({d[0], d[1]})}};
      if (kind == SamplerKind::Ewa)
        masks.push_back({4, 0, Region({d[0], d[1]})});
      return masks;
    }
    const auto& d = out.dimensions();
    std::vector<ReadRegion> result{
        {1, map_member, Region({d[0], d[1], {0, 2}})},
        {2, valid_member, Region({d[0], d[1]})}};
    if (kind == SamplerKind::Ewa) {
      result.push_back({3, 0, Region({d[0], d[1], {0, 2}, {0, 2}})});
      result.push_back({4, 0, Region({d[0], d[1]})});
    }
    // Masks depend only on geometry, never on source/border/fill samples.
    if (member == 0) {
      result.push_back(
          {0, source_member,
           Region::whole({source.height, source.width, channels})});
      result.push_back({border_port, 0, Region::whole({channels})});
      result.push_back({fill_port, 0, Region::whole({channels})});
    }
    return result;
  }
  std::uint64_t task_scratch(unsigned, const Region& out) const override {
    const auto& dimensions = out.dimensions();
    if (dimensions.size() != 3 || !(kind == SamplerKind::Nearest ||
                                    (kind == SamplerKind::Filtered &&
                                     reconstruction.kind == Filter::Linear)))
      return 0;
    const auto bytes =
        static_cast<unsigned __int128>(dimensions[2].extent) *
            (sizeof(ImageReader<std::uint64_t>) + sizeof(Plane<std::uint64_t>) +
             2 * sizeof(std::uint64_t)) +
        64;
    require(bytes <= PTRDIFF_MAX, "sampler scratch overflow");
    return static_cast<std::uint64_t>(bytes);
  }
  template <class T, class M, bool Linear>
  void fast_sample(const Kernel& kernel,
                   const ps_kernel_invocation_v8& invocation) const {
    const auto& out = invocation.outputs[0];
    const auto& l = *out.layout;
    const unsigned member = kernel.writes[0].second;
    const Work work{invocation, work_limit};
    const Reader raw{kernel, invocation};
    const auto mask = output_plane<std::uint8_t>(out);
    std::pmr::monotonic_buffer_resource arena(
        invocation.scratch_count ? invocation.scratch[0].allocation : nullptr,
        invocation.scratch_count ? invocation.scratch[0].bytes : 0,
        std::pmr::null_memory_resource());
    std::pmr::vector<ImageReader<T>> source_readers(&arena);
    std::pmr::vector<Plane<T>> destinations(&arena);
    std::pmr::vector<T> borders(&arena), fills(&arena);
    if (member == 0) {
      source_readers.reserve(l.shape[2]);
      destinations.reserve(l.shape[2]);
      borders.reserve(l.shape[2]);
      fills.reserve(l.shape[2]);
      for (auto c = l.origin[2]; c < l.origin[2] + l.shape[2]; ++c) {
        source_readers.emplace_back(kernel, invocation, 0, source_member, c);
        destinations.push_back(output_plane<T>(out, c));
        auto a = raw.bits(border_port, 0, Coordinate{c}),
             b = raw.bits(fill_port, 0, Coordinate{c});
        T av, bv;
        std::memcpy(&av, &a, sizeof(T));
        std::memcpy(&bv, &b, sizeof(T));
        borders.push_back(av);
        fills.push_back(bv);
      }
    }
    const SamplingGeometry geometry{source, bx, by};
    with_image<M>(kernel, invocation, 1, map_member, 0, [&](const auto& mx) {
      with_image<M>(kernel, invocation, 1, map_member, 1, [&](const auto& my) {
        with_image<std::uint8_t>(
            kernel, invocation, 2, valid_member, 0, [&](const auto& valid) {
              sample_raw<T, Linear>(
                  geometry, source_readers.data(), destinations.data(),
                  borders.data(), fills.data(), destinations.size(), mx, my,
                  valid, mask, member, l.origin[1], l.origin[0], l.shape[0],
                  l.shape[1], [&](std::uint64_t n) { work.poll(n); });
            });
      });
    });
  }
  template <class M>
  void fast_dispatch(const Kernel& kernel,
                     const ps_kernel_invocation_v8& invocation) const {
    if (kind == SamplerKind::Nearest) {
      switch (generation::width(type)) {
        case 1:
          fast_sample<std::uint8_t, M, false>(kernel, invocation);
          break;
        case 2:
          fast_sample<std::uint16_t, M, false>(kernel, invocation);
          break;
        case 4:
          fast_sample<std::uint32_t, M, false>(kernel, invocation);
          break;
        default:
          fast_sample<std::uint64_t, M, false>(kernel, invocation);
          break;
      }
    } else if (type == ElementType::Float32) {
      fast_sample<float, M, true>(kernel, invocation);
    } else {
      fast_sample<double, M, true>(kernel, invocation);
    }
  }
  void run(const Kernel& kernel,
           const ps_kernel_invocation_v8& invocation) const override {
    if (kind == SamplerKind::Nearest ||
        (kind == SamplerKind::Filtered &&
         reconstruction.kind == Filter::Linear)) {
      const auto map_type =
          inputs[1].result_schema->tensors[map_member].descriptor.element_type;
      if (map_type == ElementType::Float32)
        fast_dispatch<float>(kernel, invocation);
      else
        fast_dispatch<double>(kernel, invocation);
      return;
    }
    const Reader reader{kernel, invocation};
    const Work work{invocation, work_limit};
    const auto& output = invocation.outputs[0];
    const auto& layout = *output.layout;
    const unsigned member = kernel.writes[0].second;
    for (std::uint64_t y = 0; y < layout.shape[0]; ++y) {
      for (std::uint64_t x = 0; x < layout.shape[1]; ++x) {
        work.poll();
        Coordinate at{layout.origin[0] + y, layout.origin[1] + x};
        const bool valid =
            reader.bits(2, valid_member, at) != 0 &&
            (kind != SamplerKind::Ewa || reader.bits(4, 0, at) != 0);
        if (member == 1) {
          generation::store(output, at, valid);
          continue;
        }
        if (!valid) {
          if (member == 2) {
            generation::store(output, at, 0);
          } else {
            for (std::uint64_t c = 0; c < channels; ++c) {
              at[2] = c;
              generation::store(output, at,
                                reader.bits(fill_port, 0, Coordinate{c}));
            }
          }
          continue;
        }
        const double mx = reader.number(1, map_member, at);
        at[2] = 1;
        const double my = reader.number(1, map_member, at);
        at[2] = 0;
        AxisTaps xs, ys;
        EwaPlan ellipse{};
        bool in_bounds;
        if (kind == SamplerKind::Nearest) {
          xs.push_back(absolute_tap(std::floor(mx),
                                    -static_cast<__int128>(source.x),
                                    source.width, bx));
          ys.push_back(absolute_tap(std::floor(my),
                                    -static_cast<__int128>(source.y),
                                    source.height, by));
        } else if (kind == SamplerKind::Filtered) {
          xs = axis_taps(mx, source.x, source.width, bx, reconstruction, work);
          ys = axis_taps(my, source.y, source.height, by, reconstruction, work);
        } else {
          std::array<double, 4> jacobian{};
          for (unsigned i = 0; i < 4; ++i) {
            Coordinate ja{at[0], at[1], i / 2, i % 2};
            jacobian[i] = reader.number(3, 0, ja);
          }
          ellipse =
              ewa_plan(mx, my, source, bx, by, jacobian, max_anisotropy, work);
        }
        if (kind == SamplerKind::Ewa) {
          in_bounds = ellipse.inside;
        } else {
          in_bounds = std::all_of(xs.begin(), xs.end(),
                                  [](const Tap& tap) { return tap.inside; }) &&
                      std::all_of(ys.begin(), ys.end(),
                                  [](const Tap& tap) { return tap.inside; });
        }
        if (member == 2) {
          generation::store(output, at, in_bounds);
          continue;
        }
        for (std::uint64_t c = 0; c < channels; ++c) {
          at[2] = c;
          const auto value =
              kind == SamplerKind::Ewa
                  ? weighted_ewa(reader, 0, source_member, border_port, c, type,
                                 ellipse, work)
                  : weighted_sample(reader, 0, source_member, border_port, c,
                                    type, xs, ys, work);
          generation::store(output, at, value);
        }
      }
    }
  }
};
OperationDefinition make_sampler(const char* key, SamplerKind kind) {
  auto params = frame_parameters(false);
  generation::append(&params, boundary_parameters());
  if (kind == SamplerKind::Filtered)
    generation::append(&params, filter_parameters());
  if (kind == SamplerKind::Ewa)
    params.push_back(
        {"max_anisotropy", OperationParameterType::Float64, false});
  auto result = generation::operation(
      key, kind == SamplerKind::Ewa ? 7 : 5, std::move(params),
      {{"value", sample_schema(ElementType::Float64, 1, 1, 1)}},
      [kind](const auto& inputs, const auto& p) {
        return std::make_shared<SamplerProgram>(kind, inputs, p);
      });
  // Input roles map/map_valid bind the map/valid members of a map Result.
  result.traits.input_schema[0].tensor_key = "values";
  result.traits.input_schema[1].tensor_key = "map";
  result.traits.input_schema[2].tensor_key = "valid";
  return result;
}
}  // namespace
}  // namespace ps::plugin_internal::transform

namespace ps::plugin_internal {
Status register_transform_sampling(OperationRegistry* registry) {
  using namespace transform;  // NOLINT(build/namespaces)
  for (const auto& entry :
       {std::pair{"transform.remap_nearest_raw", SamplerKind::Nearest},
        std::pair{"transform.remap_filtered_raw", SamplerKind::Filtered},
        std::pair{"transform.sample_ewa_gaussian", SamplerKind::Ewa}}) {
    auto status =
        registry->register_operation(make_sampler(entry.first, entry.second));
    if (!status.ok())
      return status;
  }
  return Status::success();
}
}  // namespace ps::plugin_internal
