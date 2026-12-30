# lagoond as a container image (README.md, "With Docker").
#
#   LAGOON_ADDRESS=lagoon.example.org docker compose up -d
#   docker compose exec lagoon lagoond --link     # the lagoon:// link to give your Puddle
#
# Everything the Lagoon keeps (its key, its certificate, the Pools) is in the /data volume.

FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake ca-certificates git libssl-dev libyaml-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY src src
COPY third_party third_party
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DLAGOON_BUILD_TESTS=OFF \
 && cmake --build build --parallel 4 --target lagoond \
 && strip build/lagoond

FROM debian:trixie-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libssl3t64 libyaml-0-2 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin lagoon \
 && mkdir /data && chown lagoon:lagoon /data && chmod 700 /data
COPY --from=build /src/build/lagoond /usr/local/bin/

USER lagoon
WORKDIR /data
ENV HOME=/data LAGOON_DATA=/data
VOLUME /data
EXPOSE 443 443/udp
STOPSIGNAL SIGTERM
ENTRYPOINT ["lagoond"]
