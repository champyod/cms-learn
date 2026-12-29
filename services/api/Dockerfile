# The api image. Two stages: one that resolves the pinned source dependencies and builds, one that runs
# and holds only what the service reads — the binary and the trees it renders from.

FROM gcc:16.2.0-trixie AS build

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      cmake make git curl ca-certificates patch pkg-config bison flex autoconf autoconf-archive \
      automake libtool python3 perl openssl \
      libcurl4-openssl-dev libjsoncpp-dev libbrotli-dev libc-ares-dev uuid-dev zlib1g-dev \
      libssl-dev libsodium-dev libspdlog-dev libpq-dev libzstd-dev \
 && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN bash tools/bench/supply-chain/install-source-deps.sh /usr/local
RUN cmake -S . -B build/release -DCMAKE_BUILD_TYPE=Release -DCMS_BUILD_TESTS=OFF \
      -DCMS_LEARN_SANITIZE=OFF -DCMAKE_CXX_COMPILER=g++ \
 && cmake --build build/release --target cms_api --parallel

FROM debian:trixie-slim AS runtime

RUN apt-get update \
 && apt-get install -y --no-install-recommends libstdc++6 ca-certificates tzdata \
 && rm -rf /var/lib/apt/lists/*

COPY --from=build /src/build/release/services/api/cms_api /usr/local/bin/cms_api

# The service renders from files, so they travel with it. The template root and the static root are named by
# the operator's host file; the settings catalogue path is compiled into the binary (the catalogued keys this
# build honours). The paths below are the ones those two sources name, so the image is the tree they expect.
COPY --from=build /src/services/api/templates /src/services/api/templates
COPY --from=build /src/web/public /src/web/public
COPY --from=build /src/deploy/catalogue /src/deploy/catalogue

# The service reads its facts from a file the operator mounts; it never needs to write.
USER 10001:10001
ENTRYPOINT ["/usr/local/bin/cms_api"]
