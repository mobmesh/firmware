#pragma once
// Host stand-in for upstream's ConfigSerializer: uint8_t fields as "key=value;" text.
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <helpers/ModFS.h>

class ConfigSerializer {
  File* io = nullptr;
  bool reading = false;
protected:
  void def(const char* key, uint8_t& value) {
    const std::string tag = std::string(key) + "=";
    if (reading) {
      const size_t at = io->body->find(tag);
      if (at != std::string::npos) value = (uint8_t)atoi(io->body->c_str() + at + tag.size());
    } else {
      *io->body += tag + std::to_string(value) + ";";
    }
  }
  virtual void structure() = 0;
public:
  virtual ~ConfigSerializer() {}
  bool loadSerial(File& f) { io = &f; reading = true; structure(); return true; }
  bool saveSerial(File& f) { io = &f; reading = false; structure(); return true; }
};
