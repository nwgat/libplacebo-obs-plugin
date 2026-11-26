FROM ubuntu:24.04

ENV DEBIAN_FRONTEND=noninteractive
ARG OBS_VERSION=33.0.3

RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates \
    curl \
    unzip \
    mingw-w64 \
    mingw-w64-tools \
    && rm -rf /var/lib/apt/lists/*

# Fetch OBS Studio headers and generate libobs import library
RUN mkdir -p /opt/obs/bin /opt/obs/include /opt/obs/lib /tmp/obs && \
    (curl -fL "https://github.com/obsproject/obs-studio/releases/download/${OBS_VERSION}/OBS-Studio-${OBS_VERSION}-Windows-x64.zip" -o /tmp/obs/bin.zip || \
     curl -fL "https://github.com/obsproject/obs-studio/releases/download/${OBS_VERSION}/OBS-Studio-${OBS_VERSION}-Windows.zip" -o /tmp/obs/bin.zip) && \
    curl -fL "https://github.com/obsproject/obs-studio/archive/refs/tags/${OBS_VERSION}.zip" -o /tmp/obs/src.zip && \
    unzip -q -j /tmp/obs/bin.zip "bin/64bit/obs.dll" -d /opt/obs/bin && \
    unzip -q /tmp/obs/src.zip "obs-studio-${OBS_VERSION}/libobs/*" -d /tmp/obs/src && \
    cp -r /tmp/obs/src/obs-studio-${OBS_VERSION}/libobs/* /opt/obs/include/ && \
    printf '#pragma once\n#define OBS_VERSION "%s"\n#define OBS_DATA_PATH "../../data"\n#define OBS_INSTALL_PREFIX ""\n#define OBS_PLUGIN_DESTINATION "obs-plugins/64bit"\n#define OBS_RELATIVE_PREFIX "../../"\n#define OBS_RELEASE_CANDIDATE 0\n#define OBS_BETA 0\n' "${OBS_VERSION}" > /opt/obs/include/obsconfig.h && \
    gendef /opt/obs/bin/obs.dll - > /opt/obs/lib/obs.def && \
    x86_64-w64-mingw32-dlltool -d /opt/obs/lib/obs.def -l /opt/obs/lib/libobs.dll.a -D obs.dll && \
    rm -rf /tmp/obs

WORKDIR /src
