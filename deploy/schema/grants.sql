-- Every group a service works through needs the schema itself before any table grant matters. The generator and the
-- certifier were granted tables in generation.sql and never this, which a superuser's `SET ROLE` hides: the owner holds it.
GRANT USAGE ON SCHEMA public TO cmslearn_app, cmslearn_judge, cmslearn_generator, cmslearn_certifier, cmslearn_backup,
  cmslearn_migrate;

GRANT SELECT, INSERT, UPDATE ON learner_accounts, admin_accounts, system_accounts, roles, sessions TO cmslearn_app;
-- The administrator's own list of schools: the same pattern as the account tables above, so a school can be
-- added without a rebuild and no new role is introduced (ADR 0065).
GRANT SELECT, INSERT, UPDATE ON organisations TO cmslearn_app;
-- DELETE as well, because a successful sign-in clears the row rather than storing a zero the check refuses.
GRANT SELECT, INSERT, UPDATE, DELETE ON sign_in_failures TO cmslearn_app;
GRANT SELECT, INSERT, DELETE ON admin_roles, role_capabilities TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE ON elevations TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE ON learner_tokens TO cmslearn_app;
-- A classroom is the group a comparison runs in, and the app is the only end that writes it (ADR 0068).
GRANT SELECT, INSERT, UPDATE, DELETE ON classrooms, classroom_members TO cmslearn_app;
GRANT USAGE ON TYPE classroom_role TO cmslearn_app;

GRANT SELECT, INSERT, UPDATE, DELETE ON settings TO cmslearn_app;
GRANT SELECT ON settings_meta TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE ON settings_plans TO cmslearn_app;

GRANT SELECT ON settings_audit TO cmslearn_app;
GRANT SELECT, INSERT ON audit_events TO cmslearn_app;

GRANT SELECT ON settings, settings_meta TO cmslearn_judge;

GRANT SELECT, INSERT, UPDATE, DELETE ON topics, tasks, task_topics, task_statements,
  task_examples TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON task_visibility TO cmslearn_app;
GRANT SELECT ON task_visibility TO cmslearn_judge;
GRANT SELECT, INSERT, UPDATE ON content_seed TO cmslearn_app;
-- A file-kind field holds an artefact id (ADR 0027 §5), so the panel resolves that id to the object's key and
-- digest; the validation trigger reads the same columns, as the role that wrote the field.
GRANT SELECT (id, object_key, digest) ON generation_artefacts TO cmslearn_app;

GRANT SELECT, INSERT, UPDATE, DELETE ON tracks, track_stages, stage_tags TO cmslearn_app;
-- The rung list is content the service writes once (the seed) and every page reads (the meter, the filter),
-- so the app role needs both halves of it; a learner's own rung is on learner_accounts, already granted.
GRANT SELECT, INSERT, UPDATE, DELETE ON levels, level_titles TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON progress TO cmslearn_app;
-- The judge is the end that learns the verdict, so it is the end that can record the solve (ADR 0022).
GRANT SELECT, INSERT, UPDATE ON progress TO cmslearn_judge;

GRANT SELECT ON task_types, task_field_defs TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON task_field_defs TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON task_types TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON task_field_values TO cmslearn_app;
-- The comparison rows are written by the job that measures them and read by the classroom's review route.
GRANT SELECT, INSERT, UPDATE, DELETE ON submission_comparisons TO cmslearn_app;
GRANT USAGE ON TYPE task_field_kind TO cmslearn_app;
GRANT SELECT, INSERT, UPDATE, DELETE ON submissions TO cmslearn_app;
GRANT SELECT, UPDATE ON submissions TO cmslearn_judge;

GRANT SELECT ON tasks, task_examples TO cmslearn_judge;

GRANT USAGE, SELECT ON ALL SEQUENCES IN SCHEMA public TO cmslearn_app;
ALTER DEFAULT PRIVILEGES IN SCHEMA public GRANT USAGE, SELECT ON SEQUENCES TO cmslearn_app;

ALTER TABLE settings ENABLE ROW LEVEL SECURITY;

CREATE POLICY settings_app_all ON settings
  FOR ALL TO cmslearn_app
  USING (true) WITH CHECK (true);

CREATE POLICY settings_judge_read ON settings
  FOR SELECT TO cmslearn_judge
  USING (tier <> 'secret');

REVOKE ALL ON FUNCTION settings_write_audit() FROM PUBLIC;
REVOKE ALL ON FUNCTION settings_bump_version() FROM PUBLIC;
REVOKE ALL ON FUNCTION current_actor() FROM PUBLIC;
GRANT EXECUTE ON FUNCTION current_actor() TO cmslearn_app;
