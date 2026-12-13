-- Apply in this order: dependencies first.
-- levels.sql runs before authority.sql because a learner account names the level it works at.
\i types.sql
\i levels.sql
\i authority.sql
\i classrooms.sql
\i tokens.sql
\i audit.sql
\i model.sql
\i settings.sql
\i settings_functions.sql
\i settings_triggers.sql
\i content.sql
\i fields.sql
\i generation.sql
\i visibility.sql
\i curriculum.sql
\i progress.sql
\i submissions.sql
\i comparisons.sql
\i grants.sql
