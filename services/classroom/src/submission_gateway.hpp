#pragma once

#include <chrono>
#include <cstddef>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <grpcpp/grpcpp.h>

#include <cms/classroom/similarity_engine.hpp>
#include <cms/error.hpp>
#include <cms/rpc/assertion.hpp>

namespace cms::classroom {

inline constexpr std::chrono::milliseconds DEFAULT_SUBMISSION_RPC_DEADLINE{5000};

/// @brief Hard caps applied while fetching similarity cohort sources.
struct SubmissionFetchLimits {
  std::size_t max_sources{MAX_RUN_COHORT_SOURCES};
  std::size_t max_source_bytes{MAX_SOURCE_BYTES};
  std::size_t max_total_bytes{MAX_RUN_COHORT_SOURCE_BYTES};
};

/// @brief Outcome of fetching one assignment's cohort sources.
struct CohortFetchOutcome {
  std::vector<SubmissionSource> sources;
  std::size_t total_bytes{0};
  bool limit_exceeded{false};
  std::string limit_message;
  bool deadline_exceeded{false};
  std::string deadline_message;
};

/// @brief Fetches cohort submission sources from the submission service for similarity runs.
class SubmissionGateway {
 public:
  virtual ~SubmissionGateway() = default;

  /// @brief Lists assignment submissions and reads each matching source snapshot.
  /// @param classroom_id Classroom UUID text.
  /// @param assignment_id Assignment UUID text.
  /// @param languages Accepted source-language families; empty accepts every language.
  /// @param run_deadline Absolute steady-clock instant after which fetching aborts with a
  ///        `deadline_exceeded` outcome naming the deadline.
  /// @return Sources within the hard caps, a `limit_exceeded` outcome naming the cap, or the
  ///         first transport/contract error. A per-RPC deadline overrun is `unavailable`; a wait
  ///         capped by `run_deadline` returns a `deadline_exceeded` outcome instead.
  [[nodiscard]] virtual auto fetch_assignment_sources(
      std::string_view classroom_id, std::string_view assignment_id,
      std::span<const SourceLanguage> languages,
      std::chrono::steady_clock::time_point run_deadline =
          std::chrono::steady_clock::time_point::max()) -> Result<CohortFetchOutcome> = 0;
};

/// @brief gRPC implementation over an mTLS SubmissionService channel with minted assertions.
class GrpcSubmissionGateway final : public SubmissionGateway {
 public:
  /// @param channel mTLS channel to the submission service.
  /// @param provider Outgoing assertion provider.
  /// @param options Base call options carrying target service and subject.
  /// @param rpc_deadline Per-RPC deadline applied to every ListSubmissions/GetSubmission call.
  /// @param limits Hard source-count and total-byte caps enforced before retaining sources.
  GrpcSubmissionGateway(std::shared_ptr<grpc::Channel> channel,
                        std::shared_ptr<rpc::AssertionProvider> provider,
                        rpc::OutgoingCallOptions options,
                        std::chrono::milliseconds rpc_deadline = DEFAULT_SUBMISSION_RPC_DEADLINE,
                        SubmissionFetchLimits limits = {});

  [[nodiscard]] auto fetch_assignment_sources(
      std::string_view classroom_id, std::string_view assignment_id,
      std::span<const SourceLanguage> languages,
      std::chrono::steady_clock::time_point run_deadline =
          std::chrono::steady_clock::time_point::max()) -> Result<CohortFetchOutcome> override;

 private:
  std::shared_ptr<grpc::Channel> channel_;
  std::shared_ptr<rpc::AssertionProvider> provider_;
  rpc::OutgoingCallOptions options_;
  std::chrono::milliseconds rpc_deadline_;
  SubmissionFetchLimits limits_;
};

}  // namespace cms::classroom
