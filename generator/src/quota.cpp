#include <cms/generate/quota.hpp>

#include <string>

namespace cms::generate {

QuotaLedger::QuotaLedger(QuotaPolicy policy) : policy_(policy) {}

auto QuotaLedger::try_admit(std::string_view organization_id) -> Admission {
  const auto lock = std::scoped_lock{mutex_};
  const auto org = std::string{organization_id};
  const auto active_in_org = active_by_org_.contains(org) ? active_by_org_.at(org) : std::size_t{0};
  if (policy_.max_concurrent_jobs == 0 || policy_.max_concurrent_jobs_per_org == 0) {
    return Admission{.status = AdmissionStatus::concurrency_limit,
                     .reason = "the daemon quota policy requires positive concurrency caps"};
  }
  if (active_total_ >= policy_.max_concurrent_jobs) {
    return Admission{.status = AdmissionStatus::concurrency_limit,
                     .reason = "the daemon holds " + std::to_string(active_total_) +
                               " active job(s), at its cap of " +
                               std::to_string(policy_.max_concurrent_jobs)};
  }
  if (active_in_org >= policy_.max_concurrent_jobs_per_org) {
    return Admission{.status = AdmissionStatus::concurrency_limit,
                     .reason = "organization " + org + " holds " + std::to_string(active_in_org) +
                               " active job(s), at its cap of " +
                               std::to_string(policy_.max_concurrent_jobs_per_org)};
  }
  ++active_total_;
  active_by_org_[org] = active_in_org + 1;
  return Admission{.status = AdmissionStatus::admitted, .reason = {}};
}

void QuotaLedger::release(std::string_view organization_id) {
  const auto lock = std::scoped_lock{mutex_};
  const auto org = std::string{organization_id};
  if (active_total_ > 0) {
    --active_total_;
  }
  if (const auto found = active_by_org_.find(org); found != active_by_org_.end()) {
    if (found->second > 0) {
      --found->second;
    }
    if (found->second == 0) {
      active_by_org_.erase(found);
    }
  }
}

auto QuotaLedger::active_total() const -> std::size_t {
  const auto lock = std::scoped_lock{mutex_};
  return active_total_;
}

auto QuotaLedger::active_for(std::string_view organization_id) const -> std::size_t {
  const auto lock = std::scoped_lock{mutex_};
  const auto found = active_by_org_.find(std::string{organization_id});
  return found == active_by_org_.end() ? 0 : found->second;
}

}  // namespace cms::generate
