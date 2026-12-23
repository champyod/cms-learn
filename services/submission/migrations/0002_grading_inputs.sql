-- migrate:up
-- Persist the grading inputs captured when a submission is first created so that rejudge never
-- invents task kind, checker kind, archive reference, or resource limits. Column defaults keep
-- pre-existing rows valid and match the Wave 0 defaults.

ALTER TABLE submissions
  ADD COLUMN task_kind text NOT NULL DEFAULT 'batch',
  ADD COLUMN checker_kind text NOT NULL DEFAULT 'testlib',
  ADD COLUMN task_archive_bucket text NOT NULL DEFAULT '',
  ADD COLUMN task_archive_key text NOT NULL DEFAULT '',
  ADD COLUMN task_archive_sha256 text NOT NULL DEFAULT '',
  ADD COLUMN task_archive_size_bytes bigint NOT NULL DEFAULT 0,
  ADD COLUMN time_limit_ms integer NOT NULL DEFAULT 2000,
  ADD COLUMN memory_used_limit_mb integer NOT NULL DEFAULT 256,
  ADD COLUMN memory_reserved_limit_mb integer NOT NULL DEFAULT 512,
  ADD COLUMN compile_time_limit_ms integer NOT NULL DEFAULT 10000,
  ADD COLUMN compile_memory_limit_mb integer NOT NULL DEFAULT 1024,
  ADD COLUMN output_limit_bytes bigint NOT NULL DEFAULT 67108864,
  ADD COLUMN max_binary_bytes bigint NOT NULL DEFAULT 33554432;

ALTER TABLE submissions
  ADD CONSTRAINT submissions_task_kind_check CHECK (task_kind IN ('batch', 'interactive', 'grader_linked', 'output_only')),
  ADD CONSTRAINT submissions_checker_kind_check CHECK (checker_kind IN ('standard', 'token', 'testlib', 'interactive')),
  ADD CONSTRAINT submissions_archive_sha256_check CHECK (task_archive_sha256 = '' OR task_archive_sha256 ~ '^[0-9a-f]{64}$'),
  ADD CONSTRAINT submissions_archive_size_nonneg CHECK (task_archive_size_bytes >= 0),
  ADD CONSTRAINT submissions_limits_positive CHECK (
    time_limit_ms > 0 AND memory_used_limit_mb > 0 AND
    memory_reserved_limit_mb >= memory_used_limit_mb AND compile_time_limit_ms > 0 AND
    compile_memory_limit_mb > 0 AND output_limit_bytes > 0 AND max_binary_bytes > 0
  );

CREATE FUNCTION submission_grading_inputs_immutable() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF (NEW.task_id IS DISTINCT FROM OLD.task_id) OR
     (NEW.task_version IS DISTINCT FROM OLD.task_version) OR
     (NEW.principal_id IS DISTINCT FROM OLD.principal_id) OR
     (NEW.language IS DISTINCT FROM OLD.language) OR
     (NEW.source_bucket IS DISTINCT FROM OLD.source_bucket) OR
     (NEW.source_key IS DISTINCT FROM OLD.source_key) OR
     (NEW.source_sha256 IS DISTINCT FROM OLD.source_sha256) OR
     (NEW.source_size_bytes IS DISTINCT FROM OLD.source_size_bytes) OR
     (NEW.task_kind IS DISTINCT FROM OLD.task_kind) OR
     (NEW.checker_kind IS DISTINCT FROM OLD.checker_kind) OR
     (NEW.task_archive_bucket IS DISTINCT FROM OLD.task_archive_bucket) OR
     (NEW.task_archive_key IS DISTINCT FROM OLD.task_archive_key) OR
     (NEW.task_archive_sha256 IS DISTINCT FROM OLD.task_archive_sha256) OR
     (NEW.task_archive_size_bytes IS DISTINCT FROM OLD.task_archive_size_bytes) OR
     (NEW.time_limit_ms IS DISTINCT FROM OLD.time_limit_ms) OR
     (NEW.memory_used_limit_mb IS DISTINCT FROM OLD.memory_used_limit_mb) OR
     (NEW.memory_reserved_limit_mb IS DISTINCT FROM OLD.memory_reserved_limit_mb) OR
     (NEW.compile_time_limit_ms IS DISTINCT FROM OLD.compile_time_limit_ms) OR
     (NEW.compile_memory_limit_mb IS DISTINCT FROM OLD.compile_memory_limit_mb) OR
     (NEW.output_limit_bytes IS DISTINCT FROM OLD.output_limit_bytes) OR
     (NEW.max_binary_bytes IS DISTINCT FROM OLD.max_binary_bytes) THEN
    RAISE EXCEPTION 'submissions % grading inputs are immutable', OLD.id
      USING ERRCODE = 'restrict_violation';
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER submissions_grading_inputs_immutable
  BEFORE UPDATE ON submissions
  FOR EACH ROW EXECUTE FUNCTION submission_grading_inputs_immutable();

-- migrate:down
DROP TRIGGER submissions_grading_inputs_immutable ON submissions;
DROP FUNCTION submission_grading_inputs_immutable();
ALTER TABLE submissions
  DROP CONSTRAINT submissions_limits_positive,
  DROP CONSTRAINT submissions_archive_size_nonneg,
  DROP CONSTRAINT submissions_archive_sha256_check,
  DROP CONSTRAINT submissions_checker_kind_check,
  DROP CONSTRAINT submissions_task_kind_check;
ALTER TABLE submissions
  DROP COLUMN max_binary_bytes,
  DROP COLUMN output_limit_bytes,
  DROP COLUMN compile_memory_limit_mb,
  DROP COLUMN compile_time_limit_ms,
  DROP COLUMN memory_reserved_limit_mb,
  DROP COLUMN memory_used_limit_mb,
  DROP COLUMN time_limit_ms,
  DROP COLUMN task_archive_size_bytes,
  DROP COLUMN task_archive_sha256,
  DROP COLUMN task_archive_key,
  DROP COLUMN task_archive_bucket,
  DROP COLUMN checker_kind,
  DROP COLUMN task_kind;
