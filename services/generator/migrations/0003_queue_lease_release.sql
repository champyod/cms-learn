-- migrate:up
-- ADR 0091: a graceful SIGTERM releases a running lease back to queued, never to a terminal state.
CREATE OR REPLACE FUNCTION generation_job_moves_forward() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF OLD.state IN ('done', 'failed', 'cancelled') THEN
    IF NEW.state <> OLD.state OR NEW.claimed_by IS DISTINCT FROM OLD.claimed_by THEN
      RAISE EXCEPTION 'generation job % is %; it is finished and nothing reopens it', OLD.id, OLD.state
        USING ERRCODE = 'restrict_violation';
    END IF;
    RETURN NEW;
  END IF;
  IF NEW.state = OLD.state THEN
    RETURN NEW;
  END IF;
  IF (OLD.state = 'queued' AND NEW.state IN ('running', 'failed', 'cancelled')) OR
     (OLD.state = 'running' AND NEW.state IN ('queued', 'awaiting-evidence', 'done', 'failed', 'cancelled')) OR
     (OLD.state = 'awaiting-evidence' AND NEW.state IN ('done', 'failed', 'cancelled')) THEN
    RETURN NEW;
  END IF;
  RAISE EXCEPTION 'generation job % cannot move from % to %', OLD.id, OLD.state, NEW.state
    USING ERRCODE = 'check_violation';
END;
$$;

-- migrate:down
CREATE OR REPLACE FUNCTION generation_job_moves_forward() RETURNS trigger
LANGUAGE plpgsql
SET search_path = pg_catalog, public
AS $$
BEGIN
  IF OLD.state IN ('done', 'failed', 'cancelled') THEN
    IF NEW.state <> OLD.state OR NEW.claimed_by IS DISTINCT FROM OLD.claimed_by THEN
      RAISE EXCEPTION 'generation job % is %; it is finished and nothing reopens it', OLD.id, OLD.state
        USING ERRCODE = 'restrict_violation';
    END IF;
    RETURN NEW;
  END IF;
  IF NEW.state = OLD.state THEN
    RETURN NEW;
  END IF;
  IF (OLD.state = 'queued' AND NEW.state IN ('running', 'failed', 'cancelled')) OR
     (OLD.state = 'running' AND NEW.state IN ('awaiting-evidence', 'done', 'failed', 'cancelled')) OR
     (OLD.state = 'awaiting-evidence' AND NEW.state IN ('done', 'failed', 'cancelled')) THEN
    RETURN NEW;
  END IF;
  RAISE EXCEPTION 'generation job % cannot move from % to %', OLD.id, OLD.state, NEW.state
    USING ERRCODE = 'check_violation';
END;
$$;
