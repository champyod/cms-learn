-- migrate:up
-- ADR 0094: normalize task revision translations out of fixed *_en/*_th columns so adding
-- additional BCP-47 content locales requires zero schema, trigger, or proto migrations.

CREATE TABLE task_revision_translations (
  task_id text NOT NULL,
  task_version integer NOT NULL,
  locale_tag text NOT NULL,
  title text NOT NULL,
  statement_html text NOT NULL DEFAULT '',
  CONSTRAINT task_revision_translations_pkey PRIMARY KEY (task_id, task_version, locale_tag),
  CONSTRAINT task_revision_translations_revision_fkey
    FOREIGN KEY (task_id, task_version) REFERENCES task_revisions (task_id, task_version)
    ON DELETE RESTRICT,
  CONSTRAINT task_revision_translations_locale_tag_check
    CHECK (length(locale_tag) BETWEEN 2 AND 64 AND locale_tag ~ '^[a-z]{2,3}(-[A-Za-z0-9]{2,8})*$'),
  CONSTRAINT task_revision_translations_title_nonempty
    CHECK (length(btrim(title)) > 0)
);

-- Backfill existing English and Thai columns before attaching the immutability trigger.
INSERT INTO task_revision_translations (task_id, task_version, locale_tag, title, statement_html)
SELECT task_id, task_version, 'en', title_en, statement_en_html
  FROM task_revisions
 WHERE length(btrim(title_en)) > 0
ON CONFLICT (task_id, task_version, locale_tag) DO NOTHING;

INSERT INTO task_revision_translations (task_id, task_version, locale_tag, title, statement_html)
SELECT task_id, task_version, 'th', title_th, statement_th_html
  FROM task_revisions
 WHERE length(btrim(title_th)) > 0
ON CONFLICT (task_id, task_version, locale_tag) DO NOTHING;

CREATE FUNCTION task_revision_translation_immutable() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
DECLARE
  parent_status text;
BEGIN
  IF TG_OP IN ('UPDATE', 'DELETE') THEN
    SELECT status INTO parent_status
      FROM task_revisions
     WHERE task_id = OLD.task_id AND task_version = OLD.task_version;
    IF parent_status IN ('certified', 'published') THEN
      RAISE EXCEPTION 'task_revision_translations for % v% is %; snapshot translations cannot be modified or deleted',
        OLD.task_id, OLD.task_version, parent_status
        USING ERRCODE = 'restrict_violation';
    END IF;
  END IF;
  IF TG_OP IN ('INSERT', 'UPDATE') THEN
    SELECT status INTO parent_status
      FROM task_revisions
     WHERE task_id = NEW.task_id AND task_version = NEW.task_version;
    IF parent_status IN ('certified', 'published') THEN
      RAISE EXCEPTION 'task_revision_translations for % v% is %; snapshot translations cannot be inserted or moved into a locked revision',
        NEW.task_id, NEW.task_version, parent_status
        USING ERRCODE = 'restrict_violation';
    END IF;
  END IF;
  IF TG_OP = 'DELETE' THEN
    RETURN OLD;
  END IF;
  RETURN NEW;
END;
$$;

CREATE TRIGGER task_revision_translations_immutable
  BEFORE INSERT OR UPDATE OR DELETE ON task_revision_translations
  FOR EACH ROW EXECUTE FUNCTION task_revision_translation_immutable();

GRANT SELECT, INSERT, UPDATE ON task_revision_translations TO cms_bank_app;

-- migrate:down
DROP TRIGGER IF EXISTS task_revision_translations_immutable ON task_revision_translations;
DROP FUNCTION IF EXISTS task_revision_translation_immutable();
DROP TABLE IF EXISTS task_revision_translations;
