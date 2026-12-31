-- migrate:up
-- Trusted organization membership source for classroom authorization: creating an organization
-- enrolls the creating administrator as its owner; organization owners may create classrooms.

CREATE TABLE organization_members (
  organization_id uuid NOT NULL,
  principal_id uuid NOT NULL,
  role text NOT NULL,
  created_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT organization_members_pkey PRIMARY KEY (organization_id, principal_id),
  CONSTRAINT organization_members_organization_fkey FOREIGN KEY (organization_id)
    REFERENCES organizations (id) ON DELETE CASCADE,
  CONSTRAINT organization_members_role_check CHECK (role IN ('owner', 'teacher'))
);

CREATE INDEX organization_members_principal_idx ON organization_members (principal_id);

GRANT SELECT, INSERT, UPDATE, DELETE ON organization_members TO cms_classroom_app;

-- migrate:down
DROP TABLE organization_members;
