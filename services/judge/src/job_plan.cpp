#include <cms/judge/job_plan.hpp>

#include <array>
#include <cstdint>
#include <filesystem>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <cms/judge/kafel.hpp>

namespace cms::judge::nsjail {
namespace {

auto validate_job(const wire::JudgeJob& job) -> Result<void> {
  if (auto valid = wire::validate_job_id(job.job_id); !valid.has_value()) {
    return valid;
  }
  if (job.job_kind == wire::JudgeJobKind::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge job kind is unspecified"));
  }
  if (job.language == wire::LanguageId::unspecified) {
    return std::unexpected(Error::make(ErrorCode::invalid_argument, "judge job language is unspecified"));
  }
  if (job.time_limit_ms <= 0 || job.memory_used_limit_mb <= 0 ||
      job.memory_reserved_limit_mb < job.memory_used_limit_mb ||
      job.compile_time_limit_ms <= 0 || job.compile_memory_limit_mb <= 0 ||
      job.output_limit_bytes <= 0 || job.max_binary_bytes <= 0) {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "judge job limits must be positive and coherent"));
  }
  return {};
}

auto job_inputs(const wire::JudgeJob& job, const PolyglotManifest& manifest) -> JobSandboxInputs {
  return JobSandboxInputs{
      .time_limit_ms = job.time_limit_ms,
      .memory_used_limit_mb = job.memory_used_limit_mb,
      .memory_reserved_limit_mb = job.memory_reserved_limit_mb,
      .compile_time_limit_ms = job.compile_time_limit_ms,
      .compile_memory_limit_mb = job.compile_memory_limit_mb,
      .output_limit_bytes = job.output_limit_bytes,
      .max_binary_bytes = job.max_binary_bytes,
      .rlimit_nproc = manifest.limits.rlimit_nproc,
      .rlimit_nofile = manifest.limits.rlimit_nofile,
  };
}

auto base_spec(SandboxRole role, wire::JudgeJob const& job, const PolyglotManifest& manifest,
               const JobPlanRequest& request) -> SandboxSpec {
  return SandboxSpec{
      .role = role,
      .job_id = job.job_id,
      .sandbox_profile_version = manifest.sandbox_profile_version,
      .rootfs_source = manifest.limits.rootfs_source,
      .rootfs_target = manifest.limits.rootfs_target,
      .workdir = manifest.limits.workdir,
      .scratch_dir = request.scratch_dir,
      .executable = {},
      .arguments = {},
      .extra_mounts = {},
      .limits = {},
      .time_limit_ms = 0,
      .memory_limit_bytes = 0,
      .output_limit_bytes = 0,
      .max_binary_bytes = 0,
      .kafel_policy = {},
      .network_isolated = manifest.limits.clone_newnet,
      .max_cpus = 1,
      .inside_uid = DEFAULT_SANDBOX_INSIDE_UID,
      .inside_gid = DEFAULT_SANDBOX_INSIDE_GID,
      .outside_uid = DEFAULT_SANDBOX_OUTSIDE_UID,
      .outside_gid = DEFAULT_SANDBOX_OUTSIDE_GID,
      .use_cgroupv2 = true,
      .cgroupv2_mount = {},
      .cgroup_mem_parent = {},
  };
}

auto read_kafel_text(const std::filesystem::path& deploy_dir, std::string_view filename)
    -> Result<std::string> {
  auto policy = load_kafel_policy(deploy_dir / "kafel", filename);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  return policy->text;
}

auto checker_mounts(const JobPlanRequest& request) -> std::vector<MountSpec> {
  return {
      MountSpec{.source = request.input_file, .target = std::string{SANDBOX_INPUT_FILE}, .read_only = true},
      MountSpec{.source = request.answer_file, .target = std::string{SANDBOX_ANSWER_FILE}, .read_only = true},
      MountSpec{.source = request.submitted_output,
                .target = std::string{SANDBOX_OUTPUT_FILE}, .read_only = true},
  };
}

auto interactor_mounts(const JobPlanRequest& request) -> std::vector<MountSpec> {
  return {
      MountSpec{.source = request.input_file, .target = std::string{SANDBOX_INPUT_FILE}, .read_only = true},
      MountSpec{.source = request.answer_file, .target = std::string{SANDBOX_ANSWER_FILE}, .read_only = true},
  };
}

auto run_mounts(const JobPlanRequest& request, const ExecutionPlan& execution)
    -> std::vector<MountSpec> {
  if (execution.needs_interactor) {
    return {};
  }
  return {MountSpec{.source = request.input_file,
                    .target = std::string{SANDBOX_INPUT_FILE},
                    .read_only = true}};
}

auto child_scratch_dir(const JobPlanRequest& request, std::string_view child) -> std::string {
  return request.scratch_dir + "/" + std::string{child};
}

auto build_compile_spec(const wire::JudgeJob& job, const PolyglotManifest& manifest,
                        const PolyglotProfile& profile, const ExecutionPlan& execution,
                        const JobPlanRequest& request, const std::filesystem::path& deploy_dir,
                        const std::string& source_path, const std::string& binary_path)
    -> Result<SandboxSpec> {
  auto policy = read_kafel_text(deploy_dir, profile.kafel_compile);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto argv = expand_argv(profile.compile_argv,
                          {{"source", source_path}, {"output", binary_path},
                           {"workdir", manifest.limits.workdir}, {"binary", binary_path}});
  if (!argv.has_value()) {
    return std::unexpected(argv.error());
  }
  if (execution.links_grader) {
    argv->push_back("-I/work");
    argv->push_back(std::string{GRADER_SOURCE_FILE});
  }
  auto spec = base_spec(SandboxRole::compile, job, manifest, request);
  spec.scratch_dir = child_scratch_dir(request, "student");
  spec.executable = std::string{ENV_BINARY};
  spec.arguments = std::move(*argv);
  spec.limits = build_resource_limits(SandboxRole::compile, job_inputs(job, manifest));
  spec.time_limit_ms = job.compile_time_limit_ms;
  spec.memory_limit_bytes = static_cast<std::int64_t>(job.compile_memory_limit_mb) * BYTES_PER_MIB;
  spec.output_limit_bytes = job.output_limit_bytes;
  spec.max_binary_bytes = job.max_binary_bytes;
  spec.kafel_policy = std::move(*policy);
  return spec;
}

auto build_run_spec(const wire::JudgeJob& job, const PolyglotManifest& manifest,
                    const PolyglotProfile& profile, const ExecutionPlan& execution,
                    const JobPlanRequest& request, const std::filesystem::path& deploy_dir,
                    const std::string& source_path, const std::string& binary_path)
    -> Result<SandboxSpec> {
  auto policy = read_kafel_text(deploy_dir, profile.kafel_run);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto argv = expand_argv(profile.run_argv,
                          {{"source", source_path}, {"binary", binary_path},
                           {"workdir", manifest.limits.workdir}, {"output", binary_path}});
  if (!argv.has_value()) {
    return std::unexpected(argv.error());
  }
  auto spec = base_spec(SandboxRole::run, job, manifest, request);
  spec.scratch_dir = child_scratch_dir(request, "student");
  if (profile.kind == "native") {
    if (argv->empty()) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument, "run argv is empty"));
    }
    spec.executable = argv->front();
    spec.arguments.assign(argv->begin() + 1, argv->end());
  } else {
    spec.executable = std::string{ENV_BINARY};
    spec.arguments = std::move(*argv);
  }
  spec.extra_mounts = run_mounts(request, execution);
  spec.limits = build_resource_limits(SandboxRole::run, job_inputs(job, manifest));
  spec.time_limit_ms = job.time_limit_ms;
  spec.memory_limit_bytes = static_cast<std::int64_t>(job.memory_reserved_limit_mb) * BYTES_PER_MIB;
  spec.output_limit_bytes = job.output_limit_bytes;
  spec.max_binary_bytes = job.max_binary_bytes;
  spec.kafel_policy = std::move(*policy);
  return spec;
}

auto build_checker_spec(const wire::JudgeJob& job, const PolyglotManifest& manifest,
                        const JobPlanRequest& request, const std::filesystem::path& deploy_dir)
    -> Result<SandboxSpec> {
  auto policy = read_kafel_text(deploy_dir, manifest.checker.kafel);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto argv = expand_argv(manifest.checker.argv,
                          {{"checker", std::string{SANDBOX_CHECKER_BINARY}},
                           {"input", std::string{SANDBOX_INPUT_FILE}},
                           {"answer", std::string{SANDBOX_ANSWER_FILE}},
                           {"output", std::string{SANDBOX_OUTPUT_FILE}}});
  if (!argv.has_value()) {
    return std::unexpected(argv.error());
  }
  auto spec = base_spec(SandboxRole::checker, job, manifest, request);
  spec.scratch_dir = child_scratch_dir(request, "checker");
  spec.executable = std::string{SANDBOX_CHECKER_BINARY};
  spec.arguments.assign(argv->begin() + 1, argv->end());
  spec.extra_mounts = checker_mounts(request);
  spec.extra_mounts.push_back(MountSpec{.source = request.tools_dir + "/checker",
                                        .target = std::string{SANDBOX_CHECKER_BINARY},
                                        .read_only = true});
  spec.limits = build_resource_limits(SandboxRole::checker, job_inputs(job, manifest));
  spec.time_limit_ms = job.time_limit_ms;
  spec.memory_limit_bytes = static_cast<std::int64_t>(job.memory_reserved_limit_mb) * BYTES_PER_MIB;
  spec.output_limit_bytes = job.output_limit_bytes;
  spec.max_binary_bytes = job.max_binary_bytes;
  spec.kafel_policy = std::move(*policy);
  return spec;
}

auto build_interactor_spec(const wire::JudgeJob& job, const PolyglotManifest& manifest,
                           const JobPlanRequest& request, const std::filesystem::path& deploy_dir)
    -> Result<SandboxSpec> {
  auto policy = read_kafel_text(deploy_dir, manifest.interactor.kafel);
  if (!policy.has_value()) {
    return std::unexpected(policy.error());
  }
  auto argv = expand_argv(manifest.interactor.argv,
                          {{"interactor", std::string{SANDBOX_INTERACTOR_BINARY}},
                           {"input", std::string{SANDBOX_INPUT_FILE}},
                           {"answer", std::string{SANDBOX_ANSWER_FILE}}});
  if (!argv.has_value()) {
    return std::unexpected(argv.error());
  }
  auto spec = base_spec(SandboxRole::interactor, job, manifest, request);
  spec.scratch_dir = child_scratch_dir(request, "interactor");
  spec.executable = std::string{SANDBOX_INTERACTOR_BINARY};
  spec.arguments.assign(argv->begin() + 1, argv->end());
  spec.extra_mounts = interactor_mounts(request);
  spec.extra_mounts.push_back(MountSpec{.source = request.tools_dir + "/interactor",
                                        .target = std::string{SANDBOX_INTERACTOR_BINARY},
                                        .read_only = true});
  spec.limits = build_resource_limits(SandboxRole::interactor, job_inputs(job, manifest));
  spec.time_limit_ms = job.time_limit_ms;
  spec.memory_limit_bytes = static_cast<std::int64_t>(job.memory_reserved_limit_mb) * BYTES_PER_MIB;
  spec.output_limit_bytes = job.output_limit_bytes;
  spec.max_binary_bytes = job.max_binary_bytes;
  spec.kafel_policy = std::move(*policy);
  return spec;
}

}  // namespace

auto validate_manifest_bundle(const PolyglotManifest& manifest,
                              const std::filesystem::path& deploy_dir) -> Result<void> {
  for (const auto& profile : manifest.languages) {
    for (const auto& file : {profile.kafel_compile, profile.kafel_run}) {
      auto policy = load_kafel_policy(deploy_dir / "kafel", file);
      if (!policy.has_value()) {
        return std::unexpected(policy.error());
      }
      if (!kafel_forbids_network(policy->text)) {
        return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                           "policy " + file + " allows a network syscall"));
      }
    }
  }
  for (const auto& file : {manifest.checker.kafel, manifest.interactor.kafel}) {
    auto policy = load_kafel_policy(deploy_dir / "kafel", file);
    if (!policy.has_value()) {
      return std::unexpected(policy.error());
    }
    if (!kafel_forbids_network(policy->text)) {
      return std::unexpected(Error::make(ErrorCode::invalid_argument,
                                         "policy " + file + " allows a network syscall"));
    }
  }
  return {};
}

auto plan_job(const wire::JudgeJob& job, const PolyglotManifest& manifest,
              const std::filesystem::path& deploy_dir, const JobPlanRequest& request)
    -> Result<JobPlan> {
  if (auto valid = validate_job(job); !valid.has_value()) {
    return std::unexpected(valid.error());
  }
  auto profile = find_profile(manifest, job.language);
  if (!profile.has_value()) {
    return std::unexpected(profile.error());
  }
  auto execution = plan_task_execution(job.task_kind, job.checker_kind);
  if (!execution.has_value()) {
    return std::unexpected(execution.error());
  }
  if (request.scratch_dir.empty() || request.scratch_dir.front() != '/') {
    return std::unexpected(
        Error::make(ErrorCode::invalid_argument, "scratch_dir must be an absolute host path"));
  }
  for (const auto* path : {&request.tools_dir, &request.input_file, &request.answer_file}) {
    if (path->empty() || path->front() != '/') {
      return std::unexpected(
          Error::make(ErrorCode::invalid_argument, "job plan host paths must be absolute"));
    }
  }
  const auto workdir = manifest.limits.workdir;
  const auto source_path = workdir + "/" + (*profile)->source_filename;
  const auto binary_path = (*profile)->binary_name.empty() ? workdir + "/solution"
                                                           : workdir + "/" + (*profile)->binary_name;
  auto plan = JobPlan{
      .language = job.language,
      .task_kind = job.task_kind,
      .checker_kind = job.checker_kind,
      .sandbox_profile_version = manifest.sandbox_profile_version,
      .execution = *execution,
      .source_filename = (*profile)->source_filename,
      .source_path = source_path,
      .binary_path = binary_path,
      .compile = std::nullopt,
      .run = std::nullopt,
      .checker = std::nullopt,
      .interactor = std::nullopt,
  };
  if (plan.execution.needs_student_compile) {
    auto compile = build_compile_spec(job, manifest, **profile, plan.execution, request,
                                      deploy_dir, source_path, binary_path);
    if (!compile.has_value()) {
      return std::unexpected(compile.error());
    }
    plan.compile = std::move(*compile);
  }
  if (plan.execution.needs_student_run) {
    auto run = build_run_spec(job, manifest, **profile, plan.execution, request, deploy_dir,
                              source_path, binary_path);
    if (!run.has_value()) {
      return std::unexpected(run.error());
    }
    plan.run = std::move(*run);
  }
  if (plan.execution.needs_checker) {
    auto checker = build_checker_spec(job, manifest, request, deploy_dir);
    if (!checker.has_value()) {
      return std::unexpected(checker.error());
    }
    plan.checker = std::move(*checker);
  }
  if (plan.execution.needs_interactor) {
    auto interactor = build_interactor_spec(job, manifest, request, deploy_dir);
    if (!interactor.has_value()) {
      return std::unexpected(interactor.error());
    }
    plan.interactor = std::move(*interactor);
  }
  return plan;
}

}  // namespace cms::judge::nsjail
