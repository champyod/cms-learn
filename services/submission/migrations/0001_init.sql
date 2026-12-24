-- migrate:up
-- cms_submission initial schema (PostgreSQL 15+): configurable scoring policies, immutable
-- submission_runs rejudge history, per-subtask and per-testcase diagnostics. Zero cross-DB FKs.

CREATE TABLE task_scoring_policies (
  id uuid PRIMARY KEY,
  scope_kind text NOT NULL,
  scope_id text NOT NULL,
  scoring_mode text NOT NULL DEFAULT 'best_per_subtask',
  fail_fast_subtask boolean NOT NULL DEFAULT true,
  expose_full_test_diagnostics boolean NOT NULL DEFAULT false,
  subtask_weights_json jsonb NOT NULL DEFAULT '{}'::jsonb,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT scoring_policies_scope_check CHECK (scope_kind IN ('task', 'classroom', 'assignment')),
  CONSTRAINT scoring_policies_mode_check CHECK (scoring_mode IN ('best_per_subtask', 'best_single_submission', 'binary')),
  CONSTRAINT scoring_policies_weights_object CHECK (jsonb_typeof(subtask_weights_json) = 'object'),
  CONSTRAINT scoring_policies_unique UNIQUE (scope_kind, scope_id)
);

CREATE TABLE submissions (
  id uuid PRIMARY KEY,
  principal_id uuid NOT NULL,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  classroom_id uuid,
  assignment_id uuid,
  language text NOT NULL,
  source_bucket text NOT NULL,
  source_key text NOT NULL,
  source_sha256 text NOT NULL,
  source_size_bytes bigint NOT NULL,
  in_olympiad_window boolean NOT NULL DEFAULT false,
  active_run_id uuid,
  submitted_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT submissions_version_positive CHECK (task_version > 0),
  CONSTRAINT submissions_assignment_needs_classroom CHECK (assignment_id IS NULL OR classroom_id IS NOT NULL),
  CONSTRAINT submissions_language_check CHECK (language IN (
    'c17', 'cpp11', 'cpp14', 'cpp17', 'cpp20', 'cpp23',
    'python3_cpython', 'python3_pypy', 'java_lts', 'rust'
  )),
  CONSTRAINT submissions_source_sha256_hex CHECK (source_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT submissions_source_size_check CHECK (source_size_bytes BETWEEN 0 AND 1048576)
);

CREATE INDEX submissions_principal_task_idx ON submissions (principal_id, task_id, submitted_at DESC);
CREATE INDEX submissions_classroom_assignment_idx ON submissions (classroom_id, assignment_id, submitted_at DESC)
  WHERE classroom_id IS NOT NULL;

-- Append-only rejudge history: each initial grade or rejudge inserts a new immutable run row.
CREATE TABLE submission_runs (
  id uuid PRIMARY KEY,
  submission_id uuid NOT NULL,
  run_number integer NOT NULL,
  target_task_id text NOT NULL,
  target_task_version integer NOT NULL,
  reason text NOT NULL,
  status text NOT NULL DEFAULT 'queued',
  verdict text,
  total_score double precision NOT NULL DEFAULT 0.0,
  max_score double precision NOT NULL DEFAULT 0.0,
  max_time_ms integer NOT NULL DEFAULT 0,
  max_memory_kb integer NOT NULL DEFAULT 0,
  compiler_output text NOT NULL DEFAULT '',
  sandbox_profile_version text NOT NULL DEFAULT '',
  created_at timestamptz NOT NULL DEFAULT now(),
  finished_at timestamptz,
  CONSTRAINT submission_runs_submission_fkey FOREIGN KEY (submission_id) REFERENCES submissions (id) ON DELETE CASCADE,
  CONSTRAINT submission_runs_id_submission_unique UNIQUE (id, submission_id),
  CONSTRAINT submission_runs_unique_number UNIQUE (submission_id, run_number),
  CONSTRAINT submission_runs_number_positive CHECK (run_number > 0),
  CONSTRAINT submission_runs_target_version_positive CHECK (target_task_version > 0),
  CONSTRAINT submission_runs_status_check CHECK (status IN ('queued', 'compiling', 'running', 'finished', 'system_failed')),
  CONSTRAINT submission_runs_verdict_check CHECK (verdict IS NULL OR verdict IN (
    'ok', 'wrong_answer', 'wrong_format', 'partially_correct',
    'time_limit_exceeded', 'memory_limit_exceeded', 'runtime_error',
    'compilation_error', 'output_limit_exceeded', 'security_violation',
    'check_failed', 'system_failed'
  )),
  CONSTRAINT submission_runs_finished_complete CHECK (status <> 'finished' OR (finished_at IS NOT NULL AND verdict IS NOT NULL)),
  CONSTRAINT submission_runs_scores_finite CHECK (
    total_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    max_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT submission_runs_scores_nonneg CHECK (total_score >= 0.0 AND max_score >= 0.0),
  CONSTRAINT submission_runs_metrics_nonneg CHECK (max_time_ms >= 0 AND max_memory_kb >= 0)
);

ALTER TABLE submissions
  ADD CONSTRAINT submissions_active_run_fkey
  FOREIGN KEY (active_run_id, id) REFERENCES submission_runs (id, submission_id) ON DELETE RESTRICT;

CREATE INDEX submission_runs_submission_idx ON submission_runs (submission_id, run_number DESC);
-- Partial index for orphan/stuck-run reconciliation after DLQ or worker crash.
CREATE INDEX submission_runs_inflight_idx ON submission_runs (created_at)
  WHERE status IN ('queued', 'compiling', 'running');

CREATE TABLE subtask_results (
  run_id uuid NOT NULL,
  subtask_position integer NOT NULL,
  earned_points double precision NOT NULL DEFAULT 0.0,
  max_points double precision NOT NULL DEFAULT 0.0,
  aggregate_verdict text NOT NULL,
  short_circuited boolean NOT NULL DEFAULT false,
  CONSTRAINT subtask_results_pkey PRIMARY KEY (run_id, subtask_position),
  CONSTRAINT subtask_results_run_fkey FOREIGN KEY (run_id) REFERENCES submission_runs (id) ON DELETE CASCADE,
  CONSTRAINT subtask_results_pos_check CHECK (subtask_position >= 0),
  CONSTRAINT subtask_results_verdict_check CHECK (aggregate_verdict IN (
    'ok', 'wrong_answer', 'wrong_format', 'partially_correct',
    'time_limit_exceeded', 'memory_limit_exceeded', 'runtime_error',
    'compilation_error', 'output_limit_exceeded', 'security_violation',
    'check_failed', 'system_failed'
  )),
  CONSTRAINT subtask_results_points_finite CHECK (
    earned_points NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    max_points NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT subtask_results_points_nonneg CHECK (earned_points >= 0.0 AND max_points >= 0.0)
);

CREATE TABLE testcase_results (
  run_id uuid NOT NULL,
  subtask_position integer NOT NULL,
  test_ordinal integer NOT NULL,
  verdict text NOT NULL,
  time_ms integer NOT NULL DEFAULT 0,
  memory_kb integer NOT NULL DEFAULT 0,
  score_fraction double precision NOT NULL DEFAULT 0.0,
  checker_message text NOT NULL DEFAULT '',
  CONSTRAINT testcase_results_pkey PRIMARY KEY (run_id, subtask_position, test_ordinal),
  CONSTRAINT testcase_results_subtask_fkey FOREIGN KEY (run_id, subtask_position) REFERENCES subtask_results (run_id, subtask_position) ON DELETE CASCADE,
  CONSTRAINT testcase_results_ordinal_positive CHECK (test_ordinal > 0),
  CONSTRAINT testcase_results_verdict_check CHECK (verdict IN (
    'ok', 'wrong_answer', 'wrong_format', 'partially_correct',
    'time_limit_exceeded', 'memory_limit_exceeded', 'runtime_error',
    'compilation_error', 'output_limit_exceeded', 'security_violation',
    'check_failed', 'system_failed'
  )),
  CONSTRAINT testcase_results_metrics_nonneg CHECK (time_ms >= 0 AND memory_kb >= 0),
  CONSTRAINT testcase_results_fraction_finite CHECK (score_fraction NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)),
  CONSTRAINT testcase_results_fraction_check CHECK (score_fraction BETWEEN 0.0 AND 1.0)
);

-- Enforce forward-only state machine and post-terminal immutability on submission_runs.
CREATE FUNCTION submission_run_guard() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF TG_OP = 'DELETE' THEN
    IF EXISTS (SELECT 1 FROM submissions s WHERE s.id = OLD.submission_id) THEN
      RAISE EXCEPTION 'submission_runs % is immutable; lone DELETE is forbidden (only account_closed cascade deletes parent submission)', OLD.id
        USING ERRCODE = 'restrict_violation';
    END IF;
    RETURN OLD;
  END IF;
  IF OLD.status IN ('finished', 'system_failed') THEN
    RAISE EXCEPTION 'submission_runs % is terminal (%); create a new run for rejudge', OLD.id, OLD.status
      USING ERRCODE = 'restrict_violation';
  END IF;
  IF (NEW.submission_id IS DISTINCT FROM OLD.submission_id) OR
     (NEW.run_number IS DISTINCT FROM OLD.run_number) OR
     (NEW.target_task_id IS DISTINCT FROM OLD.target_task_id) OR
     (NEW.target_task_version IS DISTINCT FROM OLD.target_task_version) THEN
    RAISE EXCEPTION 'submission_runs % identity columns are immutable', OLD.id
      USING ERRCODE = 'restrict_violation';
  END IF;
  IF NEW.status <> OLD.status AND NOT (
    (OLD.status = 'queued' AND NEW.status IN ('compiling', 'running', 'finished', 'system_failed')) OR
    (OLD.status = 'compiling' AND NEW.status IN ('running', 'finished', 'system_failed')) OR
    (OLD.status = 'running' AND NEW.status IN ('finished', 'system_failed'))
  ) THEN
    RAISE EXCEPTION 'submission_runs % cannot move from % to %', OLD.id, OLD.status, NEW.status
      USING ERRCODE = 'check_violation';
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER submission_runs_guard
  BEFORE UPDATE OR DELETE ON submission_runs
  FOR EACH ROW EXECUTE FUNCTION submission_run_guard();

CREATE FUNCTION submission_child_immutable() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF TG_OP = 'DELETE' THEN
    IF EXISTS (SELECT 1 FROM submission_runs r WHERE r.id = OLD.run_id) THEN
      RAISE EXCEPTION '% rows are immutable; lone DELETE on run % is forbidden', TG_TABLE_NAME, OLD.run_id
        USING ERRCODE = 'restrict_violation';
    END IF;
    RETURN OLD;
  END IF;
  IF EXISTS (SELECT 1 FROM submission_runs r WHERE r.id = OLD.run_id AND r.status IN ('finished', 'system_failed')) THEN
    RAISE EXCEPTION '% rows for terminal run % cannot be updated', TG_TABLE_NAME, OLD.run_id
      USING ERRCODE = 'restrict_violation';
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER subtask_results_immutable
  BEFORE UPDATE OR DELETE ON subtask_results
  FOR EACH ROW EXECUTE FUNCTION submission_child_immutable();

CREATE TRIGGER testcase_results_immutable
  BEFORE UPDATE OR DELETE ON testcase_results
  FOR EACH ROW EXECUTE FUNCTION submission_child_immutable();

CREATE TABLE idempotency_keys (
  caller_service text NOT NULL,
  rpc_name text NOT NULL,
  idempotency_key text NOT NULL,
  response_ref text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  expires_at timestamptz NOT NULL,
  CONSTRAINT idempotency_keys_pkey PRIMARY KEY (caller_service, rpc_name, idempotency_key),
  CONSTRAINT idempotency_keys_expiry_check CHECK (expires_at > created_at)
);

CREATE INDEX idempotency_keys_expires_idx ON idempotency_keys (expires_at);

CREATE TABLE outbox_events (
  id uuid PRIMARY KEY,
  aggregate_type text NOT NULL,
  aggregate_id text NOT NULL,
  subject text NOT NULL,
  payload_proto_type text NOT NULL,
  payload_bytes bytea NOT NULL,
  request_id text NOT NULL DEFAULT '',
  traceparent text NOT NULL DEFAULT '',
  attempts integer NOT NULL DEFAULT 0,
  next_attempt_at timestamptz NOT NULL DEFAULT now(),
  last_error text,
  created_at timestamptz NOT NULL DEFAULT now(),
  published_at timestamptz,
  CONSTRAINT outbox_events_aggregate_type_nonempty CHECK (length(btrim(aggregate_type)) > 0),
  CONSTRAINT outbox_events_subject_nonempty CHECK (length(btrim(subject)) > 0),
  CONSTRAINT outbox_events_proto_type_nonempty CHECK (length(btrim(payload_proto_type)) > 0),
  CONSTRAINT outbox_events_attempts_nonneg CHECK (attempts >= 0),
  CONSTRAINT outbox_events_published_order CHECK (published_at IS NULL OR published_at >= created_at)
);

CREATE INDEX outbox_events_unpublished_idx ON outbox_events (next_attempt_at, id)
  WHERE published_at IS NULL;

-- Explicit least-privilege grants for cms_submission_app:
-- DELETE on submissions is permitted solely for account_closed erasure cascades;
-- zero direct DELETE on submission_runs, subtask_results, or testcase_results.
GRANT SELECT, INSERT, UPDATE, DELETE ON task_scoring_policies TO cms_submission_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON submissions TO cms_submission_app;
GRANT SELECT, INSERT, UPDATE ON submission_runs TO cms_submission_app;
GRANT SELECT, INSERT, UPDATE ON subtask_results TO cms_submission_app;
GRANT SELECT, INSERT, UPDATE ON testcase_results TO cms_submission_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_submission_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_submission_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TRIGGER testcase_results_immutable ON testcase_results;
DROP TRIGGER subtask_results_immutable ON subtask_results;
DROP FUNCTION submission_child_immutable();
DROP TRIGGER submission_runs_guard ON submission_runs;
DROP FUNCTION submission_run_guard();
DROP TABLE testcase_results;
DROP TABLE subtask_results;
ALTER TABLE submissions DROP CONSTRAINT submissions_active_run_fkey;
DROP TABLE submission_runs;
DROP TABLE submissions;
DROP TABLE task_scoring_policies;
