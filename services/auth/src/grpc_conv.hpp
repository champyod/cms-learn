#pragma once

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include <google/protobuf/repeated_field.h>
#include <google/protobuf/timestamp.pb.h>

#include <cms/auth/session_store.hpp>
#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>
#include <cms/v1/auth.pb.h>
#include <cms/v1/common.pb.h>

namespace cms::auth::grpc_detail {

/// @brief Whether the verified caller assertion explicitly carries @p capability.
[[nodiscard]] auto claim_has_capability(const cms::rpc::VerifiedCall& call,
                                        std::string_view capability) noexcept -> bool;

void set_timestamp(google::protobuf::Timestamp* target, std::int64_t epoch_seconds);
[[nodiscard]] cms::v1::Locale locale_from_text(std::string_view locale);
[[nodiscard]] cms::v1::PrincipalStatus status_from_text(std::string_view status);
[[nodiscard]] std::string text_from_status_filter(cms::v1::PrincipalStatus status);
[[nodiscard]] cms::v1::AccountRole role_from_text(std::string_view role);
[[nodiscard]] std::string text_from_role_filter(cms::v1::AccountRole role);
[[nodiscard]] authz::ActorKind actor_kind_from_proto(cms::v1::ActorKind kind);
[[nodiscard]] Result<authz::CapabilityMask> caps_from_proto(
    const google::protobuf::RepeatedField<int>& caps);
[[nodiscard]] Result<std::vector<std::string>> cap_names_from_proto(
    const google::protobuf::RepeatedField<int>& caps);
void fill_caps(authz::CapabilityMask mask, google::protobuf::RepeatedField<int>* target);
void fill_actor(cms::v1::ActorRef* target, std::string_view principal_id,
                authz::ActorKind kind, authz::CapabilityMask caps);

/// @brief Fills SessionContext including actor, timestamps, display_name, preferred_locale.
[[nodiscard]] auto fill_session_context(db::PgTransaction& tx, const SessionContext& source,
                                        cms::v1::SessionContext* target, bool include_csrf,
                                        std::string_view csrf_token) -> Result<void>;

/// @brief Loads display_name and preferred_locale for a principal id.
[[nodiscard]] auto load_display_fields(db::PgTransaction& tx, std::string_view principal_id,
                                       std::string* display_name, std::string* locale)
    -> Result<void>;

}  // namespace cms::auth::grpc_detail
