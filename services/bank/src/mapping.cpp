#include "mapping.hpp"

#include <string>

#include <cms/bank/task_manifest.hpp>

#include "grpc_util.hpp"

namespace cms::bank {
namespace {

auto to_task_kind(std::string_view kind) -> cms::v1::TaskKind {
  if (kind == "interactive") {
    return cms::v1::TASK_KIND_INTERACTIVE;
  }
  if (kind == "grader_linked") {
    return cms::v1::TASK_KIND_GRADER_LINKED;
  }
  if (kind == "output_only") {
    return cms::v1::TASK_KIND_OUTPUT_ONLY;
  }
  return cms::v1::TASK_KIND_BATCH;
}

auto to_checker_kind(std::string_view kind) -> cms::v1::CheckerKind {
  if (kind == "standard") {
    return cms::v1::CHECKER_KIND_STANDARD;
  }
  if (kind == "testlib") {
    return cms::v1::CHECKER_KIND_TESTLIB;
  }
  if (kind == "interactive") {
    return cms::v1::CHECKER_KIND_INTERACTIVE;
  }
  return cms::v1::CHECKER_KIND_TOKEN;
}

auto to_ownership_mode(std::string_view mode) -> cms::v1::TaskOwnershipMode {
  return mode == "platform_managed" ? cms::v1::TASK_OWNERSHIP_MODE_PLATFORM_MANAGED
                                    : cms::v1::TASK_OWNERSHIP_MODE_GIT_MANAGED;
}

auto to_status(std::string_view status) -> cms::v1::TaskStatus {
  if (status == "certified") {
    return cms::v1::TASK_STATUS_CERTIFIED;
  }
  if (status == "published") {
    return cms::v1::TASK_STATUS_PUBLISHED;
  }
  if (status == "rejected") {
    return cms::v1::TASK_STATUS_REJECTED;
  }
  return cms::v1::TASK_STATUS_DRAFT;
}

auto to_certification(std::string_view outcome) -> cms::v1::CertificationOutcome {
  if (outcome == "verified") {
    return cms::v1::CERTIFICATION_OUTCOME_VERIFIED;
  }
  if (outcome == "failed") {
    return cms::v1::CERTIFICATION_OUTCOME_FAILED;
  }
  return cms::v1::CERTIFICATION_OUTCOME_PENDING;
}

auto resolve_statement_html(const TaskRevision& source, cms::v1::Locale locale,
                            std::string_view locale_tag) -> const std::string& {
  const std::string_view requested =
      !locale_tag.empty() ? locale_tag : (locale == cms::v1::LOCALE_TH ? "th" : "en");
  for (const auto& tr : source.translations) {
    if (tr.locale_tag == requested) {
      return tr.statement_html;
    }
  }
  if (const auto dash = requested.find('-'); dash != std::string_view::npos) {
    const std::string_view base = requested.substr(0, dash);
    for (const auto& tr : source.translations) {
      if (tr.locale_tag == base) {
        return tr.statement_html;
      }
    }
  }
  if (locale == cms::v1::LOCALE_TH) {
    return source.statement_th_html;
  }
  if (locale == cms::v1::LOCALE_EN) {
    return source.statement_en_html;
  }
  if (requested == "th" || requested.starts_with("th-")) {
    return source.statement_th_html;
  }
  return source.statement_en_html;
}

}  // namespace

void fill_task_summary(const TaskSummary& source, cms::v1::TaskSummary* target) {
  target->mutable_ref()->set_task_id(source.task_id);
  target->mutable_ref()->set_task_version(source.task_version);
  target->set_title_en(source.title_en);
  target->set_title_th(source.title_th);
  target->set_difficulty(source.difficulty);
  for (const auto& topic : source.topic_ids) {
    target->add_topic_ids(topic);
  }
  target->set_task_kind(to_task_kind(source.task_kind));
  target->set_ownership_mode(to_ownership_mode(source.ownership_mode));
  target->set_status(to_status(source.status));
  target->set_certification(to_certification(source.certification_outcome));
  target->set_points(source.points);
  target->set_slug(source.task_id);
  target->set_rating(static_cast<double>(source.difficulty));
  target->set_is_solved(source.is_solved);
  target->set_difficulty_label(std::string{task_difficulty_label(source.difficulty)});
  auto* titles = target->mutable_titles();
  for (const auto& [tag, title] : source.titles) {
    if (!tag.empty() && !title.empty()) {
      (*titles)[tag] = title;
    }
  }
  if (!source.title_en.empty() && titles->find("en") == titles->end()) {
    (*titles)["en"] = source.title_en;
  }
  if (!source.title_th.empty() && titles->find("th") == titles->end()) {
    (*titles)["th"] = source.title_th;
  }
}

void fill_task_detail(const TaskRevision& source, cms::v1::Locale locale,
                      std::string_view locale_tag, cms::v1::TaskDetail* target) {
  TaskSummary summary;
  summary.task_id = source.task_id;
  summary.task_version = source.task_version;
  summary.title_en = source.title_en;
  summary.title_th = source.title_th;
  summary.difficulty = source.difficulty;
  summary.topic_ids = source.topic_ids;
  summary.task_kind = source.task_kind;
  summary.ownership_mode = source.ownership_mode;
  summary.status = source.status;
  summary.certification_outcome = source.certification_outcome;
  summary.points = source.points;
  for (const auto& tr : source.translations) {
    summary.titles[tr.locale_tag] = tr.title;
  }
  fill_task_summary(summary, target->mutable_summary());

  target->set_time_limit_ms(source.time_limit_ms);
  target->set_memory_used_limit_mb(source.memory_used_limit_mb);
  target->set_memory_reserved_limit_mb(source.memory_reserved_limit_mb);
  target->set_memory_limit_kb(source.memory_used_limit_mb * 1024);
  target->set_checker_kind(to_checker_kind(source.checker_kind));
  for (const auto& language : source.allowed_languages) {
    const auto id = grpc_util::to_language_id(language);
    if (id != cms::v1::LANGUAGE_ID_UNSPECIFIED) {
      target->add_allowed_languages(id);
    }
  }
  if (auto subtasks = parse_subtasks_json(source.subtasks_json); subtasks.has_value()) {
    for (const auto& item : *subtasks) {
      auto* spec = target->add_subtasks();
      spec->set_position(item.position);
      spec->set_points(item.points);
      spec->set_test_count(item.test_count);
      for (const auto position : item.depends_on_positions) {
        spec->add_depends_on_positions(position);
      }
    }
  }
  target->set_statement_html(resolve_statement_html(source, locale, locale_tag));
  auto* archive = target->mutable_archive_ref();
  archive->set_bucket(source.archive_bucket);
  archive->set_key(source.archive_key);
  archive->set_sha256_hex(source.archive_sha256);
  archive->set_size_bytes(source.archive_size_bytes);
  target->set_content_hash_sha256(source.content_hash_sha256);
  if (auto examples = parse_examples_json(source.examples_json); examples.has_value()) {
    for (const auto& example : *examples) {
      auto* item = target->add_examples();
      item->set_input(example.input);
      item->set_output(example.output);
    }
  }
  target->set_starter_source(source.starter_source);
  target->set_rating(static_cast<double>(source.difficulty));
  target->set_difficulty_label(std::string{task_difficulty_label(source.difficulty)});
  target->set_slug(source.task_id);
  for (const auto& token : language_tokens(source.allowed_languages)) {
    target->add_language_tokens(token);
  }
}

void fill_glicko_rating(const GlickoRating& source, cms::v1::GlickoRating* target) {
  target->set_rating(source.rating);
  target->set_rating_deviation(source.rating_deviation);
  target->set_volatility(source.volatility);
  target->set_sample_count(source.sample_count);
  if (!source.updated_at.empty()) {
    if (auto timestamp = grpc_util::timestamp_from_pg_text(source.updated_at);
        timestamp.has_value()) {
      *target->mutable_updated_at() = *timestamp;
    }
  }
}

}  // namespace cms::bank
