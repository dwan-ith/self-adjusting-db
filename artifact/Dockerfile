FROM ubuntu:22.04

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y \
    build-essential gcc g++ cmake git curl pkg-config \
    librocksdb-dev python3 python3-pip \
    && rm -rf /var/lib/apt/lists/*

# Install Rust toolchain for Microsoft Bf-Tree external baseline
RUN curl https://sh.rustup.rs -sSf | sh -s -- -y --default-toolchain stable
ENV PATH="/root/.cargo/bin:${PATH}"

# Install Python statistical & plotting stack
RUN pip3 install --no-cache-dir numpy pandas scipy matplotlib

WORKDIR /workspace
COPY . /workspace

# Verify C11 test suite (unit, differential, canonicality, TSan concurrency)
RUN cd /workspace/engine && chmod +x build_linux.sh bench/run_paper_suite.sh && ./build_linux.sh

CMD ["bash", "-c", "cd /workspace/engine && ./bench/run_paper_suite.sh fast"]
