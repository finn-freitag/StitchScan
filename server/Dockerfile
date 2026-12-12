# StitchScan processing server. Build from the repository root:
#   docker build -f server/Dockerfile -t stitchscan-server .
FROM debian:trixie-slim AS build
RUN apt-get update && apt-get install -y --no-install-recommends \
      g++ cmake make libopencv-dev && rm -rf /var/lib/apt/lists/*
COPY core /src/core
RUN cmake -S /src/core -B /build -DCMAKE_BUILD_TYPE=Release \
 && cmake --build /build -j"$(nproc)" \
 && strip /build/stitchscan-cli

FROM debian:trixie-slim
RUN apt-get update && apt-get install -y --no-install-recommends \
      libopencv-core410 libopencv-imgproc410 libopencv-imgcodecs410 \
      libopencv-features2d410 libopencv-calib3d410 libopencv-flann410 \
      python3 python3-venv ca-certificates && rm -rf /var/lib/apt/lists/*
COPY server/requirements.txt /app/requirements.txt
RUN python3 -m venv /venv && /venv/bin/pip install --no-cache-dir -r /app/requirements.txt
COPY --from=build /build/stitchscan-cli /usr/local/bin/stitchscan-cli
COPY server/app.py /app/app.py
RUN useradd -r -u 1000 -m stitchscan && mkdir -p /data && chown stitchscan /data
USER stitchscan
ENV STITCHSCAN_DATA=/data PYTHONUNBUFFERED=1
VOLUME /data
EXPOSE 8080
HEALTHCHECK --interval=60s --timeout=5s CMD python3 -c "import urllib.request,os;urllib.request.urlopen('http://127.0.0.1:8080/healthz')" || exit 1
WORKDIR /app
CMD ["/venv/bin/uvicorn", "app:app", "--host", "0.0.0.0", "--port", "8080", "--proxy-headers"]
