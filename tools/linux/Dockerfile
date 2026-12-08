# Bootstrap TLS before Ubuntu's ca-certificates package is installed. Only the
# public CA data is copied; the compiler and packages remain Ubuntu's.
FROM alpine:3.23@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2 AS build-certificates
FROM ubuntu:24.04
COPY --from=build-certificates /etc/ssl/certs/ca-certificates.crt /etc/ssl/certs/ca-certificates.crt
ENV DEBIAN_FRONTEND=noninteractive
RUN find /etc/apt -type f \( -name '*.list' -o -name '*.sources' \) \
    -exec sed -i 's|http://archive.ubuntu.com/|https://azure.archive.ubuntu.com/|g; s|http://security.ubuntu.com/|https://azure.archive.ubuntu.com/|g; s|http://ports.ubuntu.com/|https://ports.ubuntu.com/|g' {} + \
    && apt-get -o Acquire::Retries=3 -o APT::Update::Error-Mode=any update \
    && apt-get install -y --no-install-recommends \
    build-essential clang lld cmake ninja-build ccache git ca-certificates python3 \
    pkg-config libarchive-tools libavcodec-dev libavformat-dev libavutil-dev \
    libswresample-dev libswscale-dev libasound2-dev libx11-dev libxrandr-dev \
    libxi-dev libxcursor-dev libxinerama-dev libgl1-mesa-dev xvfb xauth \
    && mkdir -p /opt/sotc-vulkan-headers \
    && cd /tmp \
    && apt-get -o APT::Sandbox::User=root download libvulkan-dev \
    && dpkg-deb -x libvulkan-dev_*.deb /opt/sotc-vulkan-headers \
    && rm -f libvulkan-dev_*.deb \
    && rm -rf /var/lib/apt/lists/*
ENV CC=clang CXX=clang++ CMAKE_BUILD_PARALLEL_LEVEL=2 LP_NUM_THREADS=2
WORKDIR /src
