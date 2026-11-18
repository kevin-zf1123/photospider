// Copyright 2026 Photospider Authors
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory_resource>
#include <string>
#include <utility>
#include <vector>

#include "03-generation/runtime.hpp"

namespace ps::plugin_internal::transform {
using generation::check;
using generation::Coordinate;
using generation::Kernel;
using generation::Parameters;
using generation::Program;
using generation::Reader;
using generation::ReadRegion;
using generation::require;
using generation::take;
using generation::Work;

struct Frame {
  std::int64_t x = 0, y = 0;
  std::uint64_t width = 1, height = 1;
  double aspect = 1;
};
enum class Boundary { Constant, Clamp, Wrap, ReflectEdge, Reflect101 };
enum class Filter { Linear, Keys, Mitchell, Lanczos2, Lanczos3 };
struct FilterOptions {
  Filter kind = Filter::Linear;
  double a = -0.5, b = 1.0 / 3.0, c = 1.0 / 3.0;
};
struct Tap {
  std::uint64_t index = 0;
  double weight = 1;
  bool constant = false, inside = true;
};
struct AxisTaps {
  std::array<Tap, 8> values{};
  std::size_t count = 0;
  void push_back(Tap value) { values[count++] = value; }
  std::size_t size() const { return count; }
  Tap* begin() { return values.data(); }
  Tap* end() { return values.data() + count; }
  const Tap* begin() const { return values.data(); }
  const Tap* end() const { return values.data() + count; }
  const Tap& operator[](std::size_t index) const { return values[index]; }
};
struct EwaTap {
  Tap x, y;
  double weight = 0;
};
struct EwaPlan {
  Frame source;
  Boundary bx, by;
  double base_x, base_y, cx, cy, c00, c01, c11, determinant;
  std::pair<std::int64_t, std::int64_t> xr, yr;
  double total = 0;
  std::uint64_t count = 0;
  bool inside = true;
  EwaTap first;
};

[[noreturn]] void arithmetic_failure();
void finite_geometry(double value);
std::vector<std::string> fields(const std::string& value);
std::int64_t parse_integer(const std::string& value);
double parse_real(const std::string& value);
std::vector<std::int64_t> integer_list(const std::string& value,
                                       unsigned count);
Frame frame(const Parameters& p, const char* key);
ElementType map_type(const Parameters& p);
Boundary boundary(const std::string& value);
FilterOptions filter(const Parameters& p);
std::vector<OperationParameterSpec> frame_parameters(bool target = true);
std::vector<OperationParameterSpec> boundary_parameters();
std::vector<OperationParameterSpec> filter_parameters(bool antialias = false);
const ResultTensorSpec& one_tensor(const OperationMetadata& input);
unsigned named_tensor(const OperationMetadata& input, const char* key);
void image_shape(const ResultTensorSpec& input, const Frame& frame);
void check_shape(const ResultTensorSpec& input,
                 const std::vector<std::uint64_t>& shape, ElementType type);
SchemaTemplate image_schema(ElementType type, std::uint64_t h, std::uint64_t w,
                            std::uint64_t c);
SchemaTemplate map_schema(ElementType type, std::uint64_t h, std::uint64_t w);
SchemaTemplate sample_schema(ElementType type, std::uint64_t h, std::uint64_t w,
                             std::uint64_t c);
SchemaTemplate matrix_schema();
Tap integer_tap(__int128 index, std::uint64_t extent, Boundary mode);
// The base is an integral floating coordinate. The separate integer shift
// retains all Int64 origin bits, including origins beyond binary64 precision.
Tap absolute_tap(double base, __int128 shift, std::uint64_t extent,
                 Boundary mode);
double kernel_value(const FilterOptions& options, double z);
AxisTaps axis_taps(double coordinate, std::int64_t origin, std::uint64_t extent,
                   Boundary mode, const FilterOptions& options,
                   const Work& work);
std::vector<Tap> resize_taps(std::uint64_t index, std::uint64_t source,
                             std::uint64_t target, Boundary mode,
                             const FilterOptions& options, bool antialias,
                             const Work& work);
void append_resize_taps(std::uint64_t index, std::uint64_t source,
                        std::uint64_t target, Boundary mode,
                        const FilterOptions& options, bool antialias,
                        const Work& work, std::pmr::vector<Tap>* taps);
void append_area_taps(std::uint64_t index, std::uint64_t source,
                      std::uint64_t target, const Work& work,
                      std::pmr::vector<Tap>* taps);
std::vector<Tap> area_taps(std::uint64_t index, std::uint64_t source,
                           std::uint64_t target, const Work& work);
EwaPlan ewa_plan(double x, double y, const Frame& source, Boundary bx,
                 Boundary by, const std::array<double, 4>& jacobian,
                 double max_anisotropy, const Work& work);
std::uint64_t sample_bits(const Reader& reader, unsigned source_port,
                          unsigned source_member, unsigned border_port,
                          std::uint64_t channel, const Tap& x, const Tap& y);
std::uint64_t weighted_sample(const Reader& reader, unsigned source_port,
                              unsigned source_member, unsigned border_port,
                              std::uint64_t channel, ElementType type,
                              const AxisTaps& xs, const AxisTaps& ys,
                              const Work& work);
std::uint64_t weighted_ewa(const Reader& reader, unsigned source_port,
                           unsigned source_member, unsigned border_port,
                           std::uint64_t channel, ElementType type,
                           const EwaPlan& plan, const Work& work);
std::uint64_t geometry_bits(double value, ElementType type);
}  // namespace ps::plugin_internal::transform
