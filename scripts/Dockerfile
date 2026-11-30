FROM debian:bookworm-slim

# gcc builds the Linux-native host tests; the cross compiler builds the module.
RUN apt-get update && apt-get install -y \
    gcc \
    libc6-dev \
    gcc-aarch64-linux-gnu \
    ca-certificates \
    curl \
    make \
    && rm -rf /var/lib/apt/lists/*

ENV CROSS_PREFIX=aarch64-linux-gnu-
WORKDIR /build
