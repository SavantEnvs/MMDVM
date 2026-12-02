/*
 * Host backend + file-input driver for the MMDVM firmware (mayhem integration).
 *
 * The firmware talks to hardware only through the CSerialPort::*Int and CIO::*Int
 * hooks (implemented per board in SerialSTM.cpp / IOSTM.cpp ...). This file
 * implements them on the host:
 *   - serial port 1 (the host link) reads from an in-memory byte stream,
 *   - the ADC sample source feeding CIO::interrupt() is either silence, the
 *     firmware's own DAC output (TX -> RX loopback), or samples from the input,
 * and then runs the firmware's real setup()/loop() (MMDVM.cpp, main renamed).
 *
 * Built once per target with -DMMDVM_TARGET=<n> (see the enum below). The
 * binary takes one input file; every run starts from fresh firmware state
 * (one process per input), so nothing leaks between inputs.
 *
 * With -DMMDVM_DUMP every frame the firmware writes to the host serial port is
 * printed as hex, one frame per write, for mayhem/test.sh.
 */
#include "Config.h"
#include "Globals.h"

#include <vector>

enum {
  T_SERIAL = 1,    // input = host serial byte stream, RX = silence
  T_LOOPBACK = 2,  // input = host serial byte stream, RX = own TX samples
  T_DSTAR = 3,     // input = ADC samples, D-Star mode
  T_DMR = 4,       // input = [mode byte] ADC samples, DMR duplex
  T_DMRDMO = 5,    // input = ADC samples, DMR simplex (DMO)
  T_YSF = 6,       // input = ADC samples, YSF mode
  T_P25 = 7,       // input = ADC samples, P25 mode
  T_NXDN = 8,      // input = ADC samples, NXDN mode
  T_FM = 9,        // input = [u16 LE n][n serial bytes][ADC samples], FM mode
};

#ifndef MMDVM_TARGET
#define MMDVM_TARGET T_SERIAL
#endif

enum SampleSource { SRC_SILENCE, SRC_LOOPBACK, SRC_INPUT };

static std::vector<uint8_t> g_ser;   // host -> modem serial stream
static size_t g_serPos = 0U;
static unsigned g_serBudget = 0U;    // bytes the "UART" delivers this loop()
static const uint8_t* g_smp = NULL;  // ADC sample words (u16 LE)
static size_t g_smpLen = 0U, g_smpPos = 0U;
static SampleSource g_src = SRC_SILENCE;
static bool g_cos = false;
static volatile uint32_t g_sink = 0U;
#if defined(MMDVM_DUMP)
static FILE* g_capture = NULL;       // oracle build only: loopback samples, u16 LE
#endif
static const uint16_t HOST_DC_OFFSET = 2048U;  // mid-scale 12-bit ADC (IOSTM.cpp DC_OFFSET)

// ---- CSerialPort hardware hooks -------------------------------------------
void CSerialPort::beginInt(uint8_t, int) {}

int CSerialPort::availableForReadInt(uint8_t n)
{
  if (n != 1U)
    return 0;   // repeater / I2C ports: no traffic
  size_t left = g_ser.size() - g_serPos;
  return int(left < g_serBudget ? left : g_serBudget);
}

int CSerialPort::availableForWriteInt(uint8_t) { return 512; }

uint8_t CSerialPort::readInt(uint8_t n)
{
  if (n != 1U || g_serPos >= g_ser.size() || g_serBudget == 0U)
    return 0U;
  g_serBudget--;
  return g_ser[g_serPos++];
}

void CSerialPort::writeInt(uint8_t n, const uint8_t* data, uint16_t length, bool)
{
#if defined(MMDVM_DUMP)
  if (n == 1U) {
    for (uint16_t i = 0U; i < length; i++)
      printf("%02X", data[i]);
    printf("\n");
  }
#else
  (void)n;
#endif
  for (uint16_t i = 0U; i < length; i++)
    g_sink += data[i];
}

// ---- CIO hardware hooks ------------------------------------------------------
void CIO::initInt() {}
void CIO::startInt() {}
bool CIO::getCOSInt() { return g_cos; }
void CIO::setLEDInt(bool) {}
void CIO::setPTTInt(bool) {}
void CIO::setCOSInt(bool) {}
void CIO::setDStarInt(bool) {}
void CIO::setDMRInt(bool) {}
void CIO::setYSFInt(bool) {}
void CIO::setP25Int(bool) {}
void CIO::setNXDNInt(bool) {}
void CIO::setPOCSAGInt(bool) {}
void CIO::setFMInt(bool) {}
void CIO::delayInt(unsigned int) {}
uint8_t CIO::getCPU() const { return 2U; }
void CIO::getUDID(uint8_t* buffer) { memset(buffer, 0, 12U); }

// One ADC/DAC sample period, as IOSTM.cpp/IODue.cpp do it: pop the DAC sample
// (keeping its control mark, which DMR duplex RX uses for slot timing), read the
// "ADC", queue the pair for CIO::process().
void CIO::interrupt()
{
  TSample sample = {HOST_DC_OFFSET, MARK_NONE};
  m_txBuffer.get(sample);

  switch (g_src) {
    case SRC_LOOPBACK:
      // the DAC output goes straight back into the ADC
#if defined(MMDVM_DUMP)
      if (g_capture != NULL) {
        uint8_t w[2] = {uint8_t(sample.sample & 0xFFU), uint8_t(sample.sample >> 8)};
        fwrite(w, 1U, 2U, g_capture);
      }
#endif
      break;
    case SRC_INPUT:
      if (g_smpPos + 1U < g_smpLen) {
        uint16_t w = uint16_t(g_smp[g_smpPos] | (g_smp[g_smpPos + 1U] << 8));
        g_smpPos += 2U;
        sample.sample = w & 0x0FFFU;       // 12-bit ADC
        g_cos = (w & 0x8000U) == 0x8000U;  // COS input pin
      } else {
        sample.sample = HOST_DC_OFFSET;
      }
      break;
    default:
      sample.sample = HOST_DC_OFFSET;
      break;
  }

  m_rxBuffer.put(sample);
  m_rssiBuffer.put(0U);
  m_watchdog++;
}

// ---- driver --------------------------------------------------------------------
void setup();
void loop();

static void frame(uint8_t type, const uint8_t* payload, uint8_t len)
{
  g_ser.push_back(0xE0U);
  g_ser.push_back(uint8_t(len + 3U));
  g_ser.push_back(type);
  g_ser.insert(g_ser.end(), payload, payload + len);
}

// SET_CONFIG (SerialPort.cpp setConfig): 37 bytes, levels mid-scale, no inversion.
static void setConfig(uint8_t flags, uint8_t enables, uint8_t state)
{
  uint8_t c[37];
  memset(c, 0, sizeof(c));
  c[0] = flags;    // 0x80 = simplex
  c[1] = enables;  // 0x01 D-Star, 0x02 DMR, 0x04 YSF, 0x08 P25, 0x10 NXDN, 0x20 FM
  c[2] = 0x01U;    // POCSAG
  c[3] = 10U;      // TX delay
  c[4] = state;
  for (int i = 5; i <= 16; i++) c[i] = 128U;  // DC offsets + RX/TX levels
  c[20] = c[21] = c[22] = 5U;                // YSF/P25/NXDN TX hang
  c[26] = 1U;                                 // DMR colour code
  frame(0x02U, c, sizeof(c));
  // The first SET_CONFIG starts the IO, which drops the modem to idle (CIO::start), so pin the
  // mode with SET_MODE as well.
  if (state != STATE_IDLE)
    frame(0x03U, &state, 1U);
}

static void fmParams()
{
  const uint8_t p1[] = {20U, 100U, 10U, 0U, 128U, 64U, 0x03U, 'G', '4', 'K', 'L', 'X'};
  const uint8_t p2[] = {20U, 88U, 4U, 10U, 128U, 'K'};
  const uint8_t p3[] = {36U, 128U, 88U, 30U, 20U, 128U, 0U, 7U, 0x00U, 128U, 128U, 128U, 0U, 0U};
  const uint8_t p4[] = {128U, 20U, 88U, 128U, 'E', 'X', 'T'};
  frame(0x60U, p1, sizeof(p1));
  frame(0x61U, p2, sizeof(p2));
  frame(0x62U, p3, sizeof(p3));
  frame(0x63U, p4, sizeof(p4));
}

static void step(unsigned budget)
{
  g_serBudget = budget;
  io.interrupt();
  io.interrupt();
  loop();
}

static int run(const uint8_t* data, size_t size)
{
  const uint8_t ALL = 0x3FU;
  size_t drain = 200U;

  switch (MMDVM_TARGET) {
    case T_SERIAL:
    case T_LOOPBACK:
      g_ser.assign(data, data + size);
      g_src = (MMDVM_TARGET == T_LOOPBACK) ? SRC_LOOPBACK : SRC_SILENCE;
      // let queued TX frames go out (and, in loopback, come back through RX)
      drain = (MMDVM_TARGET == T_LOOPBACK) ? 12000U : 4000U;
      break;
    case T_DSTAR:  setConfig(0x00U, ALL, STATE_DSTAR); break;
    case T_DMR: {
      // first byte: 0 -> idle scan (CDMRIdleRX), 1 -> DMR + DMR_START (CDMRRX)
      bool active = size > 0U && (data[0] & 1U);
      if (size > 0U) { data++; size--; }
      setConfig(0x00U, 0x02U, active ? STATE_DMR : STATE_IDLE);
      if (active) { const uint8_t one = 1U; frame(0x1DU, &one, 1U); }
      break;
    }
    case T_DMRDMO: setConfig(0x80U, ALL, STATE_DMR); break;
    case T_YSF:    setConfig(0x00U, ALL, STATE_YSF); break;
    case T_P25:    setConfig(0x00U, ALL, STATE_P25); break;
    case T_NXDN:   setConfig(0x00U, ALL, STATE_NXDN); break;
    case T_FM: {
      setConfig(0x00U, 0x20U, STATE_IDLE);
      fmParams();
      const uint8_t fmMode = STATE_FM;
      frame(0x03U, &fmMode, 1U);   // SET_MODE FM
      size_t n = 0U;
      if (size >= 2U) { n = data[0] | (data[1] << 8); data += 2; size -= 2; }
      if (n > size) n = size;
      g_ser.insert(g_ser.end(), data, data + n);
      data += n; size -= n;
      break;
    }
    default:
      return 1;
  }

  if (MMDVM_TARGET != T_SERIAL && MMDVM_TARGET != T_LOOPBACK) {
    g_src = SRC_INPUT;
    g_smp = data;
    g_smpLen = size;
  }

  setup();

  // Deliver the serial stream first, then the samples, then let TX/RX settle.
  while (g_serPos < g_ser.size())
    step(16U);
  for (int i = 0; i < 20; i++)
    step(16U);
  while (g_smpPos + 1U < g_smpLen)
    step(16U);
  for (size_t i = 0U; i < drain; i++)
    step(16U);

  return 0;
}

int main(int argc, char** argv)
{
  if (argc < 2) {
    fprintf(stderr, "usage: %s <input file>\n", argv[0]);
    return 2;
  }
  FILE* f = fopen(argv[1], "rb");
  if (f == NULL) {
    perror(argv[1]);
    return 2;
  }
  std::vector<uint8_t> in;
  uint8_t buf[4096];
  size_t n;
  while ((n = fread(buf, 1U, sizeof(buf), f)) > 0U)
    in.insert(in.end(), buf, buf + n);
  fclose(f);

#if defined(MMDVM_DUMP)
  // mmdvm_dump_loopback <commands> [capture]: also save what the "ADC" saw (seed generation)
  if (argc > 2)
    g_capture = fopen(argv[2], "wb");
#endif
  int ret = run(in.data(), in.size());
#if defined(MMDVM_DUMP)
  if (g_capture != NULL)
    fclose(g_capture);
#endif
  return ret;
}
