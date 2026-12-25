FROM debian:bookworm-slim AS builder

RUN apt-get update \
    && apt-get install -y --no-install-recommends g++ make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN make build/fast-relay

FROM debian:bookworm-slim

RUN groupadd --system --gid 10001 fastrelay \
    && useradd --system --uid 10001 --gid fastrelay --no-create-home --shell /usr/sbin/nologin fastrelay

COPY --from=builder /src/build/fast-relay /usr/local/bin/fast-relay

USER fastrelay
EXPOSE 24872/udp

ENTRYPOINT ["/usr/local/bin/fast-relay"]
