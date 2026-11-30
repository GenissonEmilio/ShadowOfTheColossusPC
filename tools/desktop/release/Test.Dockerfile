# Launcher portability probe: no system SDL2 or Wayland server libraries.
# Keep the ordinary X11/OpenGL driver baseline; the frozen app supplies GTK/SDL.
FROM alpine:3.23@sha256:469c9ea410b9215eaee7976ba6c0639039b444be8e5d638f7abbada189971eb2 AS build-certificates
FROM ubuntu:22.04
COPY --from=build-certificates /etc/ssl/certs/ca-certificates.crt /etc/ssl/certs/ca-certificates.crt
ENV DEBIAN_FRONTEND=noninteractive
RUN find /etc/apt -type f \( -name '*.list' -o -name '*.sources' \) \
    -exec sed -i 's|http://archive.ubuntu.com/|https://azure.archive.ubuntu.com/|g; s|http://security.ubuntu.com/|https://azure.archive.ubuntu.com/|g; s|http://ports.ubuntu.com/|https://ports.ubuntu.com/|g' {} + \
    && apt-get -o Acquire::Retries=3 -o APT::Update::Error-Mode=any update \
    && apt-get install -y --no-install-recommends \
    python3 libgl1 libdrm2 libx11-6 xvfb xauth openbox fonts-dejavu-core \
    && rm -rf /var/lib/apt/lists/*
RUN if ldconfig -p | grep -Eq 'libSDL2|libwayland-server'; then \
      echo 'Clean launcher test must not inherit SDL2/Wayland server from the host' >&2; exit 1; fi
WORKDIR /src
