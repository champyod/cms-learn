# Workspace entry points.
#
# This builds and checks the C++ artifacts and drives local dev stack bring-up. Production
# deployment stays with `deploy/docker-compose.yml` (plus opt-in `deploy/docker-compose.apm.yml`).

BUILD_DIR ?= build
BUILD_TYPE ?= RelWithDebInfo
CMAKE ?= cmake
CTEST ?= ctest
CARGO ?= cargo
DOCKER_COMPOSE ?= docker compose
DEV_COMPOSE_ARGS := -f deploy/docker-compose.yml -f deploy/docker-compose.dev.yml --env-file deploy/.env

.DEFAULT_GOAL := help

.PHONY: help configure build test gate dev-bootstrap dev-up dev-down clean

help:
	@printf '%s\n' \
	  'configure      generate the build tree' \
	  'build          compile the workspace' \
	  'test           run the C++ tests' \
	  'gate           run every repository gate' \
	  'dev-bootstrap  generate ephemeral local deploy/.env and deploy/secrets/*' \
	  'dev-up         bootstrap and start the local dev stack (obs-lean)' \
	  'dev-down       stop the local dev stack' \
	  'clean          remove build outputs'

configure:
	$(CMAKE) -S . -B $(BUILD_DIR) -DCMAKE_BUILD_TYPE=$(BUILD_TYPE)

build: configure
	$(CMAKE) --build $(BUILD_DIR) --parallel

test: build
	$(CTEST) --test-dir $(BUILD_DIR) --output-on-failure

gate: test
	bun run gate:all
	bash tools/check-scaffold.sh

dev-bootstrap:
	bash scripts/dev-bootstrap.sh

dev-up: dev-bootstrap
	$(DOCKER_COMPOSE) $(DEV_COMPOSE_ARGS) --profile obs-lean up -d

dev-down:
	$(DOCKER_COMPOSE) $(DEV_COMPOSE_ARGS) --profile obs-lean down

clean:
	$(CMAKE) -E rm -rf $(BUILD_DIR)
