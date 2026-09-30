FROM ubuntu:22.04

ARG DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    build-essential cmake libopencv-dev && \
    rm -rf /var/lib/apt/lists/*

WORKDIR /workspace/judge_program
COPY judge_program/ /workspace/judge_program/
RUN cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DENABLE_HIKROBOT=OFF && \
    cmake --build build -j"$(nproc)" && ctest --test-dir build --output-on-failure

CMD ["./build/vision_judge", "--board-controller", "console", "--source", "synthetic", "--max-frames", "300"]
