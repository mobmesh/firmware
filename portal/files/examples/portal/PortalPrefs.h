#pragma once
// MobMesh portal settings kept in flash (/portal.cfg). No user identity or keys are stored.
#include <stdint.h>

namespace portal {

enum PowerMode : uint8_t { POWER_BATTERY = 0, POWER_MAINS = 1 };

struct Prefs {
  uint32_t magic;
  uint8_t version;
  uint8_t power_mode;       // PowerMode
  uint8_t claimed;          // 1 = owner key set
  uint8_t radio_valid;      // 1 = frequency, bandwidth, SF and CR below were set by a host
  uint8_t owner_key[32];    // HMAC-SHA256(user token, "mobmesh-portal" + device id), set by the app
  uint32_t freq_hz;
  uint32_t bw_hz;
  uint8_t sf;
  uint8_t cr;
  uint8_t tx_power;
  uint8_t wifi_on_battery;  // 1 = keep the saved Wi-Fi network joined in battery mode
  uint8_t tx_valid;         // 1 = tx_power was set by a host; otherwise the board default applies
  uint8_t light_mode;       // LightMode; 0 (quiet) in files written before 0.2.17
  uint8_t reserved[46];     // second network settings go here
  uint8_t agc_guard;        // SetAgcGuard: 0 follows the firmware default (zero in files written before 0.2.49), 1 b5, 2 a3
  uint8_t loc_set;          // 1 = a location is stored below; 0 (files written before 0.2.32) = unset
  uint8_t loc_lat_e6[4];    // latitude in degrees x 1e6, i32 little-endian
  uint8_t loc_lon_e6[4];    // longitude in degrees x 1e6, i32 little-endian
  uint8_t rxdc_mode;        // RxdcPortalMode: 0 auto (zero in files written before 0.2.23), 1 off
  uint8_t rxdc_flags;       // SetRxDutyCycle flags: bit 0 FEM gate off, bit 1 false-preamble timeout on
};

static const uint32_t PREFS_MAGIC = 0x5052544C;   // "PRTL"
static const uint8_t PREFS_VERSION = 1;

// Wi-Fi network, kept in its own file (/portal-wifi.cfg). ssid empty = no network; off = 1 keeps it saved but not joined.
struct WifiPrefs {
  uint32_t magic;
  char ssid[33];
  char pass[65];
  uint8_t off;   // was struct padding before 0.2.14; only 1 means off
};

void prefsDefaults(Prefs& p);
bool wifiLoad(WifiPrefs& w);
bool wifiSave(const WifiPrefs& w);
bool prefsLoad(Prefs& p);    // false: defaults were applied
bool prefsSave(const Prefs& p);
bool prefsFactoryReset();   // formats the filesystem: every portal file goes

}  // namespace portal
