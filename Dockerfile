# Multi-stage image for the cap_probe service.
# Builder: full GCC 12 toolchain + make (the project is dependency-free C++17).
# Runtime : minimal debian-slim with only the static-C++-runtime service binary.
FROM gcc:12-bookworm AS builder
WORKDIR /src
COPY . .
RUN make clean && make -j"$(nproc)" all

FROM debian:bookworm-slim AS runtime
WORKDIR /app
# The service is linked with -static-libstdc++ -static-libgcc, so only libc
# from the slim base image is required.
COPY --from=builder /src/build/cap_probe_service /app/cap_probe_service
RUN chmod 0755 /app/cap_probe_service
EXPOSE 8080
ENV PORT=8080 \
    CAP_PROBE_GRID_COARSE=128
# Health check uses the service binary's built-in socket client (no curl/wget).
HEALTHCHECK --interval=5s --timeout=3s --start-period=15s --retries=20 \
    CMD ["/app/cap_probe_service", "--healthcheck", "--port", "8080"]
ENTRYPOINT ["/app/cap_probe_service"]
