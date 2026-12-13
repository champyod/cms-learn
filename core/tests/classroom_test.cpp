#include <catch2/catch_test_macros.hpp>

#include "cms/capability.hpp"
#include "cms/classroom.hpp"

namespace {

auto expected_owner() -> cms::CapabilitySet {
  cms::CapabilitySet set;
  set.grant(cms::Capability::user_write);
  set.grant(cms::Capability::user_approve);
  set.grant(cms::Capability::submission_read);
  set.grant(cms::Capability::content_read);
  set.grant(cms::Capability::content_write);
  return set;
}

auto expected_teacher() -> cms::CapabilitySet {
  cms::CapabilitySet set;
  set.grant(cms::Capability::user_approve);
  set.grant(cms::Capability::submission_read);
  set.grant(cms::Capability::content_read);
  return set;
}

}  // namespace

TEST_CASE("a classroom role carries exactly the capabilities the record names", "[classroom]") {
  REQUIRE(cms::classroom_role_capabilities(cms::ClassroomRole::owner) == expected_owner());
  REQUIRE(cms::classroom_role_capabilities(cms::ClassroomRole::teacher) == expected_teacher());
  REQUIRE(cms::classroom_role_capabilities(cms::ClassroomRole::learner) == cms::CapabilitySet{});
}

TEST_CASE("a teacher cannot write content, remove a member, or write an account", "[classroom]") {
  const auto teacher = cms::classroom_role_capabilities(cms::ClassroomRole::teacher);
  REQUIRE_FALSE(teacher.has(cms::Capability::content_write));
  REQUIRE_FALSE(teacher.has(cms::Capability::user_write));
  REQUIRE_FALSE(teacher.has(cms::Capability::user_read));
  REQUIRE_FALSE(teacher.has(cms::Capability::settings_write));
}

TEST_CASE("a classroom role round-trips through its name, and an unknown name is no role", "[classroom]") {
  for (const auto& entry : cms::k_classroom_role_names) {
    REQUIRE(cms::classroom_role_from_text(entry.name) == entry.role);
    REQUIRE(cms::classroom_role_name(entry.role) == entry.name);
  }
  REQUIRE_FALSE(cms::classroom_role_from_text("head").has_value());
  REQUIRE_FALSE(cms::classroom_role_from_text("").has_value());
  REQUIRE_FALSE(cms::classroom_role_from_text("Owner").has_value());
}
