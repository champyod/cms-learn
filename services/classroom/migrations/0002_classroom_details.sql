-- migrate:up
-- Add classroom presentation fields, member display names, and assignment score caps used by the
-- live classroom pages and gradebook.

ALTER TABLE classrooms
  ADD COLUMN description text NOT NULL DEFAULT '',
  ADD COLUMN content_locale text NOT NULL DEFAULT 'en';

ALTER TABLE classrooms
  ADD CONSTRAINT classrooms_content_locale_check CHECK (content_locale IN ('en', 'th'));

ALTER TABLE classroom_members
  ADD COLUMN display_name text NOT NULL DEFAULT '',
  ADD COLUMN is_external boolean NOT NULL DEFAULT false;

ALTER TABLE assignments
  ADD COLUMN max_score double precision NOT NULL DEFAULT 100.0;

ALTER TABLE assignments
  ADD CONSTRAINT assignments_max_score_finite CHECK (
    max_score NOT IN ('NaN'::float8, 'Infinity'::float8, '-Infinity'::float8) AND max_score > 0.0
  );

-- migrate:down
ALTER TABLE assignments
  DROP CONSTRAINT assignments_max_score_finite,
  DROP COLUMN max_score;

ALTER TABLE classroom_members
  DROP COLUMN is_external,
  DROP COLUMN display_name;

ALTER TABLE classrooms
  DROP CONSTRAINT classrooms_content_locale_check,
  DROP COLUMN content_locale,
  DROP COLUMN description;
