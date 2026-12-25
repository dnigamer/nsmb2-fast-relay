FROM debian:bookworm-slim AS builder

RUN apt-get update \
    && apt-get install -y --no-install-recommends g++ make \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .
RUN make build/fast-relay

FROM debian:bookworm-slim

COPY --from=builder /src/build/fast-relay /usr/local/bin/fast-relay

EXPOSE 24872/udp

ENTRYPOINT ["/usr/local/bin/fast-relay"]
