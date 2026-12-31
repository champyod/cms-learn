#pragma once

#include <string_view>

#include <cms/authz/policy.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/error.hpp>

namespace cms::auth {

/// @brief Enforces the per-caller MintServiceAssertion scope table on one mint request.
///
/// Every public mint path (gRPC, mint_assertion_for_caller, mint_service_assertion_from_db)
/// runs through this check: caller SAN -> allowed target services, allowed actor kinds, and
/// capability ceiling; gateway human subjects are additionally bounded by the stored principal's
/// live capabilities. Out-of-table requests fail permission_denied naming caller and target.
[[nodiscard]] auto authorize_assertion_mint(db::PgTransaction& tx, std::string_view caller_san,
                                            std::string_view target_service,
                                            std::string_view subject_id,
                                            authz::ActorKind actor_kind,
                                            authz::CapabilityMask caps) -> Result<void>;

}  // namespace cms::auth
