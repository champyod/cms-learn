#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

#include <cms/error.hpp>
#include <cms/judge/nsjail_sandbox.hpp>
#include <cms/judge/olympiad.hpp>
#include <cms/judge/polyglot.hpp>
#include <cms/judge/wire_protocol.hpp>

namespace cms::judge::nsjail {

inline constexpr std::string_view SANDBOX_TOOLS_DIR = "/tools";
inline constexpr std::string_view SANDBOX_DATA_DIR = "/data";
inline constexpr std::string_view SANDBOX_CHECKER_BINARY = "/tools/checker";
inline constexpr std::string_view SANDBOX_INTERACTOR_BINARY = "/tools/interactor";
inline constexpr std::string_view SANDBOX_INPUT_FILE = "/data/input";
inline constexpr std::string_view SANDBOX_OUTPUT_FILE = "/data/output";
inline constexpr std::string_view SANDBOX_ANSWER_FILE = "/data/answer";
inline constexpr std::string_view ENV_BINARY = "/usr/bin/env";
inline constexpr std::string_view GRADER_SOURCE_FILE = "/work/grader.cpp";

/// @brief Host-side inputs the judge mounts read-only into each sandbox.
struct JobPlanRequest {
  std::string scratch_dir;
  std::string tools_dir;
  std::string input_file;
  std::string answer_file;
  std::string submitted_output;
};

/// @brief Complete set of sandbox configurations for one JudgeJob.
struct JobPlan {
  wire::LanguageId language{wire::LanguageId::unspecified};
  wire::TaskKind task_kind{wire::TaskKind::unspecified};
  wire::CheckerKind checker_kind{wire::CheckerKind::unspecified};
  std::string sandbox_profile_version;
  ExecutionPlan execution;
  std::string source_filename;
  std::string source_path;
  std::string binary_path;
  std::optional<SandboxSpec> compile;
  std::optional<SandboxSpec> run;
  std::optional<SandboxSpec> checker;
  std::optional<SandboxSpec> interactor;
};

/// @brief Validates that every Kafel file referenced by the manifest loads.
/// @param manifest Parsed manifest.
/// @param deploy_dir Directory holding `languages.json` and `kafel/`.
/// @return Success or the first missing or malformed policy.
[[nodiscard]] auto validate_manifest_bundle(const PolyglotManifest& manifest,
                                            const std::filesystem::path& deploy_dir)
    -> Result<void>;

/// @brief Builds compile, run, checker, and interactor sandbox specs for a job.
/// @param job Decoded JudgeJob with limits and language.
/// @param manifest Validated polyglot manifest.
/// @param deploy_dir Directory holding `kafel/`.
/// @param request Host paths mounted into the sandboxes.
/// @return Complete plan or `invalid_argument`/`not_found`.
[[nodiscard]] auto plan_job(const wire::JudgeJob& job, const PolyglotManifest& manifest,
                            const std::filesystem::path& deploy_dir,
                            const JobPlanRequest& request) -> Result<JobPlan>;

}  // namespace cms::judge::nsjail
