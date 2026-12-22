#include <cms/db/outbox_store.hpp>
#include <cms/db/pg_pool.hpp>
#include <cms/db/services/auth_tables.hpp>
#include <cms/db/services/bank_tables.hpp>
#include <cms/db/services/classroom_tables.hpp>
#include <cms/db/services/control_tables.hpp>
#include <cms/db/services/generator_tables.hpp>
#include <cms/db/services/submission_tables.hpp>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdlib>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace {

int g_passed = 0;
int g_failed = 0;

void record(bool condition, std::string_view label, std::string_view detail = {}) {
  if (condition) {
    ++g_passed;
    std::cout << "  [ok] " << label << '\n';
  } else {
    ++g_failed;
    std::cerr << "  [!!] " << label;
    if (!detail.empty()) {
      std::cerr << " — " << detail;
    }
    std::cerr << '\n';
  }
}

void run_unit_tests() {
  std::cout << "unit tests:\n";

  const std::string redacted_kv = cms::db::redact_dsn(
      "host=localhost port=5432 dbname=cms_auth user=cms_auth_app password=supersecret sslpassword=keysecret sslmode=require");
  record(redacted_kv.find("supersecret") == std::string::npos &&
             redacted_kv.find("keysecret") == std::string::npos &&
             redacted_kv.find("password=[REDACTED]") != std::string::npos &&
             redacted_kv.find("sslpassword=[REDACTED]") != std::string::npos,
         "redact_dsn redacts unquoted keyword password and sslpassword",
         redacted_kv);

  const std::string redacted_quoted = cms::db::redact_dsn(
      "user=app PASSWORD='pa\\'ss ''word''' dbname=cms_auth");
  record(redacted_quoted.find("pa\\'ss") == std::string::npos &&
             redacted_quoted.find("PASSWORD=[REDACTED]") != std::string::npos &&
             redacted_quoted.find("dbname=cms_auth") != std::string::npos,
         "redact_dsn redacts single-quoted escaped PASSWORD",
         redacted_quoted);

  const std::string redacted_uri = cms::db::redact_dsn(
      "postgresql://cms_auth_app:uriSecret123@db.internal:5432/cms_auth?sslmode=require");
  record(redacted_uri.find("uriSecret123") == std::string::npos &&
             redacted_uri.find("://cms_auth_app:[REDACTED]@db.internal:5432/cms_auth") !=
                 std::string::npos,
         "redact_dsn redacts URI password",
         redacted_uri);

  const std::string redacted_plain = cms::db::redact_dsn("host=db.internal dbname=cms_auth user=app");
  record(redacted_plain == "host=db.internal dbname=cms_auth user=app",
         "redact_dsn preserves DSN with no password");

  cms::db::PoolConfig bad_cfg{};
  bad_cfg.application_name = "bad\nname";
  auto bad_val = bad_cfg.validate();
  record(!bad_val.has_value() && bad_val.error().code == cms::ErrorCode::invalid_argument &&
             bad_val.error().message.find("dsn") != std::string::npos &&
             bad_val.error().message.find("min_connections") != std::string::npos &&
             bad_val.error().message.find("max_connections") != std::string::npos &&
             bad_val.error().message.find("acquire_timeout_ms") != std::string::npos &&
             bad_val.error().message.find("statement_timeout_ms") != std::string::npos &&
             bad_val.error().message.find("application_name") != std::string::npos,
         "PoolConfig::validate reports all invalid keys in one error",
         bad_val.has_value() ? std::string_view{} : std::string_view(bad_val.error().message));

  cms::db::PoolConfig inverted_cfg{};
  inverted_cfg.dsn = "host=localhost dbname=cms_auth";
  inverted_cfg.min_connections = 4;
  inverted_cfg.max_connections = 2;
  inverted_cfg.acquire_timeout_ms = 1000;
  inverted_cfg.statement_timeout_ms = 5000;
  auto inv_val = inverted_cfg.validate();
  record(!inv_val.has_value() &&
             inv_val.error().message.find("max_connections") != std::string::npos,
         "PoolConfig::validate rejects max_connections < min_connections");

  cms::db::PoolConfig valid_cfg = inverted_cfg;
  valid_cfg.min_connections = 1;
  valid_cfg.application_name = "cms_wave1_test";
  record(valid_cfg.validate().has_value(), "PoolConfig::validate accepts valid config");

  cms::db::PoolConfig bad_create_cfg{};
  bad_create_cfg.dsn = "postgresql://u:never_leak_me@127.0.0.1:1/nope";
  auto bad_pool = cms::db::PgPool::create(bad_create_cfg);
  record(!bad_pool.has_value() &&
             bad_pool.error().message.find("never_leak_me") == std::string::npos,
         "PgPool::create rejects invalid config without leaking password");

  cms::db::PgConnection empty_conn;
  auto empty_exec = empty_conn.exec("SELECT 1");
  record(!empty_exec.has_value() && empty_exec.error().code == cms::ErrorCode::invalid_argument,
         "empty PgConnection refuses exec");

  cms::db::PgConnection dummy_conn;
  auto bad_tx = cms::db::PgTransaction::begin(dummy_conn);
  record(!bad_tx.has_value(), "PgTransaction::begin refuses empty connection");

  record(cms::db::services::control::audit::AuditLog::IS_PARTITIONED,
         "generated control audit.audit_log marked partitioned");
  record(cms::db::services::auth::OutboxEvents::COLUMNS.size() == 13 &&
             cms::db::services::auth::OutboxEvents::PayloadBytes::SQL_TYPE == "bytea",
         "generated auth outbox_events metadata matches migration");
  record(cms::db::services::bank::TaskRevisions::SCHEMA == "public" &&
             cms::db::services::classroom::SimilarityPairs::NAME == "similarity_pairs" &&
             cms::db::services::submission::SubmissionRuns::NAME == "submission_runs" &&
             cms::db::services::generator::GenerationJobs::NAME == "generation_jobs",
         "all 6 generated service table headers compile and expose descriptors");
}

void run_live_tests(std::string_view auth_dsn,
                    std::string_view auth_migrator_dsn,
                    std::string_view control_dsn) {
  std::cout << "live tests:\n";

  cms::db::PoolConfig auth_cfg{
      .dsn = std::string(auth_dsn),
      .min_connections = 1,
      .max_connections = 2,
      .acquire_timeout_ms = 500,
      .statement_timeout_ms = 3000,
      .application_name = std::string("wave1_db_test_auth"),
  };
  auto pool_res = cms::db::PgPool::create(auth_cfg);
  record(pool_res.has_value(),
         "PgPool::create connects to cms_auth",
         pool_res.has_value() ? std::string_view{} : std::string_view(pool_res.error().message));
  if (!pool_res.has_value()) {
    return;
  }
  auto pool = *pool_res;
  record(pool->idle_count() == 1 && pool->active_count() == 0,
         "PgPool opens min_connections eagerly");

  {
    auto conn_res = pool->acquire();
    record(conn_res.has_value() && conn_res->ping(), "PgPool::acquire returns healthy connection");
    if (conn_res.has_value()) {
      auto setting = conn_res->exec("SHOW statement_timeout");
      record(setting.has_value() && setting->row_count() == 1 && setting->text(0, 0) == "3s",
             "PgPool applies statement_timeout on new connections",
             setting.has_value() ? setting->text(0, 0) : std::string_view(setting.error().message));

      auto app = conn_res->exec("SHOW application_name");
      record(app.has_value() && app->row_count() == 1 &&
                 app->text(0, 0) == "wave1_db_test_auth",
             "PgPool applies application_name on new connections");
    }
  }
  record(pool->idle_count() == 1 && pool->active_count() == 0,
         "PgConnection returns healthy connection to pool");

  {
    auto conn_res = pool->acquire();
    record(conn_res.has_value(), "PgPool acquires connection for broken-drop test");
    if (conn_res.has_value()) {
      conn_res->mark_broken();
    }
  }
  record(pool->idle_count() == 0 && pool->active_count() == 0,
         "PgPool drops broken connection on release");

  {
    auto c1 = pool->acquire();
    auto c2 = pool->acquire();
    record(c1.has_value() && c2.has_value() && pool->active_count() == 2,
           "PgPool scales up to max_connections");
    auto c3 = pool->acquire();
    record(!c3.has_value() && c3.error().code == cms::ErrorCode::unavailable,
           "PgPool::acquire times out cleanly when exhausted");
  }

  std::atomic<int> concurrent_ok{0};
  std::vector<std::thread> workers;
  workers.reserve(4);
  for (int i = 0; i < 4; ++i) {
    workers.emplace_back([&pool, &concurrent_ok]() {
      for (int iter = 0; iter < 5; ++iter) {
        auto conn = pool->acquire();
        if (conn.has_value() && conn->ping()) {
          concurrent_ok.fetch_add(1, std::memory_order_relaxed);
        }
      }
    });
  }
  for (auto& worker : workers) {
    worker.join();
  }
  record(concurrent_ok.load(std::memory_order_relaxed) == 20,
         "PgPool handles concurrent borrow/return across 4 threads");

  std::string outbox_id;
  const std::vector<std::byte> binary_payload = {
      std::byte{0x00}, std::byte{0x01}, std::byte{0x7f}, std::byte{0x80},
      std::byte{0xfe}, std::byte{0xff}, std::byte{0x00}, std::byte{0x2a},
  };

  {
    auto conn = pool->acquire();
    record(conn.has_value(), "acquire for transaction rollback test");
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      record(tx.has_value(), "PgTransaction::begin succeeds");
      if (tx.has_value()) {
        auto lock_res = tx->acquire_advisory_xact_lock(42424242);
        record(lock_res.has_value(), "acquire_advisory_xact_lock succeeds");

        cms::db::OutboxRecord invalid_rec{};
        invalid_rec.attempts = -1;
        auto bad_enq = cms::db::OutboxStore::enqueue(*tx, invalid_rec);
        record(!bad_enq.has_value() && bad_enq.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::enqueue rejects invalid record");
        auto bad_claim = cms::db::OutboxStore::claim_due(*tx, 0);
        record(!bad_claim.has_value() && bad_claim.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::claim_due rejects non-positive batch_size");
        auto bad_pub = cms::db::OutboxStore::mark_published(*tx, "");
        record(!bad_pub.has_value() && bad_pub.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::mark_published rejects blank id");
        auto bad_fail = cms::db::OutboxStore::record_failure(*tx, "id", -1, "err");
        record(!bad_fail.has_value() && bad_fail.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::record_failure rejects negative backoff");
        auto huge_fail = cms::db::OutboxStore::record_failure(*tx, "id", 86400 * 8, "err");
        record(!huge_fail.has_value() && huge_fail.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::record_failure rejects excessive backoff");
        auto bad_prune = cms::db::OutboxStore::prune_expired(*tx, -1);
        record(!bad_prune.has_value() && bad_prune.error().code == cms::ErrorCode::invalid_argument,
               "OutboxStore::prune_expired rejects negative retention");

        cms::db::OutboxRecord rec{};
        rec.aggregate_type = "principal";
        rec.aggregate_id = "rolled-back";
        rec.subject = "cms.auth.rolled_back";
        rec.payload_proto_type = "cms.auth.v1.TestEvent";
        rec.payload_bytes = binary_payload;
        auto enq = cms::db::OutboxStore::enqueue(*tx, rec);
        record(enq.has_value(), "OutboxStore::enqueue inside tx succeeds");
      }
    }
  }

  {
    auto conn = pool->acquire();
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        auto claimed = cms::db::OutboxStore::claim_due(*tx, 10);
        record(claimed.has_value() && claimed->empty(),
               "uncommitted PgTransaction auto-rolls back on scope exit");
        record(tx->rollback().has_value(), "explicit rollback of empty tx succeeds");
      }
    }
  }

  {
    auto conn = pool->acquire();
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        cms::db::OutboxRecord rec{};
        rec.aggregate_type = "principal";
        rec.aggregate_id = "user-001";
        rec.subject = "cms.auth.principal.created";
        rec.payload_proto_type = "cms.auth.v1.PrincipalCreated";
        rec.payload_bytes = binary_payload;
        rec.request_id = "req-wave1";
        rec.traceparent = "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01";
        auto enq = cms::db::OutboxStore::enqueue(*tx, rec);
        record(enq.has_value() && !enq->empty(),
               "OutboxStore::enqueue persists binary payload with embedded null bytes");
        if (enq.has_value()) {
          outbox_id = *enq;
        }
        auto commit_res = tx->commit();
        record(commit_res.has_value(), "PgTransaction::commit persists outbox row");
      }
    }
  }

  {
    auto conn1 = pool->acquire();
    auto conn2 = pool->acquire();
    if (conn1.has_value() && conn2.has_value()) {
      auto tx1 = cms::db::PgTransaction::begin(*conn1);
      auto tx2 = cms::db::PgTransaction::begin(*conn2);
      if (tx1.has_value() && tx2.has_value()) {
        auto c1 = cms::db::OutboxStore::claim_due(*tx1, 10);
        record(c1.has_value() && c1->size() == 1 && (*c1)[0].id == outbox_id &&
                   (*c1)[0].payload_bytes == binary_payload &&
                   !(*c1)[0].last_error.has_value() &&
                   !(*c1)[0].published_at.has_value() &&
                   (*c1)[0].request_id == "req-wave1" &&
                   (*c1)[0].traceparent == "00-4bf92f3577b34da6a3ce929d0e0e4736-00f067aa0ba902b7-01",
               "OutboxStore::claim_due returns exact binary payload bytes and metadata");

        auto c2 = cms::db::OutboxStore::claim_due(*tx2, 10);
        record(c2.has_value() && c2->empty(),
               "OutboxStore::claim_due skips locked rows via SKIP LOCKED");

        std::string long_err(cms::db::OutboxStore::MAX_ERROR_BYTES + 200, 'e');
        auto fail_res = cms::db::OutboxStore::record_failure(*tx1, outbox_id, 300, long_err);
        record(fail_res.has_value(), "OutboxStore::record_failure updates attempts and backoff");
        auto check_row = tx1->exec_params(
            "SELECT attempts::text, octet_length(last_error)::text FROM outbox_events WHERE id = $1::uuid",
            std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(outbox_id)});
        record(check_row.has_value() && check_row->row_count() == 1 &&
                   check_row->text(0, 0) == "1" &&
                   check_row->text(0, 1) == std::to_string(cms::db::OutboxStore::MAX_ERROR_BYTES),
               "OutboxStore::record_failure increments attempts and truncates last_error");
        record(tx1->commit().has_value(), "tx1 commit after record_failure succeeds");
        record(tx2->rollback().has_value(), "tx2 rollback after SKIP LOCKED check succeeds");
      }
    }
  }

  {
    auto conn = pool->acquire();
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        auto skipped = cms::db::OutboxStore::claim_due(*tx, 10);
        record(skipped.has_value() && skipped->empty(),
               "backed-off outbox row is not reclaimed before next_attempt_at");

        auto pub = cms::db::OutboxStore::mark_published(*tx, outbox_id);
        record(pub.has_value(), "OutboxStore::mark_published sets published_at");

        auto pub_again = cms::db::OutboxStore::mark_published(*tx, outbox_id);
        record(!pub_again.has_value() && pub_again.error().code == cms::ErrorCode::not_found,
               "OutboxStore::mark_published refuses already-published row");

        auto app_prune = cms::db::OutboxStore::prune_expired(*tx, 0);
        record(!app_prune.has_value() &&
                   app_prune.error().code == cms::ErrorCode::permission_denied,
               "cms_auth_app lacks DELETE on outbox_events (least-privilege enforced)");
        record(tx->rollback().has_value(), "tx rollback after least-privilege check succeeds");
      }
    }
  }

  {
    auto conn = pool->acquire();
    if (conn.has_value()) {
      auto tx = cms::db::PgTransaction::begin(*conn);
      if (tx.has_value()) {
        cms::db::OutboxRecord empty_rec{};
        empty_rec.aggregate_type = "principal";
        empty_rec.aggregate_id = "empty-payload";
        empty_rec.subject = "cms.auth.empty";
        empty_rec.payload_proto_type = "cms.auth.v1.Empty";
        auto empty_enq = cms::db::OutboxStore::enqueue(*tx, empty_rec);
        auto empty_claimed = cms::db::OutboxStore::claim_due(*tx, 10);
        record(empty_enq.has_value() && empty_claimed.has_value() &&
                   empty_claimed->size() == 1 && (*empty_claimed)[0].id == *empty_enq &&
                   (*empty_claimed)[0].payload_bytes.empty() &&
                   (*empty_claimed)[0].request_id.empty() &&
                   (*empty_claimed)[0].traceparent.empty(),
               "OutboxStore round-trips empty bytea and blank optional routing fields");
        record(tx->rollback().has_value(), "rollback after empty bytea round-trip succeeds");
      }
    }
  }

  if (!auth_migrator_dsn.empty()) {
    cms::db::PoolConfig mig_cfg{
        .dsn = std::string(auth_migrator_dsn),
        .min_connections = 1,
        .max_connections = 1,
        .acquire_timeout_ms = 500,
        .statement_timeout_ms = 3000,
        .application_name = std::string("wave1_db_test_migrator"),
    };
    auto mig_pool = cms::db::PgPool::create(mig_cfg);
    record(mig_pool.has_value(), "migrator pool connects for prune_expired proof");
    if (mig_pool.has_value()) {
      auto conn = (*mig_pool)->acquire();
      if (conn.has_value()) {
        auto tx = cms::db::PgTransaction::begin(*conn);
        if (tx.has_value()) {
          auto seed_key = tx->exec_params(
              "INSERT INTO idempotency_keys (caller_service, rpc_name, idempotency_key, response_ref, created_at, expires_at) "
              "VALUES ('gateway', 'CreateSession', 'expired-k1', 'ref1', now() - interval '2 hours', now() - interval '1 hour')",
              {});
          auto seed_pub = tx->exec_params(
              "UPDATE outbox_events SET created_at = now() - interval '5 hours', published_at = now() - interval '3 hours' WHERE id = $1::uuid",
              std::array<cms::db::PgParam, 1>{cms::db::PgParam::text(outbox_id)});
          record(seed_key.has_value() && seed_pub.has_value(),
                 "seeded expired idempotency_key and aged published outbox_event");
          auto pruned = cms::db::OutboxStore::prune_expired(*tx, 1);
          record(pruned.has_value() && pruned->idempotency_keys_deleted >= 1 &&
                     pruned->outbox_events_deleted >= 1,
                 "OutboxStore::prune_expired deletes expired keys and aged published events");
          record(tx->commit().has_value(), "migrator tx commit after prune_expired succeeds");
        }
      }
    }
  }

  cms::db::PoolConfig ctrl_cfg{
      .dsn = std::string(control_dsn),
      .min_connections = 1,
      .max_connections = 1,
      .acquire_timeout_ms = 500,
      .statement_timeout_ms = 3000,
      .application_name = std::string("wave1_db_test_control"),
  };
  auto ctrl_pool = cms::db::PgPool::create(ctrl_cfg);
  record(ctrl_pool.has_value(), "PgPool::create connects to cms_control");
  if (ctrl_pool.has_value()) {
    auto conn = (*ctrl_pool)->acquire();
    if (conn.has_value()) {
      auto audit_count = conn->exec("SELECT count(*) FROM audit.audit_log");
      record(audit_count.has_value() && audit_count->row_count() == 1,
             "cms_control_app can SELECT audit.audit_log");
    }
  }
}

}  // namespace

int main() {
  run_unit_tests();

  const char* auth_env = std::getenv("CMS_WAVE1_AUTH_DSN");
  const char* auth_mig_env = std::getenv("CMS_WAVE1_AUTH_MIGRATOR_DSN");
  const char* ctrl_env = std::getenv("CMS_WAVE1_CONTROL_DSN");

  const bool has_auth = auth_env != nullptr && *auth_env != '\0';
  const bool has_ctrl = ctrl_env != nullptr && *ctrl_env != '\0';
  if (has_auth != has_ctrl) {
    record(false, "both CMS_WAVE1_AUTH_DSN and CMS_WAVE1_CONTROL_DSN must be set together");
  } else if (has_auth && has_ctrl) {
    run_live_tests(auth_env, auth_mig_env != nullptr ? auth_mig_env : "", ctrl_env);
  } else {
    std::cout << "  [skip] live tests skipped (CMS_WAVE1_AUTH_DSN and CMS_WAVE1_CONTROL_DSN unset)\n";
  }

  std::cout << "wave1_db_test: " << g_passed << " passed, " << g_failed << " failed\n";
  return g_failed == 0 ? 0 : 1;
}
