-- migrate:up
-- cms_bank initial schema (PostgreSQL 15+): hybrid immutable-snapshot task bank
-- (git_managed vs platform_managed), DB-enforced judge certification before publish/certified,
-- snapshot immutability triggers, visibility grants, tracks, and Glicko-2 mastery.
-- Zero cross-DB foreign keys. Application generates UUIDv7 primary keys.

CREATE TABLE topics (
  id text PRIMARY KEY,
  label_en text NOT NULL,
  label_th text NOT NULL,
  CONSTRAINT topics_id_shape CHECK (id ~ '^[a-z0-9][a-z0-9-]{1,63}$'),
  CONSTRAINT topics_label_en_nonempty CHECK (length(btrim(label_en)) > 0),
  CONSTRAINT topics_label_th_nonempty CHECK (length(btrim(label_th)) > 0)
);

CREATE TABLE tracks (
  id text PRIMARY KEY,
  title_en text NOT NULL,
  title_th text NOT NULL,
  sort_order integer NOT NULL,
  CONSTRAINT tracks_id_shape CHECK (id ~ '^[a-z0-9][a-z0-9-]{1,63}$')
);

CREATE TABLE track_stages (
  id text PRIMARY KEY,
  track_id text NOT NULL,
  title_en text NOT NULL,
  title_th text NOT NULL,
  topic_ids text[] NOT NULL,
  min_difficulty integer NOT NULL,
  max_difficulty integer NOT NULL,
  sort_order integer NOT NULL,
  CONSTRAINT track_stages_track_fkey FOREIGN KEY (track_id) REFERENCES tracks (id) ON DELETE CASCADE,
  CONSTRAINT track_stages_topics_nonempty CHECK (cardinality(topic_ids) > 0),
  CONSTRAINT track_stages_difficulty_band CHECK (min_difficulty >= 800 AND max_difficulty <= 3500 AND min_difficulty <= max_difficulty)
);

CREATE TABLE task_revisions (
  task_id text NOT NULL,
  task_version integer NOT NULL,
  ownership_mode text NOT NULL,
  git_commit_sha text,
  origin text NOT NULL,
  task_kind text NOT NULL,
  checker_kind text NOT NULL,
  status text NOT NULL DEFAULT 'draft',
  certification_outcome text NOT NULL DEFAULT 'pending',
  title_en text NOT NULL,
  title_th text NOT NULL,
  difficulty integer NOT NULL,
  topic_ids text[] NOT NULL,
  time_limit_ms integer NOT NULL,
  memory_used_limit_mb integer NOT NULL,
  memory_reserved_limit_mb integer NOT NULL,
  points integer NOT NULL DEFAULT 100,
  allowed_languages text[] NOT NULL,
  subtasks_json jsonb NOT NULL DEFAULT '[]'::jsonb,
  statement_en_html text NOT NULL DEFAULT '',
  statement_th_html text NOT NULL DEFAULT '',
  archive_bucket text NOT NULL,
  archive_key text NOT NULL,
  archive_sha256 text NOT NULL,
  content_hash_sha256 text NOT NULL,
  approved_by_principal_id uuid,
  approved_at timestamptz,
  published_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT task_revisions_pkey PRIMARY KEY (task_id, task_version),
  CONSTRAINT task_revisions_version_positive CHECK (task_version > 0),
  CONSTRAINT task_revisions_ownership_mode_check CHECK (ownership_mode IN ('git_managed', 'platform_managed')),
  CONSTRAINT task_revisions_git_commit_check CHECK (ownership_mode <> 'git_managed' OR (git_commit_sha IS NOT NULL AND length(btrim(git_commit_sha)) > 0)),
  CONSTRAINT task_revisions_origin_check CHECK (origin IN ('original', 'imported', 'ai')),
  CONSTRAINT task_revisions_kind_check CHECK (task_kind IN ('batch', 'interactive', 'grader_linked', 'output_only')),
  CONSTRAINT task_revisions_checker_check CHECK (checker_kind IN ('standard', 'token', 'testlib', 'interactive')),
  CONSTRAINT task_revisions_status_check CHECK (status IN ('draft', 'certified', 'published', 'rejected')),
  CONSTRAINT task_revisions_cert_check CHECK (certification_outcome IN ('pending', 'verified', 'failed')),
  CONSTRAINT task_revisions_certified_requires_verified CHECK (status <> 'certified' OR certification_outcome = 'verified'),
  CONSTRAINT task_revisions_difficulty_check CHECK (difficulty BETWEEN 800 AND 3500 AND difficulty % 100 = 0),
  CONSTRAINT task_revisions_time_limit_check CHECK (time_limit_ms BETWEEN 100 AND 20000),
  CONSTRAINT task_revisions_mem_used_check CHECK (memory_used_limit_mb BETWEEN 16 AND 1024),
  CONSTRAINT task_revisions_mem_res_check CHECK (memory_reserved_limit_mb BETWEEN 16 AND 1024),
  CONSTRAINT task_revisions_mem_order_check CHECK (memory_used_limit_mb <= memory_reserved_limit_mb),
  CONSTRAINT task_revisions_points_check CHECK (points BETWEEN 1 AND 1000),
  CONSTRAINT task_revisions_topics_nonempty CHECK (cardinality(topic_ids) > 0),
  CONSTRAINT task_revisions_languages_nonempty CHECK (cardinality(allowed_languages) > 0),
  CONSTRAINT task_revisions_subtasks_array CHECK (jsonb_typeof(subtasks_json) = 'array'),
  CONSTRAINT task_revisions_hash_hex CHECK (archive_sha256 ~ '^[0-9a-f]{64}$' AND content_hash_sha256 ~ '^[0-9a-f]{64}$'),
  CONSTRAINT task_revisions_approval_complete CHECK ((approved_by_principal_id IS NULL) = (approved_at IS NULL)),
  CONSTRAINT task_revisions_publish_requires_verified CHECK (status <> 'published' OR (certification_outcome = 'verified' AND published_at IS NOT NULL))
);

CREATE INDEX task_revisions_published_idx ON task_revisions (difficulty, task_id)
  WHERE status = 'published';
CREATE INDEX task_revisions_topics_gin_idx ON task_revisions USING gin (topic_ids);

CREATE TABLE certification_records (
  id uuid PRIMARY KEY,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  outcome text NOT NULL,
  commit_id text NOT NULL,
  judge_run_id text NOT NULL,
  checks_json jsonb NOT NULL,
  evidence_json jsonb NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT certification_records_task_fkey FOREIGN KEY (task_id, task_version) REFERENCES task_revisions (task_id, task_version) ON DELETE RESTRICT,
  CONSTRAINT certification_records_outcome_check CHECK (outcome IN ('verified', 'failed')),
  CONSTRAINT certification_records_checks_array CHECK (jsonb_typeof(checks_json) = 'array' AND jsonb_array_length(checks_json) > 0),
  CONSTRAINT certification_records_evidence_object CHECK (jsonb_typeof(evidence_json) = 'object')
);

CREATE INDEX certification_records_task_idx ON certification_records (task_id, task_version, created_at DESC);

CREATE FUNCTION task_revision_requires_certificate() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF NEW.status IN ('certified', 'published') OR NEW.certification_outcome = 'verified' THEN
    IF NOT EXISTS (
      SELECT 1 FROM certification_records c
       WHERE c.task_id = NEW.task_id
         AND c.task_version = NEW.task_version
         AND c.outcome = 'verified'
    ) THEN
      RAISE EXCEPTION 'task % version % has no verified certification_records row; cannot enter % / %',
        NEW.task_id, NEW.task_version, NEW.status, NEW.certification_outcome
        USING ERRCODE = 'check_violation';
    END IF;
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER task_revisions_require_certificate
  BEFORE INSERT OR UPDATE OF status, certification_outcome ON task_revisions
  FOR EACH ROW EXECUTE FUNCTION task_revision_requires_certificate();

CREATE FUNCTION task_revision_snapshot_immutable() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF TG_OP = 'DELETE' THEN
    RAISE EXCEPTION 'task_revisions rows are immutable; DELETE of % v% is forbidden', OLD.task_id, OLD.task_version
      USING ERRCODE = 'restrict_violation';
  END IF;
  IF OLD.status IN ('certified', 'published') THEN
    IF (NEW.ownership_mode IS DISTINCT FROM OLD.ownership_mode) OR
       (NEW.git_commit_sha IS DISTINCT FROM OLD.git_commit_sha) OR
       (NEW.origin IS DISTINCT FROM OLD.origin) OR
       (NEW.task_kind IS DISTINCT FROM OLD.task_kind) OR
       (NEW.checker_kind IS DISTINCT FROM OLD.checker_kind) OR
       (NEW.title_en IS DISTINCT FROM OLD.title_en) OR
       (NEW.title_th IS DISTINCT FROM OLD.title_th) OR
       (NEW.difficulty IS DISTINCT FROM OLD.difficulty) OR
       (NEW.topic_ids IS DISTINCT FROM OLD.topic_ids) OR
       (NEW.time_limit_ms IS DISTINCT FROM OLD.time_limit_ms) OR
       (NEW.memory_used_limit_mb IS DISTINCT FROM OLD.memory_used_limit_mb) OR
       (NEW.memory_reserved_limit_mb IS DISTINCT FROM OLD.memory_reserved_limit_mb) OR
       (NEW.points IS DISTINCT FROM OLD.points) OR
       (NEW.allowed_languages IS DISTINCT FROM OLD.allowed_languages) OR
       (NEW.subtasks_json IS DISTINCT FROM OLD.subtasks_json) OR
       (NEW.statement_en_html IS DISTINCT FROM OLD.statement_en_html) OR
       (NEW.statement_th_html IS DISTINCT FROM OLD.statement_th_html) OR
       (NEW.archive_bucket IS DISTINCT FROM OLD.archive_bucket) OR
       (NEW.archive_key IS DISTINCT FROM OLD.archive_key) OR
       (NEW.archive_sha256 IS DISTINCT FROM OLD.archive_sha256) OR
       (NEW.content_hash_sha256 IS DISTINCT FROM OLD.content_hash_sha256) THEN
      RAISE EXCEPTION 'task_revisions % v% is %; immutable snapshot columns cannot change (create a new task_version)',
        OLD.task_id, OLD.task_version, OLD.status
        USING ERRCODE = 'restrict_violation';
    END IF;
  END IF;
  IF OLD.status = 'published' AND NEW.status <> 'published' THEN
    RAISE EXCEPTION 'task_revisions % v% is published and cannot move back to %',
      OLD.task_id, OLD.task_version, NEW.status
      USING ERRCODE = 'restrict_violation';
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER task_revisions_immutable
  BEFORE UPDATE OR DELETE ON task_revisions
  FOR EACH ROW EXECUTE FUNCTION task_revision_snapshot_immutable();

CREATE TABLE task_visibility_grants (
  id uuid PRIMARY KEY,
  task_id text NOT NULL,
  scope_kind text NOT NULL,
  scope_id text NOT NULL,
  allow boolean NOT NULL DEFAULT true,
  granted_by_principal_id uuid NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT task_visibility_grants_scope_check CHECK (scope_kind IN ('public', 'organization', 'classroom', 'principal')),
  CONSTRAINT task_visibility_grants_unique UNIQUE (task_id, scope_kind, scope_id)
);

CREATE INDEX task_visibility_grants_lookup_idx ON task_visibility_grants (scope_kind, scope_id, task_id);

-- Glicko-2 mastery ratings (principal_id is a logical ID owned by cms_auth; no cross-DB FK).
CREATE TABLE user_overall_ratings (
  principal_id uuid PRIMARY KEY,
  rating double precision NOT NULL DEFAULT 1200.0,
  rating_deviation double precision NOT NULL DEFAULT 350.0,
  volatility double precision NOT NULL DEFAULT 0.06,
  sample_count integer NOT NULL DEFAULT 0,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT user_overall_ratings_finite_check CHECK (
    rating NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    rating_deviation NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    volatility NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT user_overall_ratings_rd_check CHECK (rating_deviation > 0.0),
  CONSTRAINT user_overall_ratings_vol_check CHECK (volatility > 0.0),
  CONSTRAINT user_overall_ratings_samples_check CHECK (sample_count >= 0)
);

CREATE TABLE user_topic_ratings (
  principal_id uuid NOT NULL,
  topic_id text NOT NULL,
  rating double precision NOT NULL DEFAULT 1200.0,
  rating_deviation double precision NOT NULL DEFAULT 350.0,
  volatility double precision NOT NULL DEFAULT 0.06,
  sample_count integer NOT NULL DEFAULT 0,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT user_topic_ratings_pkey PRIMARY KEY (principal_id, topic_id),
  CONSTRAINT user_topic_ratings_topic_fkey FOREIGN KEY (topic_id) REFERENCES topics (id) ON DELETE CASCADE,
  CONSTRAINT user_topic_ratings_finite_check CHECK (
    rating NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    rating_deviation NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    volatility NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT user_topic_ratings_rd_check CHECK (rating_deviation > 0.0),
  CONSTRAINT user_topic_ratings_vol_check CHECK (volatility > 0.0),
  CONSTRAINT user_topic_ratings_samples_check CHECK (sample_count >= 0)
);

CREATE INDEX user_topic_ratings_weakest_idx ON user_topic_ratings (principal_id, rating ASC);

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

-- Explicit least-privilege grants for cms_bank_app (zero DELETE on task_revisions/certification_records).
GRANT SELECT, INSERT, UPDATE ON topics TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE ON tracks TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE ON track_stages TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE ON task_revisions TO cms_bank_app;
GRANT SELECT, INSERT ON certification_records TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON task_visibility_grants TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON user_overall_ratings TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON user_topic_ratings TO cms_bank_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_bank_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_bank_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TABLE user_topic_ratings;
DROP TABLE user_overall_ratings;
DROP TABLE task_visibility_grants;
DROP TRIGGER task_revisions_immutable ON task_revisions;
DROP FUNCTION task_revision_snapshot_immutable();
DROP TRIGGER task_revisions_require_certificate ON task_revisions;
DROP FUNCTION task_revision_requires_certificate();
DROP TABLE certification_records;
DROP TABLE task_revisions;
DROP TABLE track_stages;
DROP TABLE tracks;
DROP TABLE topics;
