// Airtime from cached settings against RadioLib's own SX126x and LR11x0 getTimeOnAir, compiled from RadioLib's source on the host.
#include <helpers/CoreAirtime.h>

#include <stdio.h>

static int failures = 0;
static long checks = 0;
#define CHECK(cond) do { checks++; if (!(cond)) { if (failures < 20) printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #cond); failures++; } } while (0)

// A bus that answers every byte with one value: GetPacketType reads it as the packet type, and every transfer is counted.
class FakeHal : public RadioLibHal {
public:
  uint8_t answer = RADIOLIB_SX126X_PACKET_TYPE_LORA;
  long transfers = 0;
  FakeHal() : RadioLibHal(0, 1, 0, 1, 1, 2) {}
  void pinMode(uint32_t, uint32_t) override {}
  void digitalWrite(uint32_t, uint32_t) override {}
  uint32_t digitalRead(uint32_t) override { return 0; }
  void attachInterrupt(uint32_t, void (*)(void), uint32_t) override {}
  void detachInterrupt(uint32_t) override {}
  void delay(RadioLibTime_t) override {}
  void delayMicroseconds(RadioLibTime_t) override {}
  RadioLibTime_t millis() override { return 0; }
  RadioLibTime_t micros() override { return 0; }
  long pulseIn(uint32_t, uint32_t, RadioLibTime_t) override { return 0; }
  void spiBegin() override {}
  void spiBeginTransaction() override {}
  void spiTransfer(uint8_t*, size_t len, uint8_t* in) override {
    transfers++;
    for (size_t i = 0; i < len; i++) in[i] = answer;
  }
  void spiEndTransaction() override {}
  void spiEnd() override {}
};

// The LR11x0 bus: every read answers a command-OK status byte, then the configured value; every transfer is counted.
class LrHal : public FakeHal {
public:
  void spiTransfer(uint8_t*, size_t len, uint8_t* in) override {
    transfers++;
    for (size_t i = 0; i < len; i++) in[i] = i == 0 ? RADIOLIB_LRXXXX_STAT_1_CMD_OK : answer;
  }
};

static const uint8_t SFS[] = {5, 6, 7, 8, 9, 10, 11, 12};
static const float BWS[] = {7.8f, 10.4f, 15.6f, 20.8f, 31.25f, 41.7f, 62.5f, 125.0f, 250.0f, 500.0f};
static const uint16_t PREAMBLES[] = {8, 16, 32};

int main() {
  FakeHal hal;
  Module mod(&hal, 1, 2, 3, 4);
  SX1262 radio(&mod);

  // Every LoRa setting MeshCore can reach, every length: the cached path equals RadioLib's own answer and never touches the bus.
  long combos = 0;
  for (uint8_t sf : SFS)
    for (float bw : BWS)
      for (uint8_t cr = 0; cr <= 7; cr++)
        for (uint16_t pre : PREAMBLES)
          for (int crc = 0; crc <= 1; crc++)
            for (int hdr = 0; hdr <= 1; hdr++)
              for (int ldro = 0; ldro <= 2; ldro++) {
                radio.spreadingFactor = sf;
                radio.bandwidthKhz = bw;
                radio.codingRate = cr;
                radio.preambleLengthLoRa = pre;
                radio.crcTypeLoRa = crc ? RADIOLIB_SX126X_LORA_CRC_ON : RADIOLIB_SX126X_LORA_CRC_OFF;
                radio.headerType = hdr ? RADIOLIB_SX126X_LORA_HEADER_IMPLICIT : RADIOLIB_SX126X_LORA_HEADER_EXPLICIT;
                // 2 is RadioLib's automatic choice: on at 16 ms symbols or longer.
                radio.ldrOptimize = ldro == 2 ? (((float)(1UL << sf) / bw) >= 16.0f ? 1 : 0) : (uint8_t)ldro;
                for (int len = 0; len <= 255; len++) {
                  hal.answer = RADIOLIB_SX126X_PACKET_TYPE_LORA;
                  const long before = hal.transfers;
                  const RadioLibTime_t want = radio.getTimeOnAir((size_t)len);
                  CHECK(hal.transfers > before);
                  const long spi = hal.transfers;
                  const uint32_t got = coreSx126xAirtimeUs(radio, (size_t)len);
                  CHECK(hal.transfers == spi);
                  CHECK((RadioLibTime_t)got == want);
                  CHECK(coreAirtimeChecked(want) == got);
                  // The wrapper's whole milliseconds, as a 32-bit target computes them.
                  CHECK(got / 1000 == (uint32_t)(want / 1000));
                  combos++;
                }
              }
  printf("%ld LoRa cases compared\n", combos);

  // A wrong or garbled packet type made RadioLib answer a status code; the cached path still answers the LoRa airtime.
  radio.spreadingFactor = 8;
  radio.bandwidthKhz = 62.5f;
  radio.codingRate = 4;
  radio.preambleLengthLoRa = 16;
  radio.crcTypeLoRa = RADIOLIB_SX126X_LORA_CRC_ON;
  radio.headerType = RADIOLIB_SX126X_LORA_HEADER_EXPLICIT;
  radio.ldrOptimize = 0;
  hal.answer = RADIOLIB_SX126X_PACKET_TYPE_LORA;
  const uint32_t lora = (uint32_t)radio.getTimeOnAir(40);
  CHECK(lora > 0 && lora < 1000000);
  const uint8_t garbled[] = {0x04, 0x05, 0x7F, 0xFF};
  for (uint8_t type : garbled) {
    hal.answer = type;
    const RadioLibTime_t old = radio.getTimeOnAir(40);
    CHECK(old == (RadioLibTime_t)RADIOLIB_ERR_WRONG_MODEM);
    CHECK(coreAirtimeChecked(old) == 0);
    CHECK(coreSx126xAirtimeUs(radio, 40) == lora);
  }

  // LR11x0: the same sweep against RadioLib's LR11x0::getTimeOnAir, cached fields reached through CoreLr; still no bus traffic.
  LrHal lhal;
  lhal.answer = RADIOLIB_LR11X0_PACKET_TYPE_LORA;
  Module lmod(&lhal, 1, 2, 3, 4);
  LR1110 lr(&lmod);
  long lr_combos = 0;
  for (uint8_t sf : SFS)
    for (float bw : BWS)
      for (uint8_t cr = 0; cr <= 7; cr++)
        for (uint16_t pre : PREAMBLES)
          for (int crc = 0; crc <= 1; crc++)
            for (int hdr = 0; hdr <= 1; hdr++)
              for (int ldro = 0; ldro <= 2; ldro++) {
                CoreLr::sf(lr) = sf;
                CoreLr::khz(lr) = bw;
                CoreLr::cr(lr) = cr;
                CoreLr::pre(lr) = pre;
                CoreLr::crc(lr) = crc ? RADIOLIB_LRXXXX_LORA_CRC_ENABLED : RADIOLIB_LRXXXX_LORA_CRC_DISABLED;
                CoreLr::hdr(lr) = hdr ? RADIOLIB_LRXXXX_LORA_HEADER_IMPLICIT : RADIOLIB_LRXXXX_LORA_HEADER_EXPLICIT;
                CoreLr::ldro(lr) = ldro == 2 ? (((float)(1UL << sf) / bw) >= 16.0f ? 1 : 0) : (uint8_t)ldro;
                for (int len = 0; len <= 255; len++) {
                  const long before = lhal.transfers;
                  const RadioLibTime_t want = lr.getTimeOnAir((size_t)len);
                  CHECK(lhal.transfers > before);
                  const long spi = lhal.transfers;
                  const uint32_t got = coreLrAirtimeUs(lr, (size_t)len);
                  CHECK(lhal.transfers == spi);
                  CHECK((RadioLibTime_t)got == want);
                  CHECK(coreAirtimeChecked(want) == got);
                  CHECK(got / 1000 == (uint32_t)(want / 1000));
                  // The LR1110 wrapper's 200 ms floor sits on top of the whole milliseconds, unchanged.
                  const uint32_t ms = got / 1000, floored = ms < 200 ? 200 : ms;
                  CHECK(floored >= 200 && (ms < 200 || floored == (uint32_t)(want / 1000)));
                  lr_combos++;
                }
              }
  printf("%ld LR11x0 LoRa cases compared\n", lr_combos);

  // A packet type the chip garbles or never set: RadioLib's getModem fails and getToA then reads an unset modem; the cached path answers LoRa.
  CoreLr::sf(lr) = 7;
  CoreLr::khz(lr) = 62.5f;
  CoreLr::cr(lr) = 1;
  CoreLr::pre(lr) = 32;
  CoreLr::crc(lr) = RADIOLIB_LRXXXX_LORA_CRC_ENABLED;
  CoreLr::hdr(lr) = RADIOLIB_LRXXXX_LORA_HEADER_EXPLICIT;
  CoreLr::ldro(lr) = 0;
  lhal.answer = RADIOLIB_LR11X0_PACKET_TYPE_LORA;
  const uint32_t lr_lora = (uint32_t)lr.getTimeOnAir(40);
  CHECK(lr_lora > 0 && lr_lora < 1000000);
  const uint8_t lr_garbled[] = {RADIOLIB_LR11X0_PACKET_TYPE_NONE, 0x05, 0x7F, 0xFF};
  for (uint8_t type : lr_garbled) {
    lhal.answer = type;
    ModemType_t modem;
    CHECK(lr.getModem(&modem) == RADIOLIB_ERR_WRONG_MODEM);
    const long spi = lhal.transfers;
    CHECK(coreLrAirtimeUs(lr, 40) == lr_lora && lhal.transfers == spi);
  }
  // The accessors reach the same storage RadioLib reads: the TCXO delay the duty cycle subtracts, the cached frequency.
  CoreLr::tcxo(lr) = 5000;
  CHECK(CoreLr::tcxo(lr) == 5000);
  CoreLr::freq(lr) = 907.525f;
  CHECK(CoreLr::freq(lr) == 907.525f);

  // The fallback check: every RadioLib status code reads as 0, every real airtime passes unchanged.
  for (int code = -1; code >= INT16_MIN; code--) CHECK(coreAirtimeChecked((RadioLibTime_t)code) == 0);
  CHECK(coreAirtimeChecked(0) == 0);
  CHECK(coreAirtimeChecked(1) == 1);
  CHECK(coreAirtimeChecked(lora) == lora);
  CHECK(coreAirtimeChecked(4000000000UL) == 4000000000UL);

  if (failures) printf("%d failure(s) in %ld checks\n", failures, checks);
  else printf("airtime tests passed (%ld checks)\n", checks);
  return failures ? 1 : 0;
}
