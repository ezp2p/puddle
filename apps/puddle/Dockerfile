# puddled, the headless Puddle, as a container image.
#
#   docker build -t puddle -f apps/puddle/Dockerfile .     # from the root of the repository
#   docker run -d --name puddle -p 8443:8443 -p 8443:8443/udp -v puddle:/data -e PUDDLE_ADVERTISE=home.example.org:8443 puddle
#   docker exec -it puddle puddled --init     # once: makes the identity, shows the recovery phrase; then it starts
#
# Everything the Puddle keeps (puddle.yaml, profiles.yaml, its certificate, keys and chats) is in the /data volume.
# See the wiki (puddle/docker).

FROM debian:trixie-slim AS build
RUN apt-get update \
 && apt-get install -y --no-install-recommends build-essential cmake libssl-dev libyaml-dev git ca-certificates \
 && rm -rf /var/lib/apt/lists/*
# libdatachannel, for calls (docs/calls.md): Debian has no package of it, so it is built here, at a fixed release
RUN git clone --depth 1 --branch v0.24.5 --recurse-submodules --shallow-submodules https://github.com/paullouisageneau/libdatachannel.git /ldc \
 && cmake -S /ldc -B /ldc/build -DCMAKE_BUILD_TYPE=Release -DNO_WEBSOCKET=ON -DNO_EXAMPLES=ON -DNO_TESTS=ON \
 && cmake --build /ldc/build --parallel 4 --target datachannel \
 && cmake --install /ldc/build \
 && ldconfig
WORKDIR /src
COPY CMakeLists.txt ./
COPY cmake cmake
COPY libs libs
COPY apps apps
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DEZP2P_APPS=puddle -DEZP2P_BUILD_TESTS=OFF -DPUDDLE_BUILD_GUI=OFF \
 && cmake --build build --parallel 4 --target puddled \
 && strip build/apps/puddle/puddled

FROM debian:trixie-slim
RUN apt-get update \
 && apt-get install -y --no-install-recommends libssl3t64 libyaml-0-2 \
 && rm -rf /var/lib/apt/lists/* \
 && useradd --system --uid 10001 --home-dir /data --shell /usr/sbin/nologin puddle \
 && mkdir /data && chown puddle:puddle /data && chmod 700 /data
COPY --from=build /src/build/apps/puddle/puddled /usr/local/bin/puddled
COPY --from=build /usr/local/lib/libdatachannel.so* /usr/local/lib/
RUN ldconfig
COPY apps/puddle/dist/docker-entrypoint.sh /usr/local/bin/docker-entrypoint.sh

USER puddle
ENV HOME=/data PUDDLE_CONFIG=/data/puddle.yaml
VOLUME /data
EXPOSE 8443 8443/udp
STOPSIGNAL SIGTERM
ENTRYPOINT ["/usr/local/bin/docker-entrypoint.sh"]
