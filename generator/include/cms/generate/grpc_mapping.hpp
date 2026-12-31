#pragma once

#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/generate/bank.hpp>
#include <cms/generate/control_client.hpp>
#include <cms/v1/bank.pb.h>
#include <cms/v1/control.pb.h>

namespace cms::generate {

/// @brief What the BankService contract carries that TaskFacts has no field for, and vice versa.
inline constexpr std::string_view BANK_CERTIFICATION_DETAILS_GAP =
    "BankService.GetTask returns only the certification outcome; no BankService RPC returns a stored "
    "certification's commit_id, checks_json or evidence_json";

/// @brief What ControlService.GetActiveSnapshot carries that ModelRecord has no field for.
inline constexpr std::string_view CONTROL_MODEL_RECORD_GAP =
    "ControlService.GetActiveSnapshot returns settings rows only; the effective model record is not a field "
    "of the ControlService contract";

/// @brief Maps a GetTask TaskDetail onto TaskFacts using only the fields the proto declares.
[[nodiscard]] auto task_facts_from_detail(const cms::v1::TaskDetail& detail) -> Result<TaskFacts>;

/// @brief Maps a GetActiveSnapshot response onto the generator's ActiveSnapshot view.
[[nodiscard]] auto active_snapshot_from_proto(const cms::v1::GetActiveSnapshotResponse& response)
    -> ActiveSnapshot;

/// @brief Maps the generator's certification outcome word to its BankService enum.
[[nodiscard]] auto certification_outcome_to_proto(std::string_view outcome)
    -> Result<cms::v1::CertificationOutcome>;

/// @brief Maps a BankService CertificationOutcome enum back to the generator's outcome word.
[[nodiscard]] auto certification_outcome_name(cms::v1::CertificationOutcome outcome) -> std::string_view;

/// @brief Capabilities the generator requests when minting its BankService assertion (ADR 0086).
[[nodiscard]] auto bank_caller_caps() -> std::vector<std::string>;

}  // namespace cms::generate
