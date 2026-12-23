-- migrate:up
-- Durable per-organization LLM call budget. Every model attempt reserves one call before the HTTP request, so the
-- cap survives daemon restarts and is shared by replicas. No earlier migration is modified.
CREATE TABLE llm_budget_usage (
  organization_id text NOT NULL,
  budget_period text NOT NULL,
  reserved_calls bigint NOT NULL DEFAULT 0,
  updated_at timestamptz NOT NULL DEFAULT now(),
  CONSTRAINT llm_budget_usage_pkey PRIMARY KEY (organization_id, budget_period),
  CONSTRAINT llm_budget_usage_nonneg CHECK (reserved_calls >= 0),
  CONSTRAINT llm_budget_usage_org_nonempty CHECK (length(btrim(organization_id)) > 0),
  CONSTRAINT llm_budget_usage_period_shape CHECK (budget_period ~ '^[0-9]{4}-[0-9]{2}$')
);

GRANT SELECT, INSERT, UPDATE ON llm_budget_usage TO cms_generator_app;

-- migrate:down
REVOKE ALL ON llm_budget_usage FROM cms_generator_app;
DROP TABLE llm_budget_usage;
