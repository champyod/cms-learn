-- migrate:up
-- cms_classroom initial schema (PostgreSQL 15+): LMS-lite organizations, classrooms,
-- announcements, assignments, accommodations, 5h simulated personal Olympiad timers,
-- and Tree-sitter/Winnowing similarity review. Zero cross-DB foreign keys.

CREATE TABLE organizations (
  id uuid PRIMARY KEY,
  slug text NOT NULL,
  name text NOT NULL,
  oidc_domain text,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT organizations_slug_unique UNIQUE (slug),
  CONSTRAINT organizations_slug_shape CHECK (slug ~ '^[a-z0-9][a-z0-9-]{1,63}$'),
  CONSTRAINT organizations_name_nonempty CHECK (length(btrim(name)) > 0)
);

CREATE TABLE classrooms (
  id uuid PRIMARY KEY,
  organization_id uuid NOT NULL,
  slug text NOT NULL,
  title text NOT NULL,
  term_label text NOT NULL,
  archived_at timestamptz,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT classrooms_org_fkey FOREIGN KEY (organization_id) REFERENCES organizations (id) ON DELETE RESTRICT,
  CONSTRAINT classrooms_org_slug_unique UNIQUE (organization_id, slug),
  CONSTRAINT classrooms_slug_shape CHECK (slug ~ '^[a-z0-9][a-z0-9-]{1,63}$'),
  CONSTRAINT classrooms_title_nonempty CHECK (length(btrim(title)) > 0)
);

CREATE TABLE classroom_members (
  classroom_id uuid NOT NULL,
  principal_id uuid NOT NULL,
  role text NOT NULL,
  joined_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT classroom_members_pkey PRIMARY KEY (classroom_id, principal_id),
  CONSTRAINT classroom_members_classroom_fkey FOREIGN KEY (classroom_id) REFERENCES classrooms (id) ON DELETE CASCADE,
  CONSTRAINT classroom_members_role_check CHECK (role IN ('owner', 'teacher', 'learner'))
);

CREATE INDEX classroom_members_principal_idx ON classroom_members (principal_id);

CREATE TABLE announcements (
  id uuid PRIMARY KEY,
  classroom_id uuid NOT NULL,
  author_principal_id uuid NOT NULL,
  title text NOT NULL,
  body_markdown text NOT NULL,
  -- Pre-sanitized HTML fragment with zero inline style= attributes (same policy as task statements).
  body_html text NOT NULL,
  pinned boolean NOT NULL DEFAULT false,
  posted_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT announcements_classroom_fkey FOREIGN KEY (classroom_id) REFERENCES classrooms (id) ON DELETE CASCADE,
  CONSTRAINT announcements_title_nonempty CHECK (length(btrim(title)) > 0)
);

CREATE INDEX announcements_classroom_posted_idx ON announcements (classroom_id, pinned DESC, posted_at DESC);

CREATE TABLE assignments (
  id uuid PRIMARY KEY,
  classroom_id uuid NOT NULL,
  title text NOT NULL,
  task_id text NOT NULL,
  task_version integer NOT NULL,
  scoring_mode text NOT NULL DEFAULT 'best_per_subtask',
  open_at timestamptz,
  due_at timestamptz,
  late_policy text NOT NULL DEFAULT 'allow_full',
  late_penalty_percent_per_day double precision NOT NULL DEFAULT 0.0,
  olympiad_window_seconds integer,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT assignments_classroom_fkey FOREIGN KEY (classroom_id) REFERENCES classrooms (id) ON DELETE CASCADE,
  CONSTRAINT assignments_id_classroom_unique UNIQUE (id, classroom_id),
  CONSTRAINT assignments_task_version_positive CHECK (task_version > 0),
  CONSTRAINT assignments_scoring_mode_check CHECK (scoring_mode IN ('best_per_subtask', 'best_single_submission', 'binary')),
  CONSTRAINT assignments_late_policy_check CHECK (late_policy IN ('disallow', 'allow_full', 'penalty_per_day')),
  CONSTRAINT assignments_penalty_finite CHECK (late_penalty_percent_per_day NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)),
  CONSTRAINT assignments_penalty_check CHECK (late_penalty_percent_per_day BETWEEN 0.0 AND 100.0),
  CONSTRAINT assignments_window_check CHECK (olympiad_window_seconds IS NULL OR olympiad_window_seconds BETWEEN 300 AND 86400),
  CONSTRAINT assignments_dates_ordered CHECK (open_at IS NULL OR due_at IS NULL OR due_at >= open_at)
);

CREATE INDEX assignments_classroom_idx ON assignments (classroom_id, due_at);

-- `reason` may carry sensitive educational/health accommodation notes; access is restricted strictly
-- to classroom owners/teachers holding `classroom:manage`, redacted from audit_log, and erased on
-- account_closed.
CREATE TABLE student_accommodations (
  id uuid PRIMARY KEY,
  assignment_id uuid NOT NULL,
  principal_id uuid NOT NULL,
  extra_time_seconds integer NOT NULL DEFAULT 0,
  extended_due_at timestamptz,
  reason text NOT NULL,
  granted_by_principal_id uuid NOT NULL,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT accommodations_assignment_fkey FOREIGN KEY (assignment_id) REFERENCES assignments (id) ON DELETE CASCADE,
  CONSTRAINT accommodations_unique UNIQUE (assignment_id, principal_id),
  CONSTRAINT accommodations_extra_time_check CHECK (extra_time_seconds >= 0),
  CONSTRAINT accommodations_reason_nonempty CHECK (length(btrim(reason)) > 0)
);

CREATE TABLE olympiad_timer_sessions (
  id uuid PRIMARY KEY,
  assignment_id uuid NOT NULL,
  principal_id uuid NOT NULL,
  started_at timestamptz NOT NULL DEFAULT now(),
  ends_at timestamptz NOT NULL,
  CONSTRAINT olympiad_timer_assignment_fkey FOREIGN KEY (assignment_id) REFERENCES assignments (id) ON DELETE CASCADE,
  CONSTRAINT olympiad_timer_unique UNIQUE (assignment_id, principal_id),
  CONSTRAINT olympiad_timer_ordered CHECK (ends_at > started_at)
);

CREATE TABLE gradebook_entries (
  assignment_id uuid NOT NULL,
  principal_id uuid NOT NULL,
  in_window_score double precision NOT NULL DEFAULT 0.0,
  upsolve_score double precision NOT NULL DEFAULT 0.0,
  final_score double precision NOT NULL DEFAULT 0.0,
  late boolean NOT NULL DEFAULT false,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT gradebook_entries_pkey PRIMARY KEY (assignment_id, principal_id),
  CONSTRAINT gradebook_entries_assignment_fkey FOREIGN KEY (assignment_id) REFERENCES assignments (id) ON DELETE CASCADE,
  CONSTRAINT gradebook_entries_finite CHECK (
    in_window_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    upsolve_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    final_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT gradebook_entries_scores_nonneg CHECK (in_window_score >= 0.0 AND upsolve_score >= 0.0 AND final_score >= 0.0)
);

CREATE TABLE similarity_runs (
  id uuid PRIMARY KEY,
  classroom_id uuid NOT NULL,
  assignment_id uuid NOT NULL,
  status text NOT NULL DEFAULT 'queued',
  languages text[] NOT NULL,
  winnow_kgram integer NOT NULL DEFAULT 25,
  winnow_window integer NOT NULL DEFAULT 15,
  min_score_threshold double precision NOT NULL DEFAULT 0.5,
  corpus_size integer NOT NULL DEFAULT 0,
  requested_by_principal_id uuid NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  completed_at timestamptz,
  CONSTRAINT similarity_runs_assignment_classroom_fkey FOREIGN KEY (assignment_id, classroom_id)
    REFERENCES assignments (id, classroom_id) ON DELETE CASCADE,
  CONSTRAINT similarity_runs_status_check CHECK (status IN ('queued', 'running', 'completed', 'failed')),
  CONSTRAINT similarity_runs_completed_check CHECK ((status = 'completed') = (completed_at IS NOT NULL)),
  CONSTRAINT similarity_runs_languages_nonempty CHECK (cardinality(languages) > 0),
  CONSTRAINT similarity_runs_threshold_finite CHECK (min_score_threshold NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)),
  CONSTRAINT similarity_runs_threshold_check CHECK (min_score_threshold BETWEEN 0.0 AND 1.0),
  CONSTRAINT similarity_runs_params_check CHECK (winnow_kgram BETWEEN 5 AND 100 AND winnow_window BETWEEN 5 AND 100)
);

CREATE TABLE similarity_clusters (
  id uuid PRIMARY KEY,
  run_id uuid NOT NULL,
  principal_ids uuid[] NOT NULL,
  max_pair_score double precision NOT NULL,
  CONSTRAINT similarity_clusters_run_fkey FOREIGN KEY (run_id) REFERENCES similarity_runs (id) ON DELETE CASCADE,
  CONSTRAINT similarity_clusters_score_finite CHECK (max_pair_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)),
  CONSTRAINT similarity_clusters_score_check CHECK (max_pair_score BETWEEN 0.0 AND 1.0),
  CONSTRAINT similarity_clusters_size_check CHECK (cardinality(principal_ids) >= 2)
);

CREATE TABLE similarity_pairs (
  id uuid PRIMARY KEY,
  run_id uuid NOT NULL,
  cluster_id uuid,
  left_submission_id uuid NOT NULL,
  right_submission_id uuid NOT NULL,
  left_principal_id uuid NOT NULL,
  right_principal_id uuid NOT NULL,
  similarity_score double precision NOT NULL,
  idf_filtered_overlap double precision NOT NULL,
  highlights_json jsonb NOT NULL DEFAULT '[]'::jsonb,
  review_status text NOT NULL DEFAULT 'unreviewed',
  review_note text NOT NULL DEFAULT '',
  reviewed_by_principal_id uuid,
  reviewed_at timestamptz,
  CONSTRAINT similarity_pairs_run_fkey FOREIGN KEY (run_id) REFERENCES similarity_runs (id) ON DELETE CASCADE,
  CONSTRAINT similarity_pairs_cluster_fkey FOREIGN KEY (cluster_id) REFERENCES similarity_clusters (id) ON DELETE SET NULL,
  CONSTRAINT similarity_pairs_canonical_order CHECK (left_submission_id < right_submission_id),
  CONSTRAINT similarity_pairs_unique_pair UNIQUE (run_id, left_submission_id, right_submission_id),
  CONSTRAINT similarity_pairs_highlights_array CHECK (jsonb_typeof(highlights_json) = 'array'),
  CONSTRAINT similarity_pairs_scores_finite CHECK (
    similarity_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND
    idf_filtered_overlap NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8)
  ),
  CONSTRAINT similarity_pairs_score_check CHECK (similarity_score BETWEEN 0.0 AND 1.0 AND idf_filtered_overlap BETWEEN 0.0 AND 1.0),
  CONSTRAINT similarity_pairs_review_check CHECK (review_status IN ('unreviewed', 'cleared', 'flagged', 'confirmed')),
  CONSTRAINT similarity_pairs_review_complete CHECK (
    review_status = 'unreviewed' OR (reviewed_by_principal_id IS NOT NULL AND reviewed_at IS NOT NULL)
  )
);

CREATE INDEX similarity_pairs_run_score_idx ON similarity_pairs (run_id, similarity_score DESC);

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

-- Explicit least-privilege grants for cms_classroom_app.
GRANT SELECT, INSERT, UPDATE ON organizations TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE ON classrooms TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON classroom_members TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON announcements TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE ON assignments TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON student_accommodations TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON olympiad_timer_sessions TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON gradebook_entries TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON similarity_runs TO cms_classroom_app;
GRANT SELECT, INSERT, DELETE ON similarity_clusters TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON similarity_pairs TO cms_classroom_app;
GRANT SELECT, INSERT, DELETE ON idempotency_keys TO cms_classroom_app;
GRANT SELECT, INSERT, UPDATE ON outbox_events TO cms_classroom_app;

-- migrate:down
DROP TABLE outbox_events;
DROP TABLE idempotency_keys;
DROP TABLE similarity_pairs;
DROP TABLE similarity_clusters;
DROP TABLE similarity_runs;
DROP TABLE gradebook_entries;
DROP TABLE olympiad_timer_sessions;
DROP TABLE student_accommodations;
DROP TABLE assignments;
DROP TABLE announcements;
DROP TABLE classroom_members;
DROP TABLE classrooms;
DROP TABLE organizations;
