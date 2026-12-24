#include "grpc_conv.hpp"

#include <algorithm>

#include <cms/auth/principal_flows.hpp>

namespace cms::auth::grpc_detail {
namespace {

auto valid_cap_value(int value) noexcept -> bool {
  return value >= 1 && static_cast<std::size_t>(value) <= authz::CAPABILITY_COUNT;
}

auto cap_from_value(int value) -> Result<authz::Capability> {
  if (!valid_cap_value(value)) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "unknown capability enum on the wire"));
  }
  return authz::CAPABILITY_TABLE[static_cast<std::size_t>(value - 1)].capability;
}

auto proto_value_for_cap(authz::Capability cap) noexcept -> int {
  return static_cast<int>(cap) + 1;
}

}  // namespace

auto claim_has_capability(const cms::rpc::VerifiedCall& call,
                          std::string_view capability) noexcept -> bool {
  return std::find(call.claims.caps.begin(), call.claims.caps.end(), capability) !=
         call.claims.caps.end();
}

void set_timestamp(google::protobuf::Timestamp* target, std::int64_t epoch_seconds) {
  target->set_seconds(epoch_seconds);
  target->set_nanos(0);
}

auto locale_from_text(std::string_view locale) -> cms::v1::Locale {
  if (locale == "th") {
    return cms::v1::LOCALE_TH;
  }
  if (locale == "en") {
    return cms::v1::LOCALE_EN;
  }
  return cms::v1::LOCALE_UNSPECIFIED;
}

auto status_from_text(std::string_view status) -> cms::v1::PrincipalStatus {
  if (status == "pending") {
    return cms::v1::PRINCIPAL_STATUS_PENDING;
  }
  if (status == "active") {
    return cms::v1::PRINCIPAL_STATUS_ACTIVE;
  }
  if (status == "suspended") {
    return cms::v1::PRINCIPAL_STATUS_SUSPENDED;
  }
  if (status == "closed") {
    return cms::v1::PRINCIPAL_STATUS_CLOSED;
  }
  return cms::v1::PRINCIPAL_STATUS_UNSPECIFIED;
}

auto text_from_status_filter(cms::v1::PrincipalStatus status) -> std::string {
  switch (status) {
    case cms::v1::PRINCIPAL_STATUS_PENDING:
      return "pending";
    case cms::v1::PRINCIPAL_STATUS_ACTIVE:
      return "active";
    case cms::v1::PRINCIPAL_STATUS_SUSPENDED:
      return "suspended";
    case cms::v1::PRINCIPAL_STATUS_CLOSED:
      return "closed";
    default:
      return {};
  }
}

auto role_from_text(std::string_view role) -> cms::v1::AccountRole {
  if (role == "learner") {
    return cms::v1::ACCOUNT_ROLE_LEARNER;
  }
  if (role == "teacher") {
    return cms::v1::ACCOUNT_ROLE_TEACHER;
  }
  if (role == "admin") {
    return cms::v1::ACCOUNT_ROLE_ADMIN;
  }
  return cms::v1::ACCOUNT_ROLE_UNSPECIFIED;
}

auto text_from_role_filter(cms::v1::AccountRole role) -> std::string {
  switch (role) {
    case cms::v1::ACCOUNT_ROLE_LEARNER:
      return "learner";
    case cms::v1::ACCOUNT_ROLE_TEACHER:
      return "teacher";
    case cms::v1::ACCOUNT_ROLE_ADMIN:
      return "admin";
    default:
      return {};
  }
}

auto actor_kind_from_proto(cms::v1::ActorKind kind) -> authz::ActorKind {
  switch (kind) {
    case cms::v1::ACTOR_KIND_LEARNER:
      return authz::ActorKind::learner;
    case cms::v1::ACTOR_KIND_ADMIN:
      return authz::ActorKind::admin;
    case cms::v1::ACTOR_KIND_SERVICE:
      return authz::ActorKind::service;
    case cms::v1::ACTOR_KIND_TEACHER:
      return authz::ActorKind::teacher;
    case cms::v1::ACTOR_KIND_PEER_UNIX:
      return authz::ActorKind::peer_unix;
    default:
      return authz::ActorKind::unspecified;
  }
}

auto caps_from_proto(const google::protobuf::RepeatedField<int>& caps)
    -> Result<authz::CapabilityMask> {
  authz::CapabilityMask mask;
  for (const int value : caps) {
    auto parsed = cap_from_value(value);
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    mask.grant(*parsed);
  }
  return mask;
}

auto cap_names_from_proto(const google::protobuf::RepeatedField<int>& caps)
    -> Result<std::vector<std::string>> {
  std::vector<std::string> out;
  for (const int value : caps) {
    auto parsed = cap_from_value(value);
    if (!parsed) {
      return std::unexpected(parsed.error());
    }
    out.emplace_back(authz::capability_to_string(*parsed));
  }
  return out;
}

void fill_caps(authz::CapabilityMask mask, google::protobuf::RepeatedField<int>* target) {
  for (const auto& entry : authz::CAPABILITY_TABLE) {
    if (mask.has(entry.capability)) {
      target->Add(proto_value_for_cap(entry.capability));
    }
  }
}

void fill_actor(cms::v1::ActorRef* target, std::string_view principal_id, authz::ActorKind kind,
                authz::CapabilityMask caps) {
  target->set_kind(static_cast<cms::v1::ActorKind>(kind));
  target->set_id(std::string(principal_id));
  fill_caps(caps, target->mutable_capabilities());
}

auto load_display_fields(db::PgTransaction& tx, std::string_view principal_id,
                         std::string* display_name, std::string* locale) -> Result<void> {
  auto principal = resolve_principal(tx, principal_id);
  if (!principal) {
    return std::unexpected(principal.error());
  }
  if (display_name != nullptr) {
    *display_name = principal->display_name;
  }
  if (locale != nullptr) {
    *locale = principal->preferred_locale;
  }
  return {};
}

auto fill_session_context(db::PgTransaction& tx, const SessionContext& source,
                          cms::v1::SessionContext* target, bool include_csrf,
                          std::string_view csrf_token) -> Result<void> {
  if (include_csrf) {
    target->set_csrf_token(std::string(csrf_token));
  }
  target->set_session_id(source.session_id);
  target->set_family_id(source.family_id);
  fill_actor(target->mutable_actor(), source.principal_id, source.actor_kind,
             source.effective_caps);
  set_timestamp(target->mutable_expires_at(), source.expires_at_epoch);
  if (source.step_up_expires_at_epoch) {
    set_timestamp(target->mutable_step_up_expires_at(), *source.step_up_expires_at_epoch);
  }
  target->set_rotation_recommended(source.rotation_recommended);
  target->set_theft_detected(source.theft_detected);
  if (!source.principal_id.empty()) {
    std::string display;
    std::string locale;
    if (auto loaded = load_display_fields(tx, source.principal_id, &display, &locale); !loaded) {
      return std::unexpected(loaded.error());
    }
    target->set_display_name(display);
    target->set_preferred_locale(locale_from_text(locale));
  }
  return {};
}

}  // namespace cms::auth::grpc_detail
