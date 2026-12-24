#include <cms/generate/job_request.hpp>

#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <string>
#include <string_view>

#include <sqlpp23/sqlpp23.h>

#include <cms/db/connection.hpp>
#include <cms/db/tables.hpp>
#include <cms/generate/claim.hpp>

#include "live_database.hpp"

namespace {

auto repeat_bytes(std::string_view piece, std::size_t count) -> std::string {
  auto text = std::string{};
  text.reserve(piece.size() * count);
  for (std::size_t index = 0; index < count; ++index) {
    text += piece;
  }
  return text;
}

}  // namespace

TEST_CASE("a generation request is capped at 2000 brief and 16000 description characters", "[generate]") {
  const auto brief_at_cap = repeat_bytes("a", cms::generate::MAX_BRIEF_CHARS);
  const auto description_at_cap = repeat_bytes("b", cms::generate::MAX_DESCRIPTION_CHARS);
  REQUIRE(cms::generate::validate_job_request(brief_at_cap, description_at_cap).has_value());

  const auto brief_over = repeat_bytes("a", cms::generate::MAX_BRIEF_CHARS + 1);
  const auto brief_refused = cms::generate::validate_job_request(brief_over, description_at_cap);
  REQUIRE(!brief_refused.has_value());
  CHECK(brief_refused.error().message.find("brief") != std::string::npos);
  CHECK(brief_refused.error().message.find("2000") != std::string::npos);

  const auto description_over = repeat_bytes("b", cms::generate::MAX_DESCRIPTION_CHARS + 1);
  const auto description_refused = cms::generate::validate_job_request(brief_at_cap, description_over);
  REQUIRE(!description_refused.has_value());
  CHECK(description_refused.error().message.find("description") != std::string::npos);
  CHECK(description_refused.error().message.find("16000") != std::string::npos);

  const auto untrimmed = cms::generate::validate_job_request(" leading", "trailing ");
  REQUIRE(!untrimmed.has_value());
  CHECK(untrimmed.error().message.find("brief") != std::string::npos);
  CHECK(untrimmed.error().message.find("description") != std::string::npos);

  // The cap counts characters, not bytes: 2000 three-byte characters are still 2000 characters.
  const auto unicode_at_cap = repeat_bytes("\xe0\xb8\x81", cms::generate::MAX_BRIEF_CHARS);
  CHECK(cms::generate::validate_job_request(unicode_at_cap, "").has_value());
  const auto unicode_over = repeat_bytes("\xe0\xb8\x81", cms::generate::MAX_BRIEF_CHARS + 1);
  CHECK(!cms::generate::validate_job_request(unicode_over, "").has_value());
}

TEST_CASE("enqueue writes a queued job with its capped request text", "[generate][live]") {
  if (!cms::generate::test::has_live_database()) {
    SKIP("CMSLEAN_TEST_DSN is not set");
  }
  auto database = cms::generate::test::live_database();
  database.execute_text("DELETE FROM generation_jobs", {});
  const auto request = cms::generate::GenerationJobRequest{.task_id = "job-request-probe",
                                                           .task_version = 1,
                                                           .brief = "a sequence and its range sums",
                                                           .description = "range sums probe"};
  const auto job = cms::generate::enqueue_job(database, request);
  REQUIRE(job.has_value());

  auto state = std::string{};
  auto brief = std::string{};
  auto description = std::string{};
  for (const auto& row : database(sqlpp::select(cms::db::generationJobs.state, cms::db::generationJobs.brief,
                                                cms::db::generationJobs.description)
                                      .from(cms::db::generationJobs)
                                      .where(cms::db::generationJobs.id == *job))) {
    state = std::string{row.state};
    brief = std::string{row.brief};
    description = std::string{row.description};
  }
  CHECK(state == "queued");
  CHECK(brief == request.brief);
  CHECK(description == request.description);

  const auto over = cms::generate::GenerationJobRequest{.task_id = "job-request-over",
                                                        .task_version = 1,
                                                        .brief = repeat_bytes("x", 2001),
                                                        .description = ""};
  const auto refused = cms::generate::enqueue_job(database, over);
  REQUIRE(!refused.has_value());
  auto count = std::int64_t{0};
  for (const auto& row : database(sqlpp::select(cms::db::generationJobs.id)
                                      .from(cms::db::generationJobs)
                                      .where(cms::db::generationJobs.taskId == std::string{"job-request-over"}))) {
    (void)row;
    ++count;
  }
  CHECK(count == 0);
}
