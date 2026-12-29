#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>

namespace cms::authz {

/// @brief Actor kinds matching proto/cms/v1/common.proto.
///
/// `teacher` is a human staff actor: it passes the same capability and
/// organization/classroom membership or ownership checks as any other user.
/// Only `service` carries the machine-to-machine bypass.
enum class ActorKind : std::uint8_t {
  unspecified = 0,
  learner = 1,
  admin = 2,
  service = 3,
  peer_unix = 4,
  teacher = 5,
};

/// @brief Complete Wave 0 capability vocabulary matching proto/cms/v1/common.proto verbatim.
enum class Capability : std::uint8_t {
  content_read = 0,
  content_write = 1,
  content_publish = 2,
  submission_read = 3,
  submission_grade = 4,
  user_read = 5,
  user_write = 6,
  user_approve = 7,
  settings_read = 8,
  settings_write = 9,
  settings_secret_write = 10,
  infra_read = 11,
  infra_write = 12,
  audit_read = 13,
  schema_apply = 14,
  generation_write = 15,
  classroom_read = 16,
  classroom_manage = 17,
  similarity_review = 18,
};

inline constexpr std::size_t CAPABILITY_COUNT = 19;
static_assert(CAPABILITY_COUNT <= 64U, "CapabilityMask is backed by std::uint64_t");

/// @brief Mapping entry pairing a Capability enumerator with its canonical wire string.
struct CapabilityEntry {
  Capability capability;
  std::string_view name;
};

inline constexpr std::array<CapabilityEntry, CAPABILITY_COUNT> CAPABILITY_TABLE{{
    {Capability::content_read, "content:read"},
    {Capability::content_write, "content:write"},
    {Capability::content_publish, "content:publish"},
    {Capability::submission_read, "submission:read"},
    {Capability::submission_grade, "submission:grade"},
    {Capability::user_read, "user:read"},
    {Capability::user_write, "user:write"},
    {Capability::user_approve, "user:approve"},
    {Capability::settings_read, "settings:read"},
    {Capability::settings_write, "settings:write"},
    {Capability::settings_secret_write, "settings:secret_write"},
    {Capability::infra_read, "infra:read"},
    {Capability::infra_write, "infra:write"},
    {Capability::audit_read, "audit:read"},
    {Capability::schema_apply, "schema:apply"},
    {Capability::generation_write, "generation:write"},
    {Capability::classroom_read, "classroom:read"},
    {Capability::classroom_manage, "classroom:manage"},
    {Capability::similarity_review, "similarity:review"},
}};

/// @brief Closed uint64_t bitset representing granted or scoped capabilities.
class CapabilityMask {
 public:
  constexpr CapabilityMask() noexcept = default;

  /// @brief Rebuilds a mask from raw bits, clearing any undefined high bits.
  /// @param raw_bits Bitmask integer.
  /// @return Sanitized CapabilityMask.
  [[nodiscard]] static constexpr auto from_bits(std::uint64_t raw_bits) noexcept -> CapabilityMask {
    CapabilityMask mask;
    for (const auto& entry : CAPABILITY_TABLE) {
      const auto bit = bit_of(entry.capability);
      if ((raw_bits & bit) != 0U) {
        mask.bits_ |= bit;
      }
    }
    return mask;
  }

  /// @brief Returns a mask containing all defined Wave 0 capabilities.
  /// @return Full capability mask.
  [[nodiscard]] static constexpr auto all() noexcept -> CapabilityMask {
    CapabilityMask mask;
    for (const auto& entry : CAPABILITY_TABLE) {
      mask.bits_ |= bit_of(entry.capability);
    }
    return mask;
  }

  /// @brief Checks whether a specific capability bit is set.
  /// @param capability Capability to test.
  /// @return True when set.
  [[nodiscard]] constexpr auto has(Capability capability) const noexcept -> bool {
    return (bits_ & bit_of(capability)) != 0U;
  }

  /// @brief Whether no capabilities are granted.
  /// @return True when mask is zero.
  [[nodiscard]] constexpr auto is_empty() const noexcept -> bool { return bits_ == 0U; }

  /// @brief Grants a capability bit.
  /// @param capability Capability to enable.
  constexpr void grant(Capability capability) noexcept { bits_ |= bit_of(capability); }

  /// @brief Revokes a capability bit.
  /// @param capability Capability to clear.
  constexpr void revoke(Capability capability) noexcept { bits_ &= ~bit_of(capability); }

  /// @brief Intersects this mask with another (principal_caps & token_scopes).
  /// @param other Mask to intersect with.
  /// @return Intersection mask.
  [[nodiscard]] constexpr auto intersect(CapabilityMask other) const noexcept -> CapabilityMask {
    CapabilityMask result;
    result.bits_ = bits_ & other.bits_;
    return result;
  }

  /// @brief Bitwise intersection operator.
  /// @param other Right-hand mask.
  /// @return Intersection mask.
  [[nodiscard]] constexpr auto operator&(CapabilityMask other) const noexcept -> CapabilityMask {
    return intersect(other);
  }

  /// @brief Underlying bit representation.
  /// @return Raw uint64_t mask.
  [[nodiscard]] constexpr auto bits() const noexcept -> std::uint64_t { return bits_; }

  friend constexpr auto operator==(const CapabilityMask&, const CapabilityMask&) noexcept
      -> bool = default;

 private:
  [[nodiscard]] static constexpr auto bit_of(Capability capability) noexcept -> std::uint64_t {
    return std::uint64_t{1} << static_cast<std::uint64_t>(capability);
  }

  std::uint64_t bits_{0};
};

/// @brief Authenticated actor context evaluated by Scoped-ABAC policy functions.
struct ActorContext {
  std::string principal_id;
  ActorKind kind{ActorKind::unspecified};
  CapabilityMask effective_caps;
  bool step_up_elevated{false};
  std::string service_name;
  std::vector<std::string> org_memberships;
  std::vector<std::string> classroom_memberships;
  std::vector<std::string> managed_classrooms;
};

/// @brief Task attributes evaluated for Scoped-ABAC task access decisions.
struct TaskResource {
  std::string task_id;
  std::string organization_id;
  bool is_published{false};
  std::string owner_id;
  std::vector<std::string> classroom_ids;
};

/// @brief Classroom attributes evaluated for Scoped-ABAC classroom access decisions.
struct ClassroomResource {
  std::string classroom_id;
  std::string organization_id;
  bool requires_manage{false};
};

/// @brief Converts a Capability enum value to its canonical wire string.
/// @param capability Capability enumerator.
/// @return Canonical name or empty view if invalid.
[[nodiscard]] auto capability_to_string(Capability capability) noexcept -> std::string_view;

/// @brief Fail-closed parser mapping a wire string to a Capability.
/// @param name Wire capability string.
/// @return Parsed Capability or permission_denied error on unknown input.
[[nodiscard]] auto parse_capability(std::string_view name) -> Result<Capability>;

/// @brief Parses a list of capability names fail-closed into a CapabilityMask.
/// @param names Wire capability strings.
/// @return CapabilityMask or permission_denied error naming the rejected entry.
[[nodiscard]] auto parse_capability_mask(std::span<const std::string> names)
    -> Result<CapabilityMask>;

/// @brief Computes effective capabilities as the strict intersection of live principal grants and token scopes.
/// @param principal_caps Live principal capabilities.
/// @param token_scopes Scopes attached to the credential.
/// @return Intersection mask.
[[nodiscard]] auto effective_capabilities(CapabilityMask principal_caps,
                                          CapabilityMask token_scopes) noexcept -> CapabilityMask;

/// @brief Converts an ActorKind enum value to its canonical lowercase wire string.
/// @param kind ActorKind enumerator.
/// @return Canonical string or empty view for unspecified/unknown.
[[nodiscard]] auto actor_kind_to_string(ActorKind kind) noexcept -> std::string_view;

/// @brief Fail-closed parser mapping a wire string to an ActorKind.
/// @param name Wire actor kind string.
/// @return Parsed ActorKind or invalid_argument error.
[[nodiscard]] auto parse_actor_kind(std::string_view name) -> Result<ActorKind>;

/// @brief Evaluates whether an actor may read or write a task resource.
/// @param actor Authenticated actor context.
/// @param task Target task resource.
/// @param require_write True for mutating access, false for read access.
/// @return True when permitted.
[[nodiscard]] auto can_access_task(const ActorContext& actor, const TaskResource& task,
                                   bool require_write = false) noexcept -> bool;

/// @brief Evaluates whether an actor may access or manage a classroom resource.
/// @param actor Authenticated actor context.
/// @param classroom Target classroom resource.
/// @return True when permitted.
[[nodiscard]] auto can_access_classroom(const ActorContext& actor,
                                        const ClassroomResource& classroom) noexcept -> bool;

/// @brief Evaluates whether an actor may invoke a privileged control operation.
/// @param actor Authenticated actor context.
/// @param required Required capability bit.
/// @return True only for peer_unix or step-up elevated admin holding the required capability.
[[nodiscard]] auto can_perform_privileged_control(const ActorContext& actor,
                                                  Capability required) noexcept -> bool;

/// @brief Evaluates whether an actor may record task certification evidence.
/// @param actor Authenticated actor context.
/// @return True strictly for judge holding content:publish or generator holding generation:write.
[[nodiscard]] auto can_certify_task(const ActorContext& actor) noexcept -> bool;

}  // namespace cms::authz
