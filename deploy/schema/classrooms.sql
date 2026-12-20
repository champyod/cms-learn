-- A classroom is the group a teacher works in: no school above it, membership is many-to-many, and it is
-- the boundary a submission comparison runs inside (ADR 0068).
CREATE TABLE classrooms (
  id uuid PRIMARY KEY DEFAULT gen_random_uuid(),
  name text NOT NULL CHECK (length(btrim(name)) > 0),
  -- The administrator who created it opens the classroom; deleting it is the owner's action, never a
  -- cascade from another account.
  created_by uuid NOT NULL REFERENCES admin_accounts (id) ON DELETE RESTRICT,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT classrooms_name_per_creator UNIQUE (created_by, name)
);

-- One row per actor in a classroom. Exactly one of the two ids is set, the pattern elevations uses, because
-- an id alone cannot say which account table it names (ADR 0016).
CREATE TABLE classroom_members (
  classroom_id uuid NOT NULL REFERENCES classrooms (id) ON DELETE CASCADE,
  learner_id uuid REFERENCES learner_accounts (id) ON DELETE CASCADE,
  admin_id uuid REFERENCES admin_accounts (id) ON DELETE CASCADE,
  role classroom_role NOT NULL,
  joined_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT classroom_members_one_actor CHECK ((learner_id IS NULL) <> (admin_id IS NULL))
);

-- One membership per actor per classroom. A nullable pair cannot be a primary key, so each half is its own
-- unique index over the rows where it is present.
CREATE UNIQUE INDEX classroom_members_learner_idx ON classroom_members (classroom_id, learner_id)
  WHERE learner_id IS NOT NULL;
CREATE UNIQUE INDEX classroom_members_admin_idx ON classroom_members (classroom_id, admin_id)
  WHERE admin_id IS NOT NULL;
CREATE INDEX classroom_members_learner_lookup ON classroom_members (learner_id)
  WHERE learner_id IS NOT NULL;
