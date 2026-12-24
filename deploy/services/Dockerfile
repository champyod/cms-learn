# Shared build image for the service definitions. Base image is digest-pinned.
# Buildability is honest: only gateway, judge, and generator have executable CMake targets today;
# auth, control, bank, classroom, and submission fail loudly with a named gap instead of producing
# an image containing nothing runnable (see deploy/services/targets.json and deploy/README.md).
FROM gcc:16.2.0-trixie@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb

ARG SERVICE=gateway

WORKDIR /src
COPY . .

RUN apt-get update \
 && apt-get install -y --no-install-recommends curl ca-certificates procps \
 && rm -rf /var/lib/apt/lists/*

RUN case "${SERVICE}" in \
      gateway) target=cms_gateway_server; bin=cms_gateway; standalone=ON ;; \
      judge) target=cms_judge_worker; bin=cms_judge; standalone=ON ;; \
      generator) target=cms_generate_daemon; bin=cms_generator; standalone=OFF ;; \
      auth|control|bank|classroom|submission) \
        echo "service ${SERVICE} has no executable CMake target yet (library/tests only); image is not buildable" >&2; \
        exit 1 ;; \
      *) echo "unknown SERVICE '${SERVICE}'" >&2; exit 1 ;; \
    esac \
 && cmake -S . -B /src/build-service -DCMAKE_BUILD_TYPE=Release \
      -DCMS_WAVE1_STANDALONE="${standalone}" -DCMS_WITH_API=OFF -DCMS_WITH_JUDGE=OFF \
      -DCMS_BUILD_TESTS=OFF -DCMAKE_CXX_COMPILER=g++ \
 && cmake --build /src/build-service --target "${target}" -j"$(nproc)" \
 && install -m 0555 "/src/build-service/${target}" "/usr/local/bin/${bin}"

COPY deploy/services/entrypoint.sh /usr/local/bin/cms-entrypoint.sh
RUN chmod 0555 /usr/local/bin/cms-entrypoint.sh

USER 10001:10001
ENTRYPOINT ["/usr/local/bin/cms-entrypoint.sh"]
