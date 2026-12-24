-- migrate:up
-- Persist task detail fields the gateway solver page reads (examples, starter source) and per-principal
-- solved-task markers derived from full-score mastery outcomes.

ALTER TABLE task_revisions
  ADD COLUMN examples_json jsonb NOT NULL DEFAULT '[]'::jsonb,
  ADD COLUMN starter_source text NOT NULL DEFAULT '';

ALTER TABLE task_revisions
  ADD CONSTRAINT task_revisions_examples_array CHECK (jsonb_typeof(examples_json) = 'array');

CREATE OR REPLACE FUNCTION task_revision_snapshot_immutable() RETURNS trigger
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
       (NEW.examples_json IS DISTINCT FROM OLD.examples_json) OR
       (NEW.starter_source IS DISTINCT FROM OLD.starter_source) OR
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

CREATE TABLE user_solved_tasks (
  principal_id uuid NOT NULL,
  task_id text NOT NULL,
  solved_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT user_solved_tasks_pkey PRIMARY KEY (principal_id, task_id)
);

GRANT SELECT, INSERT, DELETE ON user_solved_tasks TO cms_bank_app;

-- migrate:down
CREATE OR REPLACE FUNCTION task_revision_snapshot_immutable() RETURNS trigger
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

REVOKE SELECT, INSERT, DELETE ON user_solved_tasks FROM cms_bank_app;
DROP TABLE user_solved_tasks;

ALTER TABLE task_revisions
  DROP CONSTRAINT task_revisions_examples_array,
  DROP COLUMN starter_source,
  DROP COLUMN examples_json;
