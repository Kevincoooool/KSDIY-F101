ARG UBUNTU_BASE=ubuntu:24.04
FROM ${UBUNTU_BASE}
ARG DEBIAN_FRONTEND=noninteractive
ARG UBUNTU_APT_MIRROR
RUN if [ -n "$UBUNTU_APT_MIRROR" ]; then \
        sed -i -e "s|http://archive.ubuntu.com/ubuntu/|$UBUNTU_APT_MIRROR|" \
            -e "s|http://security.ubuntu.com/ubuntu/|$UBUNTU_APT_MIRROR|" \
            /etc/apt/sources.list.d/ubuntu.sources; \
    fi \
    && apt-get -o Acquire::Retries=3 update \
    && apt-get -o Acquire::Retries=3 install -y --no-install-recommends \
    build-essential bash python3 python-is-python3 git flex bison bc gawk quilt \
    libssl-dev zlib1g-dev libncurses-dev unzip lz4 file lsof xz-utils rsync \
    libc6-i386 lib32stdc++6 lib32gcc-s1 lib32z1 dosfstools mtools e2fsprogs \
    && rm -rf /var/lib/apt/lists/*
# The SDK packer calls BusyBox unix2dos for board and partition files.
RUN apt-get -o Acquire::Retries=3 update \
    && apt-get -o Acquire::Retries=3 install -y --no-install-recommends busybox \
    && rm -rf /var/lib/apt/lists/*
WORKDIR /work
