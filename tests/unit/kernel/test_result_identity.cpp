#include <algorithm>
#include <array>
#include <cstdint>
#include <memory>
#include <thread>
#include <type_traits>
#include <utility>

#include "data/prepared_result_member.hpp"
#include "data/result_window_access.hpp"
#include "photospider/core/resource_allocator.hpp"
#include "photospider/data/result_identity.hpp"
#include "support/fixed_operation_fixture.hpp"
#include "support/status_check.hpp"

namespace {
int paged_span_lifetime() {
  using Member = ps::data_internal::PreparedResultMember;
  constexpr std::size_t count = 65;
  auto schema = ps::test::fixed_fixture::schema();
  auto& descriptor = schema.tensors[0].descriptor;
  descriptor.shape = {2 * count - 1};
  const auto coverage = ps::Footprint::all(descriptor.shape);
  PS_REQUIRE_OK(coverage);
  struct Geometry {
    std::array<std::uint64_t, 8> origin{}, shape{};
    std::array<std::int64_t, 8> strides{-1};
    std::uint64_t bytes = 2;
  };
  std::array<Geometry, count> geometry{};
  const auto at = [](const void* source, std::size_t i) -> Member::Geometry {
    const auto& g = static_cast<const Geometry*>(source)[i];
    return {g.origin, g.shape, g.strides,      g.shape[0] - 1,
            g.bytes,  1,       g.shape[0] == 1};
  };
  for (std::size_t i = 0; i < count; ++i) {
    geometry[i].origin[0] = i * 2;
    geometry[i].shape[0] = i + 1 == count ? 1 : 2;
  }
  ps::ResourceBudget geometry_root, backing_root, result_root;
  const auto initial = geometry_root.statistics();
  ps::TensorSpan first, tail;
  std::uint64_t all_bytes = 0;
  {
    ps::ResourceVector<Member> directory;
    {
      ps::ResourceAllocationScope scope(geometry_root);
      geometry[42].bytes = 1;
      auto invalid = Member::prepare(coverage.value(), descriptor, count,
                                     geometry.data(), at);
      PS_CHECK(!invalid.ok() &&
               invalid.status().code == ps::ErrorCode::InvalidArgument);
      PS_CHECK(geometry_root.statistics().live.values == initial.live.values);
      geometry[42].bytes = 2;
      geometry[42].origin[0] = descriptor.shape[0];
      auto outside = Member::prepare(coverage.value(), descriptor, count,
                                     geometry.data(), at);
      PS_CHECK(!outside.ok() &&
               outside.status().code == ps::ErrorCode::InvalidArgument);
      PS_CHECK(geometry_root.statistics().live.values == initial.live.values);
      geometry[42].origin[0] = 84;
      auto temporary_descriptor = descriptor;
      auto member = Member::prepare(coverage.value(), temporary_descriptor,
                                    count, geometry.data(), at);
      PS_REQUIRE_OK(member);
      directory.push_back(member.take_value());
    }
    all_bytes = geometry_root.statistics().allocated_metadata_bytes;
    ps::ResourceVector<std::shared_ptr<const ps::CpuStorage>> owners;
    for (std::size_t i = 0; i < count; ++i) {
      auto allocated = backing_root.allocator().allocate(2);
      PS_REQUIRE_OK(allocated);
      auto writable = allocated.take_value();
      writable.data()[0] = static_cast<std::uint8_t>(2 * i + 1);
      writable.data()[1] = static_cast<std::uint8_t>(2 * i);
      owners.push_back(std::move(writable).freeze());
    }
    auto builder = ps::ResultBuilder::start(result_root, schema, "paged", {});
    PS_REQUIRE_OK(builder);
    auto sealed = Member::bind_and_seal(builder.take_value(), directory,
                                        std::move(owners));
    PS_REQUIRE_OK(sealed);
    auto facts = sealed.value().descriptor();
    PS_REQUIRE_OK(facts);
    auto indexed = ps::execution_internal::ResultWindowAccess::binding_span(
        sealed.value(), facts.value(), 0, 0, ps::Region({{0, 2}}));
    PS_REQUIRE_OK(indexed);
    first = indexed.take_value();
    auto window =
        sealed.value().acquire_tensor(facts.value(), 0, ps::Region({{128, 1}}));
    PS_REQUIRE_OK(window);
    auto last = window.value().affine_view();
    PS_REQUIRE_OK(last);
    tail = last.take_value();
  }
  const auto two_pages = geometry_root.statistics().allocated_metadata_bytes;
  PS_CHECK(two_pages && two_pages < all_bytes && tail.has_tile_padding());
  PS_CHECK(first.descriptor().shape == descriptor.shape &&
           tail.descriptor().shape == descriptor.shape);
  auto offset = first.byte_address({1});
  PS_REQUIRE_OK(offset);
  PS_CHECK(first.bytes().data()[offset.value()] == 1);
  first = {};
  const auto one_tile = geometry_root.statistics().allocated_metadata_bytes;
  PS_CHECK(one_tile && one_tile < two_pages);
  offset = tail.byte_address({128});
  PS_REQUIRE_OK(offset);
  PS_CHECK(tail.bytes().data()[offset.value()] == 129);
  std::thread release(
      [retained = std::move(tail)]() mutable { retained = {}; });
  release.join();
  PS_CHECK(geometry_root.statistics().live.values == initial.live.values &&
           geometry_root.statistics().allocated_metadata_bytes ==
               initial.allocated_metadata_bytes);
  ps::ResourceLimits limits;
  limits.capacity[ps::ResourceKind::Entries] = 3;
  ps::ResourceBudget tight(limits);
  ps::ResourceAllocationScope limited(tight);
  bool rejected = false;
  try {
    auto member = Member::prepare(coverage.value(), descriptor, count,
                                  geometry.data(), at);
    rejected = !member.ok() &&
               member.status().code == ps::ErrorCode::ResourceExhausted;
  } catch (const std::bad_alloc&) {
    rejected = true;
  }
  PS_CHECK(rejected &&
           tight.statistics().live[ps::ResourceKind::Entries] == 0 &&
           !tight.statistics().allocated_metadata_bytes);
  return 0;
}
int sealed_shared_backing() {
  using ps::data_internal::PreparedResultMember;
  constexpr std::size_t bytes = 65536;
  auto schema = ps::test::fixed_fixture::schema();
  schema.tensors[0].descriptor.shape = {bytes};
  auto second = schema.tensors[0];
  second.key = "second";
  schema.tensors.push_back(std::move(second));
  const auto region = ps::Region::whole({bytes});
  const auto whole = ps::Footprint::all({bytes});
  PS_REQUIRE_OK(whole);
  ps::ResourceVector<PreparedResultMember> directory;
  for (const auto& member : schema.tensors) {
    directory.emplace_back(whole.value());
    PS_REQUIRE_OK(directory.back().append(member.descriptor, region, {0, {1}},
                                          bytes, false));
  }
  const ps::ResourceBudget source, destination;
  auto first = source.allocator().allocate(bytes);
  auto separate = source.allocator().allocate(bytes);
  PS_REQUIRE_OK(first);
  PS_REQUIRE_OK(separate);
  auto writable = first.take_value();
  writable.data()[3] = 91;
  auto shared = std::move(writable).freeze();
  auto different = std::move(separate.take_value()).freeze();
  auto seal = [&](const std::shared_ptr<const ps::CpuStorage>& right) {
    auto builder = ps::ResultBuilder::start(destination, schema, "shared",
                                            {bytes + bytes / 2});
    if (!builder.ok())
      return ps::Result<ps::ResultRef>(builder.status());
    return PreparedResultMember::bind_and_seal(builder.take_value(), directory,
                                               {shared, right});
  };
  auto rejected = seal(different);
  PS_CHECK(!rejected.ok() &&
           rejected.status().code == ps::ErrorCode::ResourceExhausted);
  PS_CHECK(destination.statistics().live[ps::ResourceKind::Referenced] == 0);
  {
    auto result = seal(shared);
    PS_REQUIRE_OK(result);
    shared.reset();
    auto facts = result.value().descriptor();
    PS_REQUIRE_OK(facts);
    PS_CHECK(facts.value().sealed() && facts.value().tensor_count() == 2);
    PS_CHECK(destination.statistics().live[ps::ResourceKind::Referenced] ==
             bytes);
    for (unsigned member = 0; member < 2; ++member) {
      std::uint8_t value = 0;
      PS_REQUIRE_OK(result.value().read_tensor(facts.value(), member, {3},
                                               &value, sizeof(value)));
      PS_CHECK(value == 91);
    }
  }
  PS_CHECK(destination.statistics().live[ps::ResourceKind::Referenced] == 0);
  return 0;
}
}  // namespace
int main() {
  PS_CHECK(sealed_shared_backing() == 0);
  PS_CHECK(paged_span_lifetime() == 0);
  using ps::data_internal::ResultIdentity;
  static_assert(!std::is_copy_constructible_v<ResultIdentity>);
  static_assert(!std::is_copy_assignable_v<ResultIdentity>);
  auto schema = ps::test::fixed_fixture::schema();
  auto reserved = ResultIdentity::reserve();
  PS_REQUIRE_OK(reserved);
  auto token = reserved.take_value();
  const auto id = token.id();
  auto moved = std::move(token);
  PS_CHECK(id && !token.id() && moved.id() == id);
  auto made =
      std::move(moved).materialize(ps::ResourceBudget{}, schema, "reserved");
  PS_REQUIRE_OK(made);
  PS_CHECK(!moved.id());
  auto builder = made.take_value();
  const std::uint8_t bytes[] = {1, 2, 3, 4};
  PS_REQUIRE_OK(builder.publish_tensor(0, ps::Region::whole({4}),
                                       {bytes, sizeof(bytes)}));
  auto sealed = builder.seal();
  PS_REQUIRE_OK(sealed);
  auto result = sealed.take_value();
  PS_CHECK(result.object_id() == id);
  auto again =
      std::move(moved).materialize(ps::ResourceBudget{}, schema, "repeated");
  PS_CHECK(!again.ok() &&
           again.status().code == ps::ErrorCode::InvalidArgument);
  auto descriptor = result.descriptor();
  PS_REQUIRE_OK(descriptor);
  auto ordinary =
      ps::ResultBuilder::start(ps::ResourceBudget{}, schema, "ordinary");
  PS_REQUIRE_OK(ordinary);
  auto ordinary_builder = ordinary.take_value();
  PS_REQUIRE_OK(ordinary_builder.publish_tensor(0, ps::Region::whole({4}),
                                                {bytes, sizeof(bytes)}));
  auto other = ordinary_builder.seal();
  PS_REQUIRE_OK(other);
  PS_CHECK(other.value().object_id() != id);
  std::uint8_t sample = 0;
  PS_CHECK(
      !other.value().read_tensor(descriptor.value(), 0, {0}, &sample, 1).ok());
  PS_REQUIRE_OK(result.read_tensor(descriptor.value(), 0, {0}, &sample, 1));
  PS_CHECK(sample == 1);

  // Rejected construction burns its reservation, including resource rejection.
  auto rejected_token = ResultIdentity::reserve();
  PS_REQUIRE_OK(rejected_token);
  auto rejected_identity = rejected_token.take_value();
  const auto rejected_id = rejected_identity.id();
  ps::ResourceLimits limits;
  limits.capacity[ps::ResourceKind::Metadata] = 0;
  ps::ResourceBudget budget(limits);
  auto rejected =
      std::move(rejected_identity).materialize(budget, schema, "budget");
  PS_CHECK(!rejected.ok() &&
           rejected.status().code == ps::ErrorCode::ResourceExhausted);
  PS_CHECK(!rejected_identity.id());
  PS_CHECK(budget.statistics().live[ps::ResourceKind::Metadata] == 0);
  auto fresh = ResultIdentity::reserve();
  PS_REQUIRE_OK(fresh);
  PS_CHECK(fresh.value().id() != rejected_id);

  // Ordinary builders and deferred identities share one concurrent allocator.
  std::array<std::array<std::uint64_t, 64>, 4> identities{};
  std::array<std::thread, 4> threads;
  for (unsigned worker = 0; worker < threads.size(); ++worker) {
    threads[worker] = std::thread([&, worker] {
      for (unsigned i = 0; i < identities[worker].size(); ++i) {
        if (i % 2) {
          auto value = ResultIdentity::reserve();
          if (value.ok())
            identities[worker][i] = value.value().id();
        } else {
          auto value = ps::ResultBuilder::start(ps::ResourceBudget{}, schema,
                                                "concurrent");
          if (value.ok())
            identities[worker][i] = value.value().reference().object_id();
        }
      }
    });
  }
  for (auto& thread : threads)
    thread.join();
  std::array<std::uint64_t, 256> sorted{};
  for (unsigned i = 0; i < identities.size(); ++i)
    std::copy(identities[i].begin(), identities[i].end(),
              sorted.begin() + i * identities[i].size());
  std::sort(sorted.begin(), sorted.end());
  PS_CHECK(sorted.front() != 0);
  PS_CHECK(std::adjacent_find(sorted.begin(), sorted.end()) == sorted.end());
  return 0;
}
