# syntax=docker/dockerfile:1.7
#
# Commit image for MMDVM (bare-metal modem firmware), built on the org C/C++ base.
# The firmware core is built for the host with a small HAL backend
# (mayhem/harness/host.cpp); see mayhem/build.sh.
#
#   DOCKER_BUILDKIT=1 docker build -f mayhem/Dockerfile --build-arg COMMIT=$(git rev-parse HEAD) -t mmdvm .
FROM ghcr.io/savantenvs/base:20261023

ARG COMMIT
ARG REPO_URL
ARG SOURCE_DATE_EPOCH
ARG SANITIZER_FLAGS
ARG COVERAGE_FLAGS=
ARG MAYHEM_JOBS=

# CMSIS-DSP: the firmware's filters (arm_fir_*, arm_biquad_*, arm_sin_q31 ...) come from ARM's
# CMSIS-DSP library, which the ARM build gets from the STM32F4XX_Lib submodule. Pinned by commit +
# sha256, cached under /opt/toolchains/deps so build.sh runs offline (SPEC §6.2 item 19). Only the
# source is cached; build.sh compiles the handful of files the firmware uses (uninstrumented).
USER root
ARG CMSIS_DSP_REV=9f64ba31591e527c505951943b4b95b0eb2f834b
ARG CMSIS_DSP_SHA256=d8a039c51217f9c123575c8d36864644f94f4d5b2f9d0591ffbed1c4ae03eab4
RUN d=/opt/toolchains/deps/cmsis-dsp-${CMSIS_DSP_REV} && mkdir -p "$d/src" \
 && curl -fsSL -o /tmp/cmsis-dsp.tgz \
      https://github.com/ARM-software/CMSIS-DSP/archive/${CMSIS_DSP_REV}.tar.gz \
 && echo "${CMSIS_DSP_SHA256}  /tmp/cmsis-dsp.tgz" | sha256sum -c - \
 && tar -xzf /tmp/cmsis-dsp.tgz --strip-components=1 -C "$d/src" \
 && rm -f /tmp/cmsis-dsp.tgz && chmod -R a+rX,a-w "$d" \
 && ln -s "$d" /opt/toolchains/deps/cmsis-dsp
USER mayhem

USER mayhem
WORKDIR /mayhem
COPY --chown=2000:2000 . /mayhem

RUN if [ -x /opt/mayhem/ccache/prefill ]; then /opt/mayhem/ccache/prefill bash mayhem/build.sh; \
    else bash mayhem/build.sh; fi

RUN if [ -f mayhem/test.sh ]; then bash mayhem/test.sh; else echo "no mayhem/test.sh — repo ships no functional tests"; fi

LABEL org.opencontainers.image.source="${REPO_URL}" \
      org.opencontainers.image.revision="${COMMIT}" \
      rlenv.tier="commit" \
      rlenv.source_date_epoch="${SOURCE_DATE_EPOCH}" \
      rlenv.user="mayhem"

USER mayhem
WORKDIR /mayhem
