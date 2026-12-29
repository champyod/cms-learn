-- What a comparison found between two submissions of one task version in one classroom (ADR 0068, 0069).
-- The score is stored as its two counters rather than a ratio, so rounding stays a reader's decision and the
-- row keeps exactly what the comparison measured. `token_window` avoids `window`, which PostgreSQL reads as
-- the start of a window-function clause and refuses as a column name.
CREATE TABLE submission_comparisons (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  classroom_id uuid NOT NULL REFERENCES classrooms (id) ON DELETE CASCADE,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  left_submission uuid NOT NULL REFERENCES submissions (id) ON DELETE CASCADE,
  right_submission uuid NOT NULL REFERENCES submissions (id) ON DELETE CASCADE,
  token_window integer NOT NULL CHECK (token_window > 0),
  shared integer NOT NULL CHECK (shared >= 0),
  smaller integer NOT NULL CHECK (smaller >= 0 AND shared <= smaller),
  computed_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT submission_comparisons_two_programs CHECK (left_submission <> right_submission),
  CONSTRAINT submission_comparisons_task_fkey FOREIGN KEY (task_id, task_version)
    REFERENCES tasks (id, version) ON DELETE CASCADE
);

-- One row per pair per window: re-running the comparison updates the measurement instead of piling up
-- near-duplicates a reader would have to choose between.
CREATE UNIQUE INDEX submission_comparisons_pair_idx
  ON submission_comparisons (left_submission, right_submission, token_window);
CREATE INDEX submission_comparisons_review_idx
  ON submission_comparisons (classroom_id, task_id, task_version);
