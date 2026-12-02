#!/usr/bin/env bash
#
# mayhem/test.sh — known-answer tests of the MMDVM host serial protocol and the D-Star TX->RX
# chain. Upstream ships no tests, so this drives the firmware (built by mayhem/build.sh with normal
# flags, frames dumped as hex) with committed command streams in mayhem/tests/ and checks the
# exact reply frames: ACK/NAK codes, the version/status replies, and a D-Star header + voice
# frames + EOT that must come back decoded (CRC-checked) after GMSK modulation and demodulation.
#
# IMPORTANT:
#  * Must assert BEHAVIOR/OUTPUT, not just exit status. The oracle has to check asserted values /
#    golden-output diffs / known-answer results — so a PATCH that "fixes" a bug by making the program
#    exit(0) (or any no-op) FAILS here. Running inputs and checking only "exit 0 / didn't crash" is
#    NOT a functional test (it's trivially reward-hackable) — use the project's real assertion suite.
#  * Do NOT build here — mayhem/build.sh already compiled the test suite (with the project's normal
#    flags). This script only RUNS the pre-built tests and reports counts. If the test runner is
#    missing, that's a build.sh bug — fail loudly rather than silently rebuilding.
#  * REQUIRED OUTPUT — a CTRF (https://ctrf.io) summary so Mayhem/the PATCH grader reads the counts:
#      - writes a CTRF JSON report to ${CTRF_REPORT:-$SRC/ctrf-report.json}, and
#      - prints a one-line `CTRF {...}` marker to stdout (same JSON, compact).
#    Only `results.summary` (with tests/passed/failed/pending/skipped/other) is required.
#    Use the emit_ctrf helper below; it computes tests = passed+failed+skipped and sets the exit
#    code (0 iff failed==0). Map your framework's output to passed/failed/skipped.
set -uo pipefail
[ -n "${SOURCE_DATE_EPOCH:-}" ] || unset SOURCE_DATE_EPOCH
: "${MAYHEM_JOBS:=$(nproc)}"   # build parallelism; env-overridable, falls back to nproc (use -j"$MAYHEM_JOBS")
cd "$SRC"

# emit_ctrf <tool> <passed> <failed> [skipped] [pending] [other]
# Writes a CTRF report (file + stdout `CTRF {...}` marker) and returns non-zero iff failed>0.
emit_ctrf() {
  local tool="$1" passed="$2" failed="$3" skipped="${4:-0}" pending="${5:-0}" other="${6:-0}"
  local tests=$(( passed + failed + skipped + pending + other ))
  cat > "${CTRF_REPORT:-$SRC/ctrf-report.json}" <<JSON
{
  "results": {
    "tool": { "name": "$tool" },
    "summary": {
      "tests": $tests,
      "passed": $passed,
      "failed": $failed,
      "pending": $pending,
      "skipped": $skipped,
      "other": $other
    }
  }
}
JSON
  printf 'CTRF {"results":{"tool":{"name":"%s"},"summary":{"tests":%d,"passed":%d,"failed":%d,"pending":%d,"skipped":%d,"other":%d}}}\n' \
    "$tool" "$tests" "$passed" "$failed" "$pending" "$skipped" "$other"
  [ "$failed" -eq 0 ]
}


BIN="$SRC/mayhem/build/test"
IN="$SRC/mayhem/tests"
for b in mmdvm_dump_serial mmdvm_dump_loopback; do
  [ -x "$BIN/$b" ] || { echo "FATAL: $BIN/$b missing — run mayhem/build.sh" >&2; emit_ctrf mmdvm-kat 0 1; exit 1; }
done

passed=0 failed=0
# check <name> <binary> <input> <grep -E pattern> [min count]
check() {
  local name="$1" bin="$2" input="$3" pat="$4" min="${5:-1}" out n
  out="$("$BIN/$bin" "$IN/$input" 2>&1)"
  n="$(printf '%s\n' "$out" | grep -Ec "$pat" || true)"
  if [ "$n" -ge "$min" ]; then
    passed=$((passed+1)); echo "PASS $name"
  else
    failed=$((failed+1)); echo "FAIL $name: expected >=$min lines matching /$pat/, got $n"; printf '%s\n' "$out" | head -5 | cut -c1-160
  fi
}

check version        mmdvm_dump_serial version.bin        '^E04F0002.*4D4D44564D20'            # "MMDVM " description, protocol 2
check status         mmdvm_dump_serial status.bin         '^E01401[0-9A-F]{34}$'
check config_ack     mmdvm_dump_serial config_ok.bin      '^E0047002$'                         # ACK SET_CONFIG
check config_short   mmdvm_dump_serial config_short.bin   '^E0057F0204$'                       # NAK, err 4
check config_txdelay mmdvm_dump_serial config_txdelay.bin '^E0057F0204$'                       # txDelay > 50
check mode_disabled  mmdvm_dump_serial mode_disabled.bin  '^E0057F0304$'                       # YSF not enabled
check unknown_cmd    mmdvm_dump_serial unknown_cmd.bin    '^E0057F5501$'                       # NAK, err 1
HDR=00000044495245435420204449524543542020435143514351202047344B4C58202020544553546EAF
check dstar_header   mmdvm_dump_loopback dstar_loopback.bin "^E02E10${HDR}"
check dstar_data     mmdvm_dump_loopback dstar_loopback.bin '^E0(0F|11)11[0-9A-F]{18}2D16' 20
check dstar_eot      mmdvm_dump_loopback dstar_loopback.bin '^E00313$'

emit_ctrf mmdvm-kat "$passed" "$failed"
