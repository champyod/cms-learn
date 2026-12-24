# Shared build image for the eight service definitions. Base image is digest-pinned.
# Every service maps to a real CMake executable target listed in deploy/services/targets.json.
FROM gcc:16.2.0-trixie@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb

ARG SERVICE=gateway

WORKDIR /src
COPY . .

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates cmake curl libbrotli-dev libc-ares-dev libcurl4-openssl-dev \
      libgrpc++-dev libjsoncpp-dev libpq-dev libprotobuf-dev libsodium-dev libspdlog-dev \
      libssl-dev pkg-config procps protobuf-compiler protobuf-compiler-grpc uuid-dev \
      zlib1g-dev \
 && rm -rf /var/lib/apt/lists/*

RUN curl -fsSL https://github.com/an-tao/trantor/archive/v1.5.28.tar.gz -o /tmp/trantor.tar.gz \
 && echo "12944d5acf2d4e9b1106319080f31515aa46ba6eed4339d960bc79b10576cf4ff5d86e70687632f1efe4ccf1f4f6b6049ca181df8532428f66f2a1071f3412d5  /tmp/trantor.tar.gz" | sha512sum -c - \
 && curl -fsSL https://github.com/drogonframework/drogon/archive/v1.9.14.tar.gz -o /tmp/drogon.tar.gz \
 && echo "19108dc00cfe0ca46eb45e1c47808ba742f41626407ced322202c417a1ce159e787fbe54c435c6543790df6ee97447875555d4a81cfcfd55bb82a2778e57cf4b  /tmp/drogon.tar.gz" | sha512sum -c - \
 && curl -fsSL https://github.com/tree-sitter/tree-sitter/archive/v0.26.9.tar.gz -o /tmp/tree-sitter.tar.gz \
 && echo "65ba2302c418516518bef6bffdce0cec49eea00faf178e8aa57b18b6e6158efaf9841f34e7da087520333e2409c0d392ad4b71ff2b43e05a5f56dd5c64c07ec9  /tmp/tree-sitter.tar.gz" | sha512sum -c - \
 && curl -fsSL https://github.com/tree-sitter/tree-sitter-c/archive/v0.24.1.tar.gz -o /tmp/tree-sitter-c.tar.gz \
 && echo "51cf052230ee835d4ae5e6c5adb24aeaeba3b4f106aceefaf4000bd0e57321946f1b3e3b0f9ea71d1c17a618604c6c7269c80c3ecc5ca17e22c883ff5ce4c304  /tmp/tree-sitter-c.tar.gz" | sha512sum -c - \
 && mkdir -p /tmp/trantor-src /tmp/drogon-src /tmp/tree-sitter-src /tmp/tree-sitter-c-src \
 && tar -xzf /tmp/trantor.tar.gz -C /tmp/trantor-src --strip-components=1 \
 && tar -xzf /tmp/drogon.tar.gz -C /tmp/drogon-src --strip-components=1 \
 && tar -xzf /tmp/tree-sitter.tar.gz -C /tmp/tree-sitter-src --strip-components=1 \
 && tar -xzf /tmp/tree-sitter-c.tar.gz -C /tmp/tree-sitter-c-src --strip-components=1 \
 && cmake -S /tmp/trantor-src -B /tmp/trantor-src/build -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
 && cmake --build /tmp/trantor-src/build -j"$(nproc)" \
 && cmake --install /tmp/trantor-src/build \
 && cmake -S /tmp/drogon-src -B /tmp/drogon-src/build -DCMAKE_BUILD_TYPE=Release \
      -DUSE_SUBMODULE=OFF -DBUILD_SHARED_LIBS=OFF -DBUILD_CTL=OFF -DBUILD_EXAMPLES=OFF \
      -DBUILD_TESTING=OFF -DBUILD_ORM=OFF -DBUILD_POSTGRESQL=OFF -DBUILD_MYSQL=OFF \
      -DBUILD_SQLITE=OFF -DBUILD_REDIS=OFF -DBUILD_YAML_CONFIG=OFF \
 && cmake --build /tmp/drogon-src/build -j"$(nproc)" \
 && cmake --install /tmp/drogon-src/build \
 && cmake -S /tmp/tree-sitter-src -B /tmp/tree-sitter-src/build -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_SHARED_LIBS=OFF \
 && cmake --build /tmp/tree-sitter-src/build -j"$(nproc)" \
 && cmake --install /tmp/tree-sitter-src/build \
 && gcc -O2 -fPIC -I/tmp/tree-sitter-c-src/src -c /tmp/tree-sitter-c-src/src/parser.c \
      -o /tmp/tree-sitter-c.o \
 && install -d /usr/local/lib /usr/local/include/tree_sitter \
 && ar rcs /usr/local/lib/libtree-sitter-c.a /tmp/tree-sitter-c.o \
 && install -m 0644 /tmp/tree-sitter-c-src/bindings/c/tree_sitter/tree-sitter-c.h \
      /usr/local/include/tree_sitter/tree-sitter-c.h \
 && install -Dm0644 /tmp/trantor-src/License /usr/local/share/doc/trantor/LICENSE \
 && install -Dm0644 /tmp/drogon-src/LICENSE /usr/local/share/doc/drogon/LICENSE \
 && install -Dm0644 /tmp/tree-sitter-src/LICENSE /usr/local/share/doc/tree-sitter/LICENSE \
 && install -Dm0644 /tmp/tree-sitter-c-src/LICENSE /usr/local/share/doc/tree-sitter-c/LICENSE \
 && rm -rf /tmp/trantor-src /tmp/drogon-src /tmp/tree-sitter-src /tmp/tree-sitter-c-src \
      /tmp/trantor.tar.gz /tmp/drogon.tar.gz /tmp/tree-sitter.tar.gz /tmp/tree-sitter-c.tar.gz \
      /tmp/tree-sitter-c.o

RUN case "${SERVICE}" in \
      gateway) target=cms_gateway_server; artifact=cms_gateway_server; bin=cms_gateway; standalone=ON ;; \
      judge) target=cms_judge_worker; artifact=cms_judge_worker; bin=cms_judge; standalone=ON ;; \
      generator) target=cms_generate_daemon; artifact=cms_generate_daemon; bin=cms_generator; standalone=OFF ;; \
      auth) target=cms_auth_service; artifact=cms_auth; bin=cms_auth; standalone=ON ;; \
      control) target=cms_control_service; artifact=cms_control; bin=cms_control; standalone=ON ;; \
      bank) target=cms_bank_service; artifact=cms_bank; bin=cms_bank; standalone=ON ;; \
      classroom) target=cms_classroom_service; artifact=cms_classroom; bin=cms_classroom; standalone=ON ;; \
      submission) target=cms_submission_service; artifact=cms_submission; bin=cms_submission; standalone=ON ;; \
      *) echo "unknown SERVICE '${SERVICE}'" >&2; exit 1 ;; \
    esac \
 && cmake -S . -B /src/build-service -DCMAKE_BUILD_TYPE=Release \
      -DCMS_WAVE1_STANDALONE="${standalone}" -DCMS_WITH_API=OFF -DCMS_WITH_JUDGE=OFF \
      -DCMS_BUILD_TESTS=OFF -DCMAKE_CXX_COMPILER=g++ \
      -DCMAKE_CXX_FLAGS="-I/usr/include/jsoncpp" \
 && cmake --build /src/build-service --target "${target}" -j"$(nproc)" \
 && binary="$(find /src/build-service -type f -name "${artifact}" -perm -u+x | head -n 1)" \
 && test -n "${binary}" \
 && install -m 0555 "${binary}" "/usr/local/bin/${bin}"

RUN mkdir -p /usr/local/share/cms-learn/web \
 && cp -a /src/web/public /usr/local/share/cms-learn/web/public

COPY deploy/services/entrypoint.sh /usr/local/bin/cms-entrypoint.sh
RUN chmod 0555 /usr/local/bin/cms-entrypoint.sh

USER 10001:10001
ENTRYPOINT ["/usr/local/bin/cms-entrypoint.sh"]
