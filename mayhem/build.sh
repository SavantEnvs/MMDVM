#!/usr/bin/env bash
#
# mayhem/build.sh — build MMDVM's firmware core for the host and link the fuzz targets.
#
# Upstream only builds for ARM (arm-none-eabi + STM32 vendor libs). The firmware core
# (serial protocol, IO filters, every mode's RX/TX) is plain C++ that talks to hardware only
# through the CSerialPort::*Int / CIO::*Int hooks, so we compile every top-level *.cpp except
# the board drivers, with -DSTM32F4XX (selects the generic code path in MMDVM.cpp/Globals.h)
# and -Dmain=fw_main (MMDVM.cpp's main is an endless loop), plus mayhem/harness/host.cpp,
# which implements the hooks and drives setup()/loop() from a file.
#
# Targets are AFL (afl-clang-fast++, one process per input) because the firmware keeps all its
# state in global objects (heap-backed ring buffers included) that can't be reset in-process.
# An AFL binary is its own reproducer (no -standalone).
#
# Outputs (gitignored, under mayhem/build/):
#   mayhem/build/bin/mmdvm_<target>       AFL + ASan + UBSan fuzz targets
#   mayhem/build/test/mmdvm_dump_<t>      normal-flags oracle binaries for mayhem/test.sh
set -euo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH

: "${SANITIZER_FLAGS=-fsanitize=address,undefined -fno-sanitize-recover=all -fno-omit-frame-pointer}"
: "${DEBUG_FLAGS:=-g -gdwarf-3}"
: "${CC:=clang}" ; : "${CXX:=clang++}"
: "${MAYHEM_JOBS:=$(nproc)}"
: "${COVERAGE_FLAGS=}"
: "${CMSIS_DSP:=/opt/toolchains/deps/cmsis-dsp}"
export SANITIZER_FLAGS DEBUG_FLAGS CC CXX MAYHEM_JOBS COVERAGE_FLAGS

cd "$SRC"
B="$SRC/mayhem/build"
mkdir -p "$B/bin" "$B/test" "$B/cmsis" "$B/fw-afl" "$B/fw-test"

# Board drivers / vendor HAL: replaced by mayhem/harness/host.cpp.
HW='^(IODue|IOSTM|IOTeensy|SerialSTM|SerialArduino|SerialTeensy|STMUART|I2C.*)\.cpp$'
mapfile -t FW < <(ls *.cpp | grep -Ev "$HW" | LC_ALL=C sort)

DEFS="-DSTM32F4XX -D__GNUC_PYTHON__"
INCS="-I$SRC/mayhem/harness -I$SRC -I$CMSIS_DSP/src/Include -I$CMSIS_DSP/src/PrivateInclude"
CMSIS_SRCS=(
  Source/FilteringFunctions/arm_biquad_cascade_df1_q31.c
  Source/FilteringFunctions/arm_fir_fast_q15.c
  Source/FilteringFunctions/arm_fir_interpolate_q15.c
  Source/FastMathFunctions/arm_sin_q31.c
  Source/SupportFunctions/arm_q15_to_q31.c
  Source/CommonTables/arm_common_tables.c
)

# 1) CMSIS-DSP subset: a dependency, so uninstrumented (SPEC §6.2 item 19), DWARF 3.
cmsis_objs=()
for s in "${CMSIS_SRCS[@]}"; do
  o="$B/cmsis/$(basename "${s%.c}").o"
  "$CC" -O1 $DEBUG_FLAGS -D__GNUC_PYTHON__ -I"$CMSIS_DSP/src/Include" -I"$CMSIS_DSP/src/PrivateInclude" \
    -c "$CMSIS_DSP/src/$s" -o "$o"
  cmsis_objs+=("$o")
done
rm -f "$B/cmsis/libcmsisdsp.a"
ar rcs "$B/cmsis/libcmsisdsp.a" "${cmsis_objs[@]}"

# compile_fw <outdir> <compiler> <flags...>: every firmware TU, in parallel.
compile_fw() {
  local out="$1" cxx="$2"; shift 2
  printf '%s\n' "${FW[@]}" | xargs -P "$MAYHEM_JOBS" -I{} \
    "$cxx" "$@" $DEFS -Dmain=fw_main $INCS -c "$SRC/{}" -o "$out/{}.o"
}

# 2) Fuzz build: the firmware AND the backend with AFL instrumentation + ASan/UBSan, DWARF 3.
AFL_CXX=afl-clang-fast++
# -fno-sanitize=shift-base: the fixed-point DSP code (FM.cpp, FMBandpass.cpp, IO.cpp ...) left-shifts
# negative q15/q31 samples by design (e.g. `sample << 15`), which UBSan flags on every FM sample and
# would halt every input. Only this one check is relaxed; ASan and the rest of UBSan stay halting.
UBSAN_RELAX=""
case " $SANITIZER_FLAGS " in *undefined*) UBSAN_RELAX="-fno-sanitize=shift-base" ;; esac
FUZZ_FLAGS="-O1 $SANITIZER_FLAGS $UBSAN_RELAX $DEBUG_FLAGS"
export AFL_QUIET=1
compile_fw "$B/fw-afl" "$AFL_CXX" $FUZZ_FLAGS
"$CXX" $SANITIZER_FLAGS $DEBUG_FLAGS -c "$SRC/mayhem/lsan_off.cc" -o "$B/lsan_off.o"

TARGETS=(serial:1 loopback:2 dstar_rx:3 dmr_rx:4 dmr_dmo_rx:5 ysf_rx:6 p25_rx:7 nxdn_rx:8 fm:9)
for t in "${TARGETS[@]}"; do
  name="${t%%:*}" id="${t##*:}"
  "$AFL_CXX" $FUZZ_FLAGS $DEFS $INCS -DMMDVM_TARGET="$id" "$SRC/mayhem/harness/host.cpp" \
    "$B"/fw-afl/*.o "$B/lsan_off.o" "$B/cmsis/libcmsisdsp.a" -lm -o "$B/bin/mmdvm_$name"
done

# 3) Oracle build for mayhem/test.sh: normal flags, no sanitizers, frames dumped as hex.
compile_fw "$B/fw-test" "$CXX" -O1 $COVERAGE_FLAGS
for t in serial:1 loopback:2; do
  name="${t%%:*}" id="${t##*:}"
  "$CXX" -O1 $COVERAGE_FLAGS $DEFS $INCS -DMMDVM_DUMP -DMMDVM_TARGET="$id" "$SRC/mayhem/harness/host.cpp" \
    "$B"/fw-test/*.o "$B/cmsis/libcmsisdsp.a" -lm $COVERAGE_FLAGS -o "$B/test/mmdvm_dump_$name"
done

ls -l "$B/bin"
