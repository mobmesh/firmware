#include "PortalPrefs.h"
#include <Arduino.h>
#include <string.h>

#if defined(NRF52_PLATFORM)
  #include <InternalFileSystem.h>
  #define PORTAL_FS InternalFS
  using namespace Adafruit_LittleFS_Namespace;
#elif defined(ESP32)
  #include <SPIFFS.h>
  #define PORTAL_FS SPIFFS
#else
  #error "portal prefs: no filesystem for this platform"
#endif

#define PREFS_PATH "/portal.cfg"
#define WIFI_PATH "/portal-wifi.cfg"
#define WIFI_MAGIC 0x57494649   // "WIFI"

namespace portal {

static bool fs_ready = false;

static void fsBegin() {
  if (fs_ready) return;
#if defined(ESP32)
  fs_ready = SPIFFS.begin(true);
#else
  fs_ready = InternalFS.begin();
#endif
}

void prefsDefaults(Prefs& p) {
  memset(&p, 0, sizeof(p));
  p.magic = PREFS_MAGIC;
  p.version = PREFS_VERSION;
  p.power_mode = POWER_BATTERY;   // safe for a portable portal until the app says otherwise
}

bool prefsLoad(Prefs& p) {
  fsBegin();
  prefsDefaults(p);
  if (!fs_ready) return false;
  File f = PORTAL_FS.open(PREFS_PATH);
  if (!f) {
    // First portal boot: start clean (ESP32: other firmware's files make SPIFFS writes slow; nRF52: drop their identity and prefs).
    prefsFactoryReset();
    return false;
  }
  Prefs tmp;
  size_t n = f.read((uint8_t*)&tmp, sizeof(tmp));
  f.close();
  if (n != sizeof(tmp) || tmp.magic != PREFS_MAGIC || tmp.version != PREFS_VERSION) return false;
  p = tmp;
  return true;
}

bool prefsFactoryReset() {
  fsBegin();
#if defined(ESP32)
  SPIFFS.format();
  fs_ready = SPIFFS.begin(true);
#else
  InternalFS.format();
  fs_ready = InternalFS.begin();
#endif
  return fs_ready;
}

bool prefsSave(const Prefs& p) {
  fsBegin();
  if (!fs_ready) return false;
#if defined(NRF52_PLATFORM)
  PORTAL_FS.remove(PREFS_PATH);
  File f = PORTAL_FS.open(PREFS_PATH, FILE_O_WRITE);
#else
  File f = PORTAL_FS.open(PREFS_PATH, "w");
#endif
  if (!f) return false;
  size_t n = f.write((const uint8_t*)&p, sizeof(p));
  f.close();
  return n == sizeof(p);
}

}  // namespace portal

namespace portal {

static bool writeFile(const char* path, const void* data, size_t len) {
  fsBegin();
  if (!fs_ready) return false;
#if defined(NRF52_PLATFORM)
  PORTAL_FS.remove(path);
  File f = PORTAL_FS.open(path, FILE_O_WRITE);
#else
  File f = PORTAL_FS.open(path, "w");
#endif
  if (!f) return false;
  size_t n = f.write((const uint8_t*)data, len);
  f.close();
  return n == len;
}

bool wifiLoad(WifiPrefs& w) {
  memset(&w, 0, sizeof(w));
  fsBegin();
  if (!fs_ready) return false;
  File f = PORTAL_FS.open(WIFI_PATH);
  if (!f) return false;
  WifiPrefs tmp;
  size_t n = f.read((uint8_t*)&tmp, sizeof(tmp));
  f.close();
  if (n != sizeof(tmp) || tmp.magic != WIFI_MAGIC) return false;
  tmp.ssid[32] = 0;
  tmp.pass[64] = 0;
  tmp.off = tmp.off == 1 ? 1 : 0;
  w = tmp;
  return true;
}

bool wifiSave(const WifiPrefs& w) {
  WifiPrefs tmp = w;
  tmp.magic = WIFI_MAGIC;
  return writeFile(WIFI_PATH, &tmp, sizeof(tmp));
}

}  // namespace portal
