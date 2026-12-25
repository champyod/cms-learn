-- Cluster bootstrap for cms-learn PostgreSQL (requires PostgreSQL 15+ for UNIQUE NULLS NOT DISTINCT).
-- 6 logical databases, 6 migrator roles, 6 least-privilege runtime app roles, and 1 append-only
-- audit writer role.
--
-- IMPORTANT: `gateway` and `judge` intentionally hold ZERO PostgreSQL roles or credentials.
--   - `gateway` talks exclusively to backend services via gRPC (mTLS + PASETO v4.public) and NATS.
--   - `judge` consumes jobs from NATS CMS_JUDGE_JOBS, reads immutable bundles from Garage S3,
--     and emits verdicts to NATS CMS_JUDGE_EVENTS.
--
-- SECURITY: Load passwords from stdin or a mode-0400 secret file (using `\set` commands piped to
-- `psql -v ON_ERROR_STOP=1 -f -`) rather than passing secrets via `-v` argv flags that leak in
-- process listings or shell history. No password literal lives in this file.
--
-- NO blanket ALTER DEFAULT PRIVILEGES GRANT DML is configured anywhere in this file. Each
-- migration explicitly grants the exact minimum privileges needed on each table and sequence,
-- keeping append-only/immutable tables and dbmate's `schema_migrations` strictly protected.

\set ON_ERROR_STOP on

-- Frozen single-database plan template roles (NOLOGIN): deploy/schema and deploy/plan grant to these
-- names, so a scratch plan template applies against a fresh cluster. All six cannot connect and hold no
-- login credential; the per-service cms_*_app roles below are the runtime identities.
CREATE ROLE cmslearn_app NOLOGIN;
CREATE ROLE cmslearn_judge NOLOGIN;
CREATE ROLE cmslearn_certifier NOLOGIN;
CREATE ROLE cmslearn_generator NOLOGIN;
CREATE ROLE cmslearn_backup NOLOGIN;
CREATE ROLE cmslearn_migrate NOLOGIN;

-- Migrator roles (DDL owners used only by dbmate during controlled migration windows).
CREATE ROLE cms_auth_migrator WITH LOGIN PASSWORD :'auth_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_control_migrator WITH LOGIN PASSWORD :'control_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_bank_migrator WITH LOGIN PASSWORD :'bank_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_classroom_migrator WITH LOGIN PASSWORD :'classroom_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_submission_migrator WITH LOGIN PASSWORD :'submission_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_generator_migrator WITH LOGIN PASSWORD :'generator_migrator_password' CONNECTION LIMIT 2 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;

-- Runtime application roles (least-privilege DML granted explicitly per table in migrations).
CREATE ROLE cms_auth_app WITH LOGIN PASSWORD :'auth_app_password' CONNECTION LIMIT 20 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_control_app WITH LOGIN PASSWORD :'control_app_password' CONNECTION LIMIT 10 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_bank_app WITH LOGIN PASSWORD :'bank_app_password' CONNECTION LIMIT 20 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_classroom_app WITH LOGIN PASSWORD :'classroom_app_password' CONNECTION LIMIT 15 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_submission_app WITH LOGIN PASSWORD :'submission_app_password' CONNECTION LIMIT 25 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;
CREATE ROLE cms_generator_app WITH LOGIN PASSWORD :'generator_app_password' CONNECTION LIMIT 8 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;

-- Dedicated append-only writer for cms_control.audit.audit_log partitions (INSERT and SELECT only).
CREATE ROLE cms_control_audit_writer WITH LOGIN PASSWORD :'control_audit_writer_password' CONNECTION LIMIT 4 NOSUPERUSER NOCREATEDB NOCREATEROLE NOINHERIT;

-- Cluster-level timeout guards preventing runaway queries or wedged transactions.
ALTER ROLE cms_auth_app SET statement_timeout = '5s';
ALTER ROLE cms_auth_app SET idle_in_transaction_session_timeout = '10s';
ALTER ROLE cms_auth_app SET lock_timeout = '2s';

ALTER ROLE cms_control_app SET statement_timeout = '10s';
ALTER ROLE cms_control_app SET idle_in_transaction_session_timeout = '15s';
ALTER ROLE cms_control_app SET lock_timeout = '3s';

ALTER ROLE cms_control_audit_writer SET statement_timeout = '5s';
ALTER ROLE cms_control_audit_writer SET idle_in_transaction_session_timeout = '5s';
ALTER ROLE cms_control_audit_writer SET lock_timeout = '3s';

ALTER ROLE cms_bank_app SET statement_timeout = '10s';
ALTER ROLE cms_bank_app SET idle_in_transaction_session_timeout = '15s';
ALTER ROLE cms_bank_app SET lock_timeout = '3s';

ALTER ROLE cms_classroom_app SET statement_timeout = '15s';
ALTER ROLE cms_classroom_app SET idle_in_transaction_session_timeout = '15s';
ALTER ROLE cms_classroom_app SET lock_timeout = '3s';

ALTER ROLE cms_submission_app SET statement_timeout = '10s';
ALTER ROLE cms_submission_app SET idle_in_transaction_session_timeout = '15s';
ALTER ROLE cms_submission_app SET lock_timeout = '3s';

ALTER ROLE cms_generator_app SET statement_timeout = '30s';
ALTER ROLE cms_generator_app SET idle_in_transaction_session_timeout = '30s';
ALTER ROLE cms_generator_app SET lock_timeout = '5s';

-- Logical databases owned by each service's migrator role.
CREATE DATABASE cms_auth OWNER cms_auth_migrator ENCODING 'UTF8' TEMPLATE template0;
CREATE DATABASE cms_control OWNER cms_control_migrator ENCODING 'UTF8' TEMPLATE template0;
CREATE DATABASE cms_bank OWNER cms_bank_migrator ENCODING 'UTF8' TEMPLATE template0;
CREATE DATABASE cms_classroom OWNER cms_classroom_migrator ENCODING 'UTF8' TEMPLATE template0;
CREATE DATABASE cms_submission OWNER cms_submission_migrator ENCODING 'UTF8' TEMPLATE template0;
CREATE DATABASE cms_generator OWNER cms_generator_migrator ENCODING 'UTF8' TEMPLATE template0;

-- Lock down PUBLIC access across every database and schema.
REVOKE ALL ON DATABASE cms_auth FROM PUBLIC;
REVOKE ALL ON DATABASE cms_control FROM PUBLIC;
REVOKE ALL ON DATABASE cms_bank FROM PUBLIC;
REVOKE ALL ON DATABASE cms_classroom FROM PUBLIC;
REVOKE ALL ON DATABASE cms_submission FROM PUBLIC;
REVOKE ALL ON DATABASE cms_generator FROM PUBLIC;

GRANT CONNECT ON DATABASE cms_auth TO cms_auth_migrator, cms_auth_app;
GRANT CONNECT ON DATABASE cms_control TO cms_control_migrator, cms_control_app, cms_control_audit_writer;
GRANT CONNECT ON DATABASE cms_bank TO cms_bank_migrator, cms_bank_app;
GRANT CONNECT ON DATABASE cms_classroom TO cms_classroom_migrator, cms_classroom_app;
GRANT CONNECT ON DATABASE cms_submission TO cms_submission_migrator, cms_submission_app;
GRANT CONNECT ON DATABASE cms_generator TO cms_generator_migrator, cms_generator_app;

\connect cms_auth
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_auth_migrator;
GRANT USAGE ON SCHEMA public TO cms_auth_app;

\connect cms_control
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_control_migrator;
GRANT USAGE ON SCHEMA public TO cms_control_app;
-- Dedicated schema isolating append-only audit_log and its partitions from public defaults.
CREATE SCHEMA audit AUTHORIZATION cms_control_migrator;
REVOKE ALL ON SCHEMA audit FROM PUBLIC;
GRANT USAGE ON SCHEMA audit TO cms_control_app, cms_control_audit_writer;

\connect cms_bank
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_bank_migrator;
GRANT USAGE ON SCHEMA public TO cms_bank_app;

\connect cms_classroom
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_classroom_migrator;
GRANT USAGE ON SCHEMA public TO cms_classroom_app;

\connect cms_submission
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_submission_migrator;
GRANT USAGE ON SCHEMA public TO cms_submission_app;

\connect cms_generator
REVOKE CREATE ON SCHEMA public FROM PUBLIC;
GRANT USAGE, CREATE ON SCHEMA public TO cms_generator_migrator;
GRANT USAGE ON SCHEMA public TO cms_generator_app;
