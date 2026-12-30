# Builds the static operator TUI binary without a host Rust install.
FROM rust:1.85.1-alpine@sha256:4333721398de61f53ccbe53b0b855bcc4bb49e55828e8f652d7a8ac33dd0c118 AS builder

WORKDIR /src
COPY Cargo.toml Cargo.lock ./
COPY src ./src
RUN cargo build --release --locked

FROM scratch AS export
COPY --from=builder /src/target/release/cms-learn-cli /cms-learn-cli
