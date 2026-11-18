// Copyright 2026 Photospider Authors
#include "08-transform/common.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <locale>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "01-numeric/exact_predicate.hpp"

namespace ps::plugin_internal::transform {
namespace {
constexpr double pi = 3.14159265358979323846264338327950288;
[[noreturn]] void parameter_error(const char* message) {
  throw Status{ErrorCode::InvalidArgument, message,
               FailureReason::InvalidDomain};
}
void fields_count(bool condition) {
  if (!condition)
    parameter_error("invalid transform parameter record");
}
SchemaTemplate schema(const char* id, std::vector<ResultTensorSpec> members) {
  SchemaTemplate result;
  result.id = id;
  for (auto& member : members)
    result.tensors.push_back(std::move(member));
  check(result.validate());
  return result;
}
ResultTensorSpec spatial_member(const char* key, ElementType type,
                                const std::vector<std::uint64_t>& shape,
                                bool channels) {
  auto result =
      generation::member(key, type, shape, channels ? 1 : 0, channels ? 2 : -1);
  result.layout.spatial = true;
  return result;
}
std::pair<std::int64_t, std::int64_t> support_range(double center,
                                                    double radius,
                                                    const Work& work) {
  finite_geometry(radius);
  if (radius >= 0x1p62 || radius < 0 ||
      2 * radius + 4 > static_cast<double>(work.limit - work.used)) {
    throw Status{ErrorCode::ResourceExhausted, "transform sampling support",
                 FailureReason::WorkLimit};
  }
  return {static_cast<std::int64_t>(std::floor(center - radius)),
          static_cast<std::int64_t>(std::ceil(center + radius))};
}
double raw_number(std::uint64_t bits, ElementType type) {
  if (type == ElementType::Float32) {
    const auto narrow = static_cast<std::uint32_t>(bits);
    float result;
    std::memcpy(&result, &narrow, sizeof(result));
    return result;
  }
  return generation::number(bits);
}
double sincpi(double z) {
  if (z == 0)
    return 1;
  if (z == std::trunc(z))
    return 0;
  return std::sin(pi * z) / (pi * z);
}
}  // namespace

[[noreturn]] void arithmetic_failure() {
  throw Status{ErrorCode::OperationFailed, "transform geometry overflow",
               FailureReason::ArithmeticOverflow};
}
void finite_geometry(double value) {
  if (!std::isfinite(value))
    arithmetic_failure();
}
std::vector<std::string> fields(const std::string& value) {
  std::vector<std::string> result;
  std::size_t begin = 0;
  do {
    const auto comma = value.find(',', begin);
    const auto end = comma == std::string::npos ? value.size() : comma;
    auto item = value.substr(begin, end - begin);
    const auto first = item.find_first_not_of(" \t\r\n");
    const auto last = item.find_last_not_of(" \t\r\n");
    fields_count(first != std::string::npos && result.size() < 8);
    result.push_back(item.substr(first, last - first + 1));
    if (comma == std::string::npos)
      break;
    begin = comma + 1;
  } while (true);
  return result;
}
std::int64_t parse_integer(const std::string& value) {
  std::int64_t result = 0;
  const auto parsed =
      std::from_chars(value.data(), value.data() + value.size(), result);
  fields_count(parsed.ec == std::errc{} &&
               parsed.ptr == value.data() + value.size());
  return result;
}
double parse_real(const std::string& value) {
  std::istringstream stream(value);
  stream.imbue(std::locale::classic());
  double result = 0;
  stream >> result;
  if (stream.fail() && std::fpclassify(result) == FP_SUBNORMAL)
    stream.clear(stream.rdstate() & ~std::ios_base::failbit);
  fields_count(!stream.fail() &&
               stream.peek() == std::char_traits<char>::eof());
  return result;
}
std::vector<std::int64_t> integer_list(const std::string& value,
                                       unsigned count) {
  const auto parts = fields(value);
  fields_count(parts.size() == count);
  std::vector<std::int64_t> result;
  for (const auto& part : parts)
    result.push_back(parse_integer(part));
  return result;
}
Frame frame(const Parameters& p, const char* key) {
  const auto parts = fields(std::get<std::string>(p.at(key)));
  fields_count(parts.size() == 4 || parts.size() == 5);
  const auto w = parse_integer(parts[2]), h = parse_integer(parts[3]);
  fields_count(w > 0 && h > 0);
  Frame result{parse_integer(parts[0]), parse_integer(parts[1]),
               static_cast<std::uint64_t>(w), static_cast<std::uint64_t>(h),
               parts.size() == 5 ? parse_real(parts[4]) : 1};
  fields_count(std::isfinite(result.aspect) && result.aspect > 0);
  generation::size_product({result.height, result.width});
  return result;
}
ElementType map_type(const Parameters& p) {
  const auto name = generation::text(p, "map_dtype", "float64");
  fields_count(name == "float32" || name == "float64");
  return name == "float32" ? ElementType::Float32 : ElementType::Float64;
}
Boundary boundary(const std::string& value) {
  if (value == "constant")
    return Boundary::Constant;
  if (value == "clamp")
    return Boundary::Clamp;
  if (value == "wrap")
    return Boundary::Wrap;
  if (value == "reflect_edge")
    return Boundary::ReflectEdge;
  if (value == "reflect_101")
    return Boundary::Reflect101;
  parameter_error("unknown transform boundary");
}
FilterOptions filter(const Parameters& p) {
  FilterOptions result;
  const auto name = generation::text(p, "kernel");
  if (name == "linear")
    result.kind = Filter::Linear;
  else if (name == "keys_a")
    result.kind = Filter::Keys;
  else if (name == "mitchell_bc")
    result.kind = Filter::Mitchell;
  else if (name == "lanczos2")
    result.kind = Filter::Lanczos2;
  else if (name == "lanczos3")
    result.kind = Filter::Lanczos3;
  else
    parameter_error("unknown transform reconstruction kernel");
  if (p.count("cubic_parameters")) {
    const auto parts = fields(generation::text(p, "cubic_parameters"));
    if (result.kind == Filter::Keys) {
      fields_count(parts.size() == 1);
      result.a = parse_real(parts[0]);
    } else if (result.kind == Filter::Mitchell) {
      fields_count(parts.size() == 2);
      result.b = parse_real(parts[0]);
      result.c = parse_real(parts[1]);
    } else {
      parameter_error("cubic_parameters requires a cubic kernel");
    }
  }
  return result;
}
std::vector<OperationParameterSpec> frame_parameters(bool target) {
  using P = OperationParameterType;
  std::vector<OperationParameterSpec> result{{"source_frame", P::String}};
  if (target)
    result.push_back({"target_canvas", P::String});
  return result;
}
std::vector<OperationParameterSpec> boundary_parameters() {
  using P = OperationParameterType;
  return {{"boundary_x", P::String}, {"boundary_y", P::String}};
}
std::vector<OperationParameterSpec> filter_parameters(bool antialias) {
  using P = OperationParameterType;
  std::vector<OperationParameterSpec> result{
      {"kernel", P::String},
      {"cubic_parameters", P::String, false}};
  if (antialias)
    result.push_back({"antialias", P::Bool, false});
  return result;
}
const ResultTensorSpec& one_tensor(const OperationMetadata& input) {
  return generation::tensor(input);
}
unsigned named_tensor(const OperationMetadata& input, const char* key) {
  require(input.result_schema != nullptr, "transform Result required");
  check(input.result_schema->validate());
  for (unsigned i = 0; i < input.result_schema->tensors.size(); ++i) {
    const auto& t = input.result_schema->tensors[i];
    if (t.key == key) {
      require(t.batch_axes.empty(), "transform requires explicit logical axes");
      generation::size_product(t.sample_shape());
      return i;
    }
  }
  throw Status{ErrorCode::TypeMismatch, "transform named Tensor required"};
}
void image_shape(const ResultTensorSpec& input, const Frame& f) {
  const auto& dims = input.descriptor.shape;
  require(input.batch_axes.empty() && dims.size() == 3 && dims[0] == f.height &&
              dims[1] == f.width && dims[2] > 0,
          "transform source_frame/image shape mismatch");
  generation::size_product(dims);
}
void check_shape(const ResultTensorSpec& input,
                 const std::vector<std::uint64_t>& dims, ElementType type) {
  require(input.batch_axes.empty() && input.descriptor.shape == dims &&
              input.descriptor.element_type == type,
          "transform input shape/dtype mismatch");
}
SchemaTemplate image_schema(ElementType type, std::uint64_t h, std::uint64_t w,
                            std::uint64_t c) {
  return schema("photospider.transform.image",
                {spatial_member("values", type, {h, w, c}, true)});
}
SchemaTemplate map_schema(ElementType type, std::uint64_t h, std::uint64_t w) {
  return schema("photospider.transform.map",
                {spatial_member("map", type, {h, w, 2}, true),
                 spatial_member("valid", ElementType::UInt8, {h, w}, false)});
}
SchemaTemplate sample_schema(ElementType type, std::uint64_t h, std::uint64_t w,
                             std::uint64_t c) {
  return schema(
      "photospider.transform.sample",
      {spatial_member("values", type, {h, w, c}, true),
       spatial_member("valid", ElementType::UInt8, {h, w}, false),
       spatial_member("in_bounds", ElementType::UInt8, {h, w}, false)});
}
SchemaTemplate matrix_schema() {
  return schema(
      "photospider.transform.matrix",
      {generation::member("matrix", ElementType::Float64, {2, 3}, 2)});
}
Tap integer_tap(__int128 index, std::uint64_t extent, Boundary mode) {
  const auto n = static_cast<__int128>(extent);
  if (index >= 0 && index < n)
    return {static_cast<std::uint64_t>(index), 1, false, true};
  if (mode == Boundary::Constant)
    return {0, 1, true, false};
  if (mode == Boundary::Clamp)
    return {index < 0 ? 0 : extent - 1, 1, false, false};
  if (extent == 1)
    return {0, 1, false, false};
  const auto period = mode == Boundary::Wrap          ? n
                      : mode == Boundary::ReflectEdge ? 2 * n
                                                      : 2 * (n - 1);
  auto r = index % period;
  if (r < 0)
    r += period;
  if (mode != Boundary::Wrap && r >= n)
    r = mode == Boundary::ReflectEdge ? period - 1 - r : period - r;
  return {static_cast<std::uint64_t>(r), 1, false, false};
}
Tap absolute_tap(double base, __int128 shift, std::uint64_t extent,
                 Boundary mode) {
  finite_geometry(base);
  if (std::abs(base) < 0x1p126)
    return integer_tap(static_cast<__int128>(base) + shift, extent, mode);
  if (mode == Boundary::Constant)
    return {0, 1, true, false};
  if (mode == Boundary::Clamp)
    return {base < 0 ? 0 : extent - 1, 1, false, false};
  if (extent == 1)
    return {0, 1, false, false};
  const auto period = mode == Boundary::Wrap          ? extent
                      : mode == Boundary::ReflectEdge ? 2 * extent
                                                      : 2 * (extent - 1);
  auto result = integer_tap(
      static_cast<__int128>(std::fmod(base, static_cast<double>(period))) +
          shift,
      extent, mode);
  result.inside = false;
  return result;
}
namespace {
// In the inner Keys lobe, u=1-r. Both terms are nonnegative for -1<=a<=0.
double keys_inner(double r, double u, double a) {
  return u * (u * (1 + 2 * r) - a * r * r);
}

double keys_outer(double t, double u, double a) {
  const double weight = a * t * u * u;
  if (weight == 0 && a != 0 && t != 0 && u != 0)
    return -std::numeric_limits<double>::denorm_min();
  return weight;
}

// Tap lists contain only mathematically nonzero weights. A subnormal weight
// can round to zero during normalization while still selecting an Inf or NaN.
double normalized_weight(double weight, double sum) {
  const double value = weight / sum;
  return value == 0 && weight != 0
             ? std::copysign(std::numeric_limits<double>::denorm_min(), weight)
             : value;
}
// Bernstein form of the inner lobe uses nonnegative terms on its support.
double mitchell_inner(const FilterOptions& p, double r, double u) {
  return (1 - p.b / 3) * u * u * (1 + 2 * r) + (p.b + p.c) * u * r * r +
         p.b * r * r * r / 6;
}
double mitchell_outer(const FilterOptions& p, double t, double u) {
  if (u == 0)
    return 0;
  const double l = p.b * u, h = p.c * t, six_h = 6 * h;
  double diff = l - six_h;
  if (l != 0 && h != 0 &&
      std::abs(diff) <=
          8 * std::numeric_limits<double>::epsilon() * std::max(l, six_h))
    diff += (std::fma(p.b, u, -l) - std::fma(6., h, -six_h)) -
            6 * std::fma(p.c, t, -h);
  const double weight = u * u * diff / 6;
  return weight == 0 && diff != 0
             ? std::copysign(std::numeric_limits<double>::denorm_min(), diff)
             : weight;
}
// The Mitchell outer lobe is (2-r)^2 * (B*(2-r)-6*C*(r-1))/6.
// Keep the two integer distances in units of the resize denominator until
// after the subtraction. A true root must omit the source sample entirely.
template <class I>
double mitchell_resize_outer(const FilterOptions& p, I left, I right,
                             I denominator) {
  if (left <= 0)
    return 0;
  right *= 6;
  const auto l = static_cast<double>(left), r = static_cast<double>(right);
  const double positive = p.b * l, negative = p.c * r;
  double difference = positive - negative;
  if (positive && negative &&
      std::abs(difference) <= 8 * std::numeric_limits<double>::epsilon() *
                                  std::max(positive, negative)) {
    // Nearly equal terms have matching leading exponents. Each integer
    // product fits in 121 bits (a 53-bit significand times a scaled extent),
    // so alignment at their common low exponent also fits in 128 bits.
    const auto parts = [](double value) {
      std::uint64_t bits;
      std::memcpy(&bits, &value, sizeof(bits));
      return numeric_ops::BinaryParts::decode(bits, false);
    };
    const auto b = parts(p.b), c = parts(p.c);
    const auto exponent = std::min(b.exponent, c.exponent);
    using U = unsigned __int128;
    const U lhs = (static_cast<U>(left) * b.significand)
                  << (b.exponent - exponent);
    const U rhs = (static_cast<U>(right) * c.significand)
                  << (c.exponent - exponent);
    difference = std::ldexp(
        static_cast<double>(lhs < rhs ? rhs - lhs : lhs - rhs), exponent);
    if (lhs < rhs)
      difference = -difference;
  }
  const double d = static_cast<double>(denominator);
  const double u = l / d;
  const double weight = u * u * (difference / d) / 6;
  return weight == 0 && difference != 0
             ? std::copysign(std::numeric_limits<double>::denorm_min(),
                             difference)
             : weight;
}
}  // namespace
double kernel_value(const FilterOptions& p, double z) {
  const double r = std::abs(z);
  switch (p.kind) {
    case Filter::Linear:
      return std::max(1 - r, 0.0);
    case Filter::Keys:
      if (r == 1)
        return 0;
      if (r < 1)
        return ((p.a + 2) * r - (p.a + 3)) * r * r + 1;
      if (r < 2)
        return ((p.a * r - 5 * p.a) * r + 8 * p.a) * r - 4 * p.a;
      return 0;
    case Filter::Mitchell:
      if (r < 1)
        return mitchell_inner(p, r, 1 - r);
      return r < 2 ? mitchell_outer(p, r - 1, 2 - r) : 0;
    case Filter::Lanczos2:
    case Filter::Lanczos3: {
      const double a = p.kind == Filter::Lanczos2 ? 2 : 3;
      return r < a ? sincpi(z) * sincpi(z / a) : 0;
    }
  }
  return 0;
}
AxisTaps axis_taps(double coordinate, std::int64_t origin, std::uint64_t extent,
                   Boundary mode, const FilterOptions& p, const Work& work) {
  constexpr double scale = 1;
  finite_geometry(coordinate);
  const double base = std::floor(coordinate);
  const double center = coordinate - base - 0.5;
  if (p.kind == Filter::Linear && scale == 1) {
    const int first = center < 0 ? -1 : 0;
    const double weights[2] = {center < 0 ? -center : 1 - center,
                               center < 0 ? 1 + center : center};
    AxisTaps result;
    for (unsigned i = 0; i < 2; ++i)
      if (weights[i] != 0) {
        work.poll();
        auto t = absolute_tap(base, static_cast<__int128>(first) + i - origin,
                              extent, mode);
        t.weight = weights[i];
        result.push_back(t);
      }
    return result;
  }
  if (p.kind == Filter::Keys || p.kind == Filter::Mitchell) {
    // Form distances to the two nearest centers independently. Adding the
    // phase to an integer first can turn a nonzero outer tap into a root.
    const double phase =
        std::abs(base) < 0x1p52 ? coordinate - (base + .5) : center;
    const int first = phase < 0 ? -1 : 0;
    const double t = phase < 0 ? 1 + phase : phase;
    const double u = phase < 0 ? -phase : 1 - phase;
    const std::array<double, 4> weights =
        p.kind == Filter::Keys
            ? std::array<double, 4>{keys_outer(t, u, p.a),
                                    keys_inner(t, u, p.a),
                                    keys_inner(u, t, p.a),
                                    keys_outer(u, t, p.a)}
            : std::array<double, 4>{
                  mitchell_outer(p, t, u), mitchell_inner(p, t, u),
                  mitchell_inner(p, u, t), mitchell_outer(p, u, t)};
    AxisTaps result;
    double total = 0;
    for (int i = 0; i < 4; ++i) {
      work.poll();
      if (weights[i] == 0)
        continue;
      auto tap = absolute_tap(
          base, static_cast<__int128>(first + i - 1) - origin, extent, mode);
      tap.weight = weights[i];
      result.push_back(tap);
      total += tap.weight;
    }
    for (auto& tap : result)
      tap.weight = normalized_weight(tap.weight, total);
    return result;
  }
  const double radius = (p.kind == Filter::Linear     ? 1
                         : p.kind == Filter::Lanczos3 ? 3
                                                      : 2) *
                        scale;
  const auto range = support_range(center, radius, work);
  AxisTaps result;
  double total = 0;
  for (auto k = range.first; k <= range.second; ++k) {
    work.poll();
    const double weight =
        kernel_value(p, (center - static_cast<double>(k)) / scale);
    if (weight == 0)
      continue;
    auto tap =
        absolute_tap(base, static_cast<__int128>(k) - origin, extent, mode);
    tap.weight = weight;
    result.push_back(tap);
    total += weight;
  }
  if (!(total > 0) || !std::isfinite(total))
    arithmetic_failure();
  for (auto& tap : result)
    tap.weight = normalized_weight(tap.weight, total);
  return result;
}
template <class I, class Allocator>
void fill_resize_taps_impl(I index, I source, I target, Boundary mode,
                           const FilterOptions& p, bool antialias,
                           const Work& work,
                           std::vector<Tap, Allocator>* output) {
  // Form the distance in integer ratio units before conversion. This retains
  // exact source-center hits and exact kernel roots at nonbinary resize ratios.
  const I radius = p.kind == Filter::Linear     ? 1
                   : p.kind == Filter::Lanczos3 ? 3
                                                : 2;
  const I stretch = antialias && source > target ? source : target;
  const I center = (static_cast<I>(2) * index + 1) * source - target;
  const I denominator = static_cast<I>(2) * target;
  const auto floor_divide = [](I n, I d) {
    return n >= 0 ? n / d : -((-n + d - 1) / d);
  };
  const I first = floor_divide(center - 2 * radius * stretch, denominator);
  const I last = -floor_divide(-center - 2 * radius * stretch, denominator);
  if (last - first + 1 > static_cast<I>(work.limit - work.used))
    throw Status{ErrorCode::ResourceExhausted, "resize sampling support",
                 FailureReason::WorkLimit};
  auto& result = *output;
  const auto begin = result.size();
  double total = 0;
  for (I i = first; i <= last; ++i) {
    work.poll();
    const I distance = center - 2 * i * target;
    const double z =
        static_cast<double>(distance) / static_cast<double>(2 * stretch);
    const I magnitude = distance < 0 ? -distance : distance;
    const I unit = 2 * stretch;
    double weight;
    if (p.kind == Filter::Linear) {
      weight =
          magnitude < unit ? static_cast<double>(unit - magnitude) / unit : 0;
    } else if (p.kind == Filter::Keys) {
      if (magnitude < unit)
        weight = keys_inner(std::abs(z),
                            static_cast<double>(unit - magnitude) / unit, p.a);
      else if (magnitude < 2 * unit)
        weight =
            keys_outer(static_cast<double>(magnitude - unit) / unit,
                       static_cast<double>(2 * unit - magnitude) / unit, p.a);
      else
        weight = 0;
    } else if (p.kind == Filter::Mitchell) {
      weight =
          magnitude >= unit
              ? mitchell_resize_outer(p, 2 * unit - magnitude, magnitude - unit,
                                      unit)
              : mitchell_inner(p, std::abs(z),
                               static_cast<double>(unit - magnitude) / unit);
    } else {
      weight = kernel_value(p, z);
    }
    if (weight == 0)
      continue;
    auto tap = integer_tap(i, source, mode);
    tap.weight = weight;
    result.push_back(tap);
    total += weight;
  }
  if (!(total > 0) || !std::isfinite(total))
    arithmetic_failure();
  for (auto i = begin; i < result.size(); ++i)
    result[i].weight = normalized_weight(result[i].weight, total);
}
template <class Allocator>
void fill_resize_taps(std::uint64_t index, std::uint64_t source,
                      std::uint64_t target, Boundary mode,
                      const FilterOptions& p, bool antialias, const Work& work,
                      std::vector<Tap, Allocator>* output) {
  // The largest intermediate here is (2*i+1)*source plus the kernel radius.
  if ((source | target) < (UINT64_C(1) << 30)) {
    fill_resize_taps_impl<std::int64_t>(index, source, target, mode, p,
                                        antialias, work, output);
  } else {
    fill_resize_taps_impl<__int128>(index, source, target, mode, p, antialias,
                                    work, output);
  }
}
template <class Allocator>
void fill_area_taps(std::uint64_t index, std::uint64_t source,
                    std::uint64_t target, const Work& work,
                    std::vector<Tap, Allocator>* output) {
  // An integral reduction covers whole source cells of identical area.
  if (source >= target && source % target == 0) {
    const auto count = source / target, first = index * count;
    const double weight = 1.0 / static_cast<double>(count);
    for (std::uint64_t i = first; i < first + count; ++i) {
      work.poll();
      output->push_back({i, weight, false, true});
    }
    return;
  }
  using U = unsigned __int128;
  const U left = static_cast<U>(index) * source;
  const U right = static_cast<U>(index + 1) * source;
  const auto first = static_cast<std::uint64_t>(left / target);
  const auto last = static_cast<std::uint64_t>((right - 1) / target);
  auto& result = *output;
  for (auto i = first; i <= last; ++i) {
    work.poll();
    const U overlap = std::min(right, static_cast<U>(i + 1) * target) -
                      std::max(left, static_cast<U>(i) * target);
    result.push_back(
        {i, static_cast<double>(overlap) / static_cast<double>(source), false,
         true});
  }
}

std::vector<Tap> resize_taps(std::uint64_t index, std::uint64_t source,
                             std::uint64_t target, Boundary mode,
                             const FilterOptions& p, bool antialias,
                             const Work& work) {
  std::vector<Tap> result;
  fill_resize_taps(index, source, target, mode, p, antialias, work, &result);
  return result;
}
std::vector<Tap> area_taps(std::uint64_t index, std::uint64_t source,
                           std::uint64_t target, const Work& work) {
  std::vector<Tap> result;
  fill_area_taps(index, source, target, work, &result);
  return result;
}
void append_resize_taps(std::uint64_t index, std::uint64_t source,
                        std::uint64_t target, Boundary mode,
                        const FilterOptions& p, bool antialias,
                        const Work& work, std::pmr::vector<Tap>* taps) {
  fill_resize_taps(index, source, target, mode, p, antialias, work, taps);
}
void append_area_taps(std::uint64_t index, std::uint64_t source,
                      std::uint64_t target, const Work& work,
                      std::pmr::vector<Tap>* taps) {
  fill_area_taps(index, source, target, work, taps);
}
EwaTap ewa_plan_tap(const EwaPlan& plan, std::int64_t ix, std::int64_t iy) {
  const double dx = static_cast<double>(ix) - plan.cx;
  const double dy = static_cast<double>(iy) - plan.cy;
  const double numerator =
      plan.c11 * dx * dx - 2 * plan.c01 * dx * dy + plan.c00 * dy * dy;
  if (!(numerator < plan.determinant))
    return {};
  const double r2 = numerator / plan.determinant;
  const double weight = std::exp(-2.0) * std::expm1(2 * (1 - r2));
  if (weight == 0)
    return {};
  return {absolute_tap(plan.base_x, static_cast<__int128>(ix) - plan.source.x,
                       plan.source.width, plan.bx),
          absolute_tap(plan.base_y, static_cast<__int128>(iy) - plan.source.y,
                       plan.source.height, plan.by),
          weight};
}
EwaPlan ewa_plan(double x, double y, const Frame& source, Boundary bx,
                 Boundary by, const std::array<double, 4>& j,
                 double max_anisotropy, const Work& work) {
  finite_geometry(x);
  finite_geometry(y);
  double scale = 0;
  for (double v : j) {
    finite_geometry(v);
    scale = std::max(scale, std::abs(v));
  }
  double c00 = 1, c01 = 0, c11 = 1;
  if (scale != 0) {
    const double j00 = j[0] / scale, j01 = j[1] / scale;
    const double j10 = j[2] / scale, j11 = j[3] / scale;
    const double xx = j00 * j00 + j01 * j01;
    const double xy = j00 * j10 + j01 * j11;
    const double yy = j10 * j10 + j11 * j11;
    const double lambda = (xx + yy + std::hypot(xx - yy, 2 * xy)) / 2;
    const double determinant = j00 * j11 - j01 * j10;
    const double sigma1 = scale * std::sqrt(lambda);
    finite_geometry(sigma1);
    (void)support_range(0, std::max(1.0, sigma1), work);
    const double minor = determinant * determinant / lambda;
    const double major_squared = scale * scale * lambda;
    const double minor_squared = scale * scale * minor;
    const double a_squared = std::max(1.0, major_squared);
    const double capped_squared = a_squared / max_anisotropy / max_anisotropy;
    const double b_squared = std::max({1.0, minor_squared, capped_squared});
    if (a_squared == b_squared) {
      c00 = c11 = a_squared;
    } else if (minor_squared >= 1 && minor_squared >= capped_squared) {
      // Preserve the supplied covariance when no axis widening is needed.
      // A trigonometric eigenbasis can move exact r2=1 taps inside support.
      c00 = j[0] * j[0] + j[1] * j[1];
      c01 = j[0] * j[2] + j[1] * j[3];
      c11 = j[2] * j[2] + j[3] * j[3];
    } else {
      const double factor = (a_squared - b_squared) / (lambda - minor);
      c00 = b_squared + factor * (xx - minor);
      c01 = factor * xy;
      c11 = b_squared + factor * (yy - minor);
    }
  }
  const double base_x = std::floor(x), base_y = std::floor(y);
  const double cx = x - base_x - 0.5, cy = y - base_y - 0.5;
  const auto xr = support_range(cx, std::sqrt(c00), work);
  const auto yr = support_range(cy, std::sqrt(c11), work);
  const double determinant = c00 * c11 - c01 * c01;
  if (!(determinant > 0) || !std::isfinite(determinant))
    arithmetic_failure();
  const auto count = static_cast<unsigned __int128>(xr.second - xr.first + 1) *
                     static_cast<unsigned __int128>(yr.second - yr.first + 1);
  if (count > work.limit - work.used)
    throw Status{ErrorCode::ResourceExhausted, "transform EWA support",
                 FailureReason::WorkLimit};
  EwaPlan result{source, bx,  by,  base_x,      base_y, cx, cy,
                 c00,    c01, c11, determinant, xr,     yr};
  for (auto iy = yr.first; iy <= yr.second; ++iy) {
    for (auto ix = xr.first; ix <= xr.second; ++ix) {
      work.poll();
      const auto tap = ewa_plan_tap(result, ix, iy);
      if (tap.weight == 0)
        continue;
      result.first = tap;
      result.inside &= tap.x.inside && tap.y.inside;
      ++result.count;
      result.total += tap.weight;
    }
  }
  if (!(result.total > 0) || !std::isfinite(result.total))
    arithmetic_failure();
  return result;
}
std::uint64_t sample_bits(const Reader& r, unsigned source,
                          unsigned source_member, unsigned border,
                          std::uint64_t c, const Tap& x, const Tap& y) {
  return x.constant || y.constant
             ? r.bits(border, 0, Coordinate{c})
             : r.bits(source, source_member, Coordinate{y.index, x.index, c});
}
std::uint64_t weighted_sample(const Reader& r, unsigned source,
                              unsigned source_member, unsigned border,
                              std::uint64_t c, ElementType type,
                              const AxisTaps& xs, const AxisTaps& ys,
                              const Work& work) {
  if (xs.size() == 1 && ys.size() == 1 && xs[0].weight == 1 &&
      ys[0].weight == 1) {
    work.poll();
    return sample_bits(r, source, source_member, border, c, xs[0], ys[0]);
  }
  double sum = 0;
  for (const auto& y : ys) {
    for (const auto& x : xs) {
      // Both axis lists contain only nonzero taps. Preserve the contribution
      // of a nonfinite sample even when the 2-D product underflows.
      double weight = x.weight * y.weight;
      if (weight == 0)
        weight =
            std::copysign(std::numeric_limits<double>::denorm_min(), weight);
      work.poll();
      sum += raw_number(sample_bits(r, source, source_member, border, c, x, y),
                        type) *
             weight;
    }
  }
  return generation::convert(sum, type == ElementType::Float32);
}
std::uint64_t weighted_ewa(const Reader& r, unsigned source,
                           unsigned source_member, unsigned border,
                           std::uint64_t c, ElementType type,
                           const EwaPlan& plan, const Work& work) {
  if (plan.count == 1) {
    work.poll();
    return sample_bits(r, source, source_member, border, c, plan.first.x,
                       plan.first.y);
  }
  double sum = 0;
  for (auto iy = plan.yr.first; iy <= plan.yr.second; ++iy) {
    for (auto ix = plan.xr.first; ix <= plan.xr.second; ++ix) {
      work.poll();
      const auto tap = ewa_plan_tap(plan, ix, iy);
      const double weight = tap.weight / plan.total;
      if (weight == 0)
        continue;
      sum += raw_number(
                 sample_bits(r, source, source_member, border, c, tap.x, tap.y),
                 type) *
             weight;
    }
  }
  return generation::convert(sum, type == ElementType::Float32);
}
std::uint64_t geometry_bits(double value, ElementType type) {
  finite_geometry(value);
  if (type == ElementType::Float32)
    finite_geometry(static_cast<float>(value));
  return generation::convert(value, type == ElementType::Float32);
}
}  // namespace ps::plugin_internal::transform
