# Shared build image for the eight service definitions. Base image is digest-pinned.
# Every service maps to a real CMake executable target listed in deploy/services/targets.json.
FROM gcc:16.2.0-trixie@sha256:07280eb2e744f1b7a2d8d4a3894c089ea07266c109758afc388a634bd098e4eb

ARG SERVICE=gateway

WORKDIR /src
COPY . .

# Judge/generator toolchains: GCC 16.2.0 and g++ from the base image, plus Debian trixie packages
# python3 3.13.5-1, pypy3 7.3.19+dfsg-2, openjdk-21-jdk-headless 21.0.13.1+2-1~deb13u1 and
# rustc 1.85.1+dfsg1-1+deb13u1. nsjail builds with bison, flex and libnl-route-3.
RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      bison ca-certificates cmake curl flex libbrotli-dev libc-ares-dev libcurl4-openssl-dev \
      libgrpc++-dev libjsoncpp-dev libnl-route-3-dev libpq-dev libprotobuf-dev libsodium-dev \
      libspdlog-dev libssl-dev openjdk-21-jdk-headless pkg-config procps protobuf-compiler \
      protobuf-compiler-grpc pypy3 python3 rustc uuid-dev zlib1g-dev \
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
 && patch -d /tmp/drogon-src -p1 < /src/vcpkg-ports/drogon/0001-vcpkg.patch \
 && patch -d /tmp/drogon-src -p1 < /src/vcpkg-ports/drogon/0002-drogon-config.patch \
 && patch -d /tmp/drogon-src -p1 < /src/vcpkg-ports/drogon/0004-db-client-teardown.patch \
 && cmake -S /tmp/trantor-src -B /tmp/trantor-src/build -DCMAKE_BUILD_TYPE=Release \
      -DBUILD_SHARED_LIBS=OFF -DBUILD_TESTING=OFF \
 && cmake --build /tmp/trantor-src/build -j"$(nproc)" \
 && cmake --install /tmp/trantor-src/build \
 && cmake -S /tmp/drogon-src -B /tmp/drogon-src/build -DCMAKE_BUILD_TYPE=Release \
      -DUSE_SUBMODULE=OFF -DBUILD_SHARED_LIBS=OFF -DBUILD_CTL=OFF -DBUILD_EXAMPLES=OFF \
      -DBUILD_TESTING=OFF -DBUILD_ORM=ON -DBUILD_POSTGRESQL=ON -DBUILD_MYSQL=OFF \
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

# Generator-only libraries: simdjson 5.1.0 and sqlpp23 0.70. Both are source-pinned (SHA-512) and
# installed under /usr/local so the generator's CMake finds their config packages beside Drogon.
RUN if [ "${SERVICE}" = generator ]; then \
      set -e; \
      simdjson_sha512=e166657fdb4a80796ff7991c298aeaab0296dc2a4f8bf3a95a8bde2dbf0eda9cf5e967a6d3bfd140fde4458ba8bf2690dd089edefa82b9033b1da325a1173915; \
      sqlpp23_sha512=1e2229a39f5fabcaa597c3d6a86d6457703c3e69309b93dc7cba4e3bad7540d23be3c1a225205dec0ab526cfbc8bf7e819ce1dbebf123bfaa78dbae85f060ab8; \
      curl -fsSL https://github.com/simdjson/simdjson/archive/v5.1.0.tar.gz -o /tmp/simdjson.tar.gz; \
      echo "${simdjson_sha512}  /tmp/simdjson.tar.gz" | sha512sum -c -; \
      curl -fsSL https://github.com/rbock/sqlpp23/archive/0.70.tar.gz -o /tmp/sqlpp23.tar.gz; \
      echo "${sqlpp23_sha512}  /tmp/sqlpp23.tar.gz" | sha512sum -c -; \
      mkdir -p /tmp/simdjson-src /tmp/sqlpp23-src; \
      tar -xzf /tmp/simdjson.tar.gz -C /tmp/simdjson-src --strip-components=1; \
      tar -xzf /tmp/sqlpp23.tar.gz -C /tmp/sqlpp23-src --strip-components=1; \
      cmake -S /tmp/simdjson-src -B /tmp/simdjson-src/build -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_SHARED_LIBS=OFF -DSIMDJSON_DEVELOPER_MODE=OFF \
        -DSIMDJSON_SANITIZE_UNDEFINED=OFF -DSIMDJSON_SANITIZE=OFF \
        -DSIMDJSON_SANITIZE_THREADS=OFF -DSIMDJSON_DEVELOPMENT_CHECKS=OFF \
        -DSIMDJSON_VERBOSE_LOGGING=OFF -DSIMDJSON_EXCEPTIONS=OFF \
        -DSIMDJSON_ENABLE_THREADS=OFF -DSIMDJSON_DISABLE_DEPRECATED_API=ON \
        -DSIMDJSON_SKIPUTF8VALIDATION=OFF; \
      cmake --build /tmp/simdjson-src/build -j"$(nproc)"; \
      cmake --install /tmp/simdjson-src/build; \
      cmake -S /tmp/sqlpp23-src -B /tmp/sqlpp23-src/build -DCMAKE_BUILD_TYPE=Release \
        -DBUILD_TESTING=OFF; \
      cmake --install /tmp/sqlpp23-src/build; \
      install -Dm0644 /tmp/simdjson-src/LICENSE /usr/local/share/doc/simdjson/LICENSE; \
      install -Dm0644 /tmp/sqlpp23-src/LICENSE /usr/local/share/doc/sqlpp23/LICENSE; \
      rm -rf /tmp/simdjson-src /tmp/sqlpp23-src /tmp/simdjson.tar.gz /tmp/sqlpp23.tar.gz; \
    fi

# Generator-only S3 client: AWS SDK for C++ 1.11.900 with BUILD_DEPS=ON, pinned by release tag and
# commit; only s3 and its core runtime are built, statically linked into the generator binaries.
RUN if [ "${SERVICE}" = generator ]; then \
      set -e; \
      git clone --depth 1 --branch 1.11.900 --recurse-submodules --shallow-submodules \
        https://github.com/aws/aws-sdk-cpp.git /tmp/aws-sdk-cpp; \
      test "$(git -C /tmp/aws-sdk-cpp rev-parse HEAD)" = 51167b10e1e8818efb5fd57be6f8ce09e4bcd79d; \
      cmake -S /tmp/aws-sdk-cpp -B /tmp/aws-sdk-cpp/build -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr/local -DBUILD_SHARED_LIBS=OFF -DBUILD_ONLY=s3 \
        -DBUILD_DEPS=ON -DENABLE_TESTING=OFF -DENABLE_UNITY_BUILD=ON \
        -DENABLE_OPENSSL_ENCRYPTION=ON -DAWS_SDK_WARNINGS_ARE_ERRORS=OFF; \
      cmake --build /tmp/aws-sdk-cpp/build -j"$(nproc)"; \
      cmake --install /tmp/aws-sdk-cpp/build; \
      install -Dm0644 /tmp/aws-sdk-cpp/LICENSE /usr/local/share/doc/aws-sdk-cpp/LICENSE; \
      rm -rf /tmp/aws-sdk-cpp; \
    fi

# The AWS SDK 1.11.900 config exports ZLIB::ZLIB and CURL targets without finding those packages
# first (the registry port carries the same find_dependency fix); add both to the installed config.
RUN if [ "${SERVICE}" = generator ]; then \
      sed -i '/^include(CMakeFindDependencyMacro)$/a find_dependency(ZLIB)\nfind_dependency(CURL)' \
        /usr/local/lib/cmake/aws-cpp-sdk-core/aws-cpp-sdk-core-config.cmake; \
    fi

# nsjail 3.4 (commit 079d70dda4aa1edd9512cfd25ff1e47e316dc355) with
# Kafel 3.4 (commit 1af0975af45ca4404f357b9a4e1636f53a01bfd3), built into /usr/sbin/nsjail
# for the judge sandbox and the generator's sandbox; Kafel is linked statically into the binary.
RUN nsjail_sha512=2dc1e158dbbea43fe8255654cf0726204d8c69a33f7e01b38b559bf33bff71626bd7808d0763a196784969a8d79a473ab594a39584f2a8f18efb503c38968fe9 \
 && kafel_sha512=521ab57afd6fb21dfff9d2ce20e316007b0dbff952cabc6e86a8071300a6c47351c7fe151c9c8db0c59fa3a27ca45b34934c029a3325252a2cef1b5de72e6e21 \
 && curl -fsSL https://github.com/google/nsjail/archive/079d70dda4aa1edd9512cfd25ff1e47e316dc355.tar.gz -o /tmp/nsjail.tar.gz \
 && echo "${nsjail_sha512}  /tmp/nsjail.tar.gz" | sha512sum -c - \
 && curl -fsSL https://github.com/google/kafel/archive/1af0975af45ca4404f357b9a4e1636f53a01bfd3.tar.gz -o /tmp/kafel.tar.gz \
 && echo "${kafel_sha512}  /tmp/kafel.tar.gz" | sha512sum -c - \
 && mkdir -p /tmp/nsjail-src /tmp/kafel-src \
 && tar -xzf /tmp/nsjail.tar.gz -C /tmp/nsjail-src --strip-components=1 \
 && tar -xzf /tmp/kafel.tar.gz -C /tmp/kafel-src --strip-components=1 \
 && rm -rf /tmp/nsjail-src/kafel \
 && cp -a /tmp/kafel-src /tmp/nsjail-src/kafel \
 && make -C /tmp/nsjail-src -j"$(nproc)" \
 && install -m 0755 /tmp/nsjail-src/nsjail /usr/sbin/nsjail \
 && install -Dm0644 /tmp/nsjail-src/LICENSE /usr/local/share/doc/nsjail/LICENSE \
 && install -Dm0644 /tmp/kafel-src/LICENSE /usr/local/share/doc/kafel/LICENSE \
 && rm -rf /tmp/nsjail-src /tmp/kafel-src /tmp/nsjail.tar.gz /tmp/kafel.tar.gz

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
 && targets="${target}" \
 && if [ "${SERVICE}" = generator ]; then targets="${target} cms_generate"; fi \
 && cmake -S . -B /src/build-service -DCMAKE_BUILD_TYPE=Release \
      -DCMS_WAVE1_STANDALONE="${standalone}" -DCMS_WITH_API=OFF -DCMS_WITH_JUDGE=OFF \
      -DCMS_BUILD_TESTS=OFF -DCMAKE_CXX_COMPILER=g++ \
      -DCMAKE_CXX_FLAGS="-I/usr/include/jsoncpp" \
 && cmake --build /src/build-service --target ${targets} -j"$(nproc)" \
 && binary="$(find /src/build-service -type f -name "${artifact}" -perm -u+x | head -n 1)" \
 && test -n "${binary}" \
 && install -m 0555 "${binary}" "/usr/local/bin/${bin}" \
 && if [ "${SERVICE}" = generator ]; then \
      binary="$(find /src/build-service -type f -name cms_generate -perm -u+x | head -n 1)"; \
      test -n "${binary}"; \
      install -m 0555 "${binary}" /usr/local/bin/cms_generate; \
      install -d /usr/local/share/cms-learn/content; \
      cp -a /src/content/. /usr/local/share/cms-learn/content/; \
    fi

RUN mkdir -p /usr/local/share/cms-learn/web \
 && cp -a /src/web/public /usr/local/share/cms-learn/web/public

RUN install -d -o 10001 -g 10001 -m 0750 /var/lib/cms-learn/work

# nsjail bind-mounts /data/input, /data/answer, /data/output, /tools/checker, /tools/interactor and
# /work onto its read-only rootfs; nsjail cannot create the upper directories there, so the empty
# root-owned mountpoints exist in the image (judge sandbox, and generator sandboxes using the same paths).
RUN if [ "${SERVICE}" = judge ] || [ "${SERVICE}" = generator ]; then \
      install -d -m 0755 /data /tools /work; \
      for mountpoint in /data/input /data/answer /data/output /tools/checker /tools/interactor; do \
        install -m 0644 /dev/null "${mountpoint}"; \
      done; \
    fi

COPY deploy/services/entrypoint.sh /usr/local/bin/cms-entrypoint.sh
RUN chmod 0555 /usr/local/bin/cms-entrypoint.sh

USER 10001:10001
ENTRYPOINT ["/usr/local/bin/cms-entrypoint.sh"]
