-- migrate:up
-- cms_generator initial schema (PostgreSQL 15+) preserving the existing 7-step generator/ pipeline.
-- Uses bigint identity PKs for compatibility with existing generator/ C++ code, stores logical
-- task_id + task_version with NO foreign key to cms_bank.task_revisions, and restores the 4
-- intra-DB triggers from deploy/schema/generation.sql (only generation_jobs_done_needs_certificate
-- moves to gRPC against cms_bank.certification_records).
-- generation_approvals captures the existing ADR 0073 approval gate inside the isolated DB.

CREATE TYPE generation_state AS ENUM ('queued', 'running', 'failed', 'awaiting-evidence', 'done', 'cancelled');

CREATE TABLE generation_jobs (
  id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  brief text NOT NULL DEFAULT '',
  description text NOT NULL DEFAULT '',
  state generation_state NOT NULL DEFAULT 'queued',
  attempts integer NOT NULL DEFAULT 0,
  claimed_by text,
  claimed_at timestamptz,
  lease_expires_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_jobs_version_positive CHECK (task_version > 0),
  CONSTRAINT generation_jobs_brief_trimmed CHECK (brief = btrim(brief) AND char_length(brief) <= 2000),
  CONSTRAINT generation_jobs_description_trimmed CHECK (description = btrim(description) AND char_length(description) <= 16000),
  CONSTRAINT generation_jobs_attempts_nonneg CHECK (attempts >= 0),
  CONSTRAINT generation_jobs_claim CHECK (
    (claimed_by IS NULL) = (claimed_at IS NULL) AND
    (claimed_by IS NULL) = (lease_expires_at IS NULL)
  ),
  CONSTRAINT generation_jobs_task_version_unique UNIQUE (task_id, task_version)
);

CREATE INDEX generation_jobs_queue_idx ON generation_jobs (created_at)
  WHERE state = 'queued';
CREATE INDEX generation_jobs_lease_idx ON generation_jobs (lease_expires_at)
  WHERE state = 'running';

CREATE FUNCTION generation_job_moves_forward() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF OLD.state IN ('done', 'failed', 'cancelled') THEN
    IF NEW.state <> OLD.state OR NEW.claimed_by IS DISTINCT FROM OLD.claimed_by THEN
      RAISE EXCEPTION 'generation job % is %; it is finished and nothing reopens it', OLD.id, OLD.state
        USING ERRCODE = 'restrict_violation';
    END IF;
    RETURN NEW;
  END IF;
  IF NEW.state = OLD.state THEN
    RETURN NEW;
  END IF;
  IF (OLD.state = 'queued' AND NEW.state IN ('running', 'failed', 'cancelled')) OR
     (OLD.state = 'running' AND NEW.state IN ('awaiting-evidence', 'done', 'failed', 'cancelled')) OR
     (OLD.state = 'awaiting-evidence' AND NEW.state IN ('done', 'failed', 'cancelled')) THEN
    RETURN NEW;
  END IF;
  RAISE EXCEPTION 'generation job % cannot move from % to %', OLD.id, OLD.state, NEW.state
    USING ERRCODE = 'check_violation';
END;
$$;

CREATE TRIGGER generation_jobs_move_forward
  BEFORE UPDATE ON generation_jobs
  FOR EACH ROW EXECUTE FUNCTION generation_job_moves_forward();

CREATE FUNCTION job_starts_queued() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF NEW.state <> 'queued' THEN
    RAISE EXCEPTION 'generation job for task % version % is created queued, not %',
      NEW.task_id, NEW.task_version, NEW.state
      USING ERRCODE = 'check_violation';
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER generation_jobs_start_queued
  BEFORE INSERT ON generation_jobs
  FOR EACH ROW EXECUTE FUNCTION job_starts_queued();

CREATE TABLE generation_artefacts (
  id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  job_id bigint NOT NULL,
  step smallint NOT NULL,
  kind text NOT NULL,
  locale text,
  object_key text,
  inline_text text,
  digest text NOT NULL,
  model_id text NOT NULL,
  prompt_version text NOT NULL,
  seed bigint NOT NULL,
  call_index integer NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_artefacts_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_artefacts_step_check CHECK (step BETWEEN 1 AND 7),
  CONSTRAINT generation_artefacts_kind_nonempty CHECK (length(btrim(kind)) > 0),
  CONSTRAINT generation_artefacts_digest_hex CHECK (digest ~ '^[0-9a-f]{64}$'),
  CONSTRAINT generation_artefacts_payload CHECK (object_key IS NOT NULL OR inline_text IS NOT NULL),
  CONSTRAINT generation_artefacts_call_unique UNIQUE NULLS NOT DISTINCT (job_id, step, kind, locale, call_index)
);

CREATE INDEX generation_artefacts_job_idx ON generation_artefacts (job_id, step);

CREATE TABLE generation_candidates (
  id bigint GENERATED ALWAYS AS IDENTITY PRIMARY KEY,
  job_id bigint NOT NULL,
  position integer NOT NULL,
  approach text NOT NULL,
  intended_complexity text NOT NULL,
  fits_bounds boolean NOT NULL,
  plan jsonb NOT NULL,
  chosen boolean NOT NULL DEFAULT false,
  reason text NOT NULL,
  call_artefact_id bigint NOT NULL,
  CONSTRAINT generation_candidates_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_candidates_call_fkey FOREIGN KEY (call_artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_candidates_position_positive CHECK (position > 0),
  CONSTRAINT generation_candidates_approach_nonempty CHECK (length(btrim(approach)) > 0),
  CONSTRAINT generation_candidates_reason_nonempty CHECK (length(btrim(reason)) > 0),
  CONSTRAINT generation_candidates_job_pos_unique UNIQUE (job_id, position)
);

CREATE FUNCTION generation_candidates_are_one_decision() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
DECLARE
  recorded bigint;
  highest integer;
  chosen_rows bigint;
BEGIN
  SELECT count(*), max(position), count(*) FILTER (WHERE chosen)
    INTO recorded, highest, chosen_rows
    FROM generation_candidates WHERE job_id = NEW.job_id;
  IF recorded = 0 THEN
    RETURN NULL;
  END IF;
  IF chosen_rows <> 1 THEN
    RAISE EXCEPTION 'generation job % records % chosen candidates; a decision chooses exactly one',
      NEW.job_id, chosen_rows
      USING ERRCODE = 'check_violation';
  END IF;
  IF highest <> recorded THEN
    RAISE EXCEPTION 'generation job % records % candidates numbered to %, so numbering has a gap',
      NEW.job_id, recorded, highest
      USING ERRCODE = 'check_violation';
  END IF;
  RETURN NULL;
END;
$$;

CREATE CONSTRAINT TRIGGER generation_candidates_one_decision
  AFTER INSERT OR UPDATE ON generation_candidates
  DEFERRABLE INITIALLY DEFERRED
  FOR EACH ROW EXECUTE FUNCTION generation_candidates_are_one_decision();

CREATE FUNCTION generation_artefact_is_cited() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
DECLARE
  cited record;
BEGIN
  IF NOT EXISTS (SELECT 1 FROM generation_jobs j WHERE j.id = OLD.job_id) THEN
    RETURN OLD;
  END IF;
  SELECT c.job_id, c.position INTO cited
    FROM generation_candidates c
   WHERE c.call_artefact_id = OLD.id
   LIMIT 1;
  IF FOUND THEN
    RAISE EXCEPTION 'artefact % is the call that produced position % of generation job %; cannot delete',
      OLD.id, cited.position, cited.job_id
      USING ERRCODE = 'restrict_violation';
  END IF;
  RETURN OLD;
END;
$$;

CREATE TRIGGER generation_artefacts_are_cited
  BEFORE DELETE ON generation_artefacts
  FOR EACH ROW EXECUTE FUNCTION generation_artefact_is_cited();

CREATE TABLE generation_specifications (
  job_id bigint PRIMARY KEY,
  specification jsonb NOT NULL,
  time_limit_ms integer NOT NULL,
  memory_used_limit_mb integer NOT NULL,
  memory_reserved_limit_mb integer NOT NULL,
  derivation text NOT NULL,
  answer_artefact_id bigint NOT NULL,
  oracle_artefact_id bigint NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_specifications_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_specifications_answer_fkey FOREIGN KEY (answer_artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_specifications_oracle_fkey FOREIGN KEY (oracle_artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_specifications_time_check CHECK (time_limit_ms BETWEEN 100 AND 20000),
  CONSTRAINT generation_specifications_mem_used_check CHECK (memory_used_limit_mb BETWEEN 16 AND 1024),
  CONSTRAINT generation_specifications_mem_res_check CHECK (memory_reserved_limit_mb BETWEEN 16 AND 1024),
  CONSTRAINT generation_specifications_mem_order CHECK (memory_used_limit_mb <= memory_reserved_limit_mb),
  CONSTRAINT generation_specifications_derivation_nonempty CHECK (length(btrim(derivation)) > 0),
  CONSTRAINT generation_specifications_calls_distinct CHECK (answer_artefact_id <> oracle_artefact_id)
);

CREATE TABLE generation_solutions (
  job_id bigint NOT NULL,
  position integer NOT NULL,
  artefact_id bigint NOT NULL,
  proof text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_solutions_pkey PRIMARY KEY (job_id, position),
  CONSTRAINT generation_solutions_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_solutions_artefact_fkey FOREIGN KEY (artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_solutions_position_nonneg CHECK (position >= 0),
  CONSTRAINT generation_solutions_proof_nonempty CHECK (length(btrim(proof)) > 0)
);

CREATE TABLE generation_programs (
  job_id bigint NOT NULL,
  role text NOT NULL,
  artefact_id bigint NOT NULL,
  proof text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_programs_pkey PRIMARY KEY (job_id, role),
  CONSTRAINT generation_programs_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_programs_artefact_fkey FOREIGN KEY (artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_programs_role_check CHECK (role IN ('generator', 'checker', 'validator')),
  CONSTRAINT generation_programs_proof_nonempty CHECK (length(btrim(proof)) > 0)
);

CREATE TABLE generation_cases (
  job_id bigint NOT NULL,
  subtask_position integer NOT NULL,
  artefact_id bigint NOT NULL,
  case_count integer NOT NULL,
  proof text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_cases_pkey PRIMARY KEY (job_id, subtask_position),
  CONSTRAINT generation_cases_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_cases_artefact_fkey FOREIGN KEY (artefact_id) REFERENCES generation_artefacts (id) ON DELETE NO ACTION,
  CONSTRAINT generation_cases_subtask_positive CHECK (subtask_position > 0),
  CONSTRAINT generation_cases_count_positive CHECK (case_count > 0),
  CONSTRAINT generation_cases_proof_nonempty CHECK (length(btrim(proof)) > 0)
);

CREATE TABLE generation_approvals (
  id uuid PRIMARY KEY,
  job_id bigint NOT NULL,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  approver_principal_id uuid NOT NULL,
  approved boolean NOT NULL,
  note text NOT NULL DEFAULT '',
  decided_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT generation_approvals_job_fkey FOREIGN KEY (job_id) REFERENCES generation_jobs (id) ON DELETE CASCADE,
  CONSTRAINT generation_approvals_version_positive CHECK (task_version > 0)
);

CREATE INDEX generation_approvals_job_idx ON generation_approvals (job_id, decided_at DESC);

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

-- Explicit least-privilege grants for cms_generator_app (evidence rows are append-only).
GRANT SELECT, INSERT, UPDATE ON generation_jobs TO cms_generator_app;
GRANT USAGE, SELECT ON SEQUENCE generation_jobs_id_seq TO cms_generator_app;
GRANT SELECT, INSERT ON generation_artefacts TO cms_generator_app;
GRANT USAGE, SELECT ON SEQUENCE generation_artefacts_id_seq TO cms_generator_app;
GRANT SELECT, INSERT ON generation_candidates TO cms_generator_app;
GRANT USAGE, SELECT ON SEQUENCE generation_candidates_id_seq TO cms_generator_app;
GRANT SELECT, INSERT ON generation_specifications TO cms_generator_app;
GRANT SELECT, INSERT ON generation_solutions TO cms_generator_app;
GRANT SELECT, INSERT ON generation_programs TO cms_generator_app;
GRANT SELECT, INSERT ON generation_cases TO cms_generator_app;
GRANT SELECT, INSERT ON generation_approvals TO cms_generator_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_generator_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_generator_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TABLE generation_approvals;
DROP TABLE generation_cases;
DROP TABLE generation_programs;
DROP TABLE generation_solutions;
DROP TABLE generation_specifications;
DROP TRIGGER generation_artefacts_are_cited ON generation_artefacts;
DROP FUNCTION generation_artefact_is_cited();
DROP TRIGGER generation_candidates_one_decision ON generation_candidates;
DROP FUNCTION generation_candidates_are_one_decision();
DROP TABLE generation_candidates;
DROP TABLE generation_artefacts;
DROP TRIGGER generation_jobs_start_queued ON generation_jobs;
DROP FUNCTION job_starts_queued();
DROP TRIGGER generation_jobs_move_forward ON generation_jobs;
DROP FUNCTION generation_job_moves_forward();
DROP TABLE generation_jobs;
DROP TYPE generation_state;
