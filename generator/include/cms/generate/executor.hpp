#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <cms/error.hpp>
#include <cms/generate/config.hpp>
#include <cms/generate/specification.hpp>

namespace cms::store {
class ObjectStore;
}

namespace cms::generate {

/// @brief Untrusted program execution seam used by the existing seven pipeline stages.
class ProgramBackend {
 public:
  virtual ~ProgramBackend() = default;
  [[nodiscard]] virtual auto run_program(std::string_view source, std::string_view input,
                                         std::int64_t time_limit_ms) -> Result<std::string> = 0;
  [[nodiscard]] virtual auto run_program_over(std::string_view source,
                                              const std::vector<std::string>& inputs,
                                              std::int64_t time_limit_ms)
      -> Result<std::vector<ProgramRun>> = 0;
  [[nodiscard]] virtual auto measure_program(std::string_view source, std::string_view input,
                                             std::int64_t time_limit_ms)
      -> Result<ProgramMeasurement> = 0;
  [[nodiscard]] virtual auto check_oracle(std::string_view source, std::string_view smallest_input,
                                          std::int64_t time_limit_ms) -> Result<OracleCheck> = 0;
  [[nodiscard]] virtual auto check_answer(std::string_view checker, std::string_view expected,
                                          std::string_view answer, std::int64_t time_limit_ms)
      -> Result<std::string> = 0;
  [[nodiscard]] virtual auto check_proof(std::string_view source) -> Result<void> = 0;
};

/// @brief Installs the process-wide backend; null restores local sandbox execution.
void install_program_backend(std::shared_ptr<ProgramBackend> backend);

/// @return The installed backend, or null for local execution.
[[nodiscard]] auto active_program_backend() -> std::shared_ptr<ProgramBackend>;

/// @brief Builds the CMS_JUDGE_JOBS-backed backend used by CMS_GENERATOR_EXECUTION_MODE=delegate.
[[nodiscard]] auto make_judge_program_backend(const ModelConfig& config,
                                              cms::store::ObjectStore& store)
    -> std::shared_ptr<ProgramBackend>;

}  // namespace cms::generate
