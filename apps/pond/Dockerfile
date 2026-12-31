# pondd and pondctl as a container image. The database is MariaDB in a container of its own: compose.yaml runs both.
#
#   docker compose up -d                                     # with POND_ADDRESS and POND_NAME set (docs/docker.md)
#   docker compose exec pond pondctl invite create           # the pond://… link to give out
#
# What the Pond keeps besides the database (pond.yaml, its key, its certificate, uploads) is in the /data volume.

FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake git ca-certificates \
      libssl-dev libmariadb-dev libhiredis-dev libjsoncpp-dev libyaml-cpp-dev libyaml-dev uuid-dev zlib1g-dev libqrencode-dev \
 && rm -rf /var/lib/apt/lists/*
WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake cmake
COPY libs libs
COPY apps apps
# Drogon and libdatachannel are fetched and built here, at the releases cmake/deps.cmake names, and linked in
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEZP2P_APPS=pond -DEZP2P_BUILD_TESTS=OFF \
 && cmake --build build --parallel 4 --target pondd pondctl \
 && strip build/apps/pond/pondd build/apps/pond/pondctl

FROM debian:trixie-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libssl3t64 libmariadb3 libhiredis1.1.0 libjsoncpp26 libyaml-cpp0.8 libyaml-0-2 libuuid1 zlib1g libqrencode4 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin pond \
 && mkdir /data && chown pond:pond /data && chmod 700 /data
COPY --from=build /src/build/apps/pond/pondd /src/build/apps/pond/pondctl /usr/local/bin/
COPY apps/pond/dist/docker-entrypoint.sh /usr/local/bin/docker-entrypoint.sh
COPY apps/pond/pond.yaml.example /usr/local/share/pond/pond.yaml.example

USER pond
WORKDIR /data
ENV HOME=/data
VOLUME /data
# HTTPS, and voice on UDP at the same port number
EXPOSE 443 443/udp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/docker-entrypoint.sh"]
