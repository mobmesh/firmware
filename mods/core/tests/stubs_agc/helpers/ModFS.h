#pragma once
// Host stand-in for ModFS: files are strings in a map.
#include <map>
#include <string>

struct File {
  std::string* body = nullptr;
  bool writing = false;
  explicit operator bool() const { return body != nullptr; }
  void close() {}
};

struct FakeFS {
  std::map<std::string, std::string> files;
  bool mounted = true, fail_writes = false;
  bool begin(bool) { return mounted; }
  bool exists(const char* path) { return files.count(path) != 0; }
  bool remove(const char* path) { return files.erase(path) == 1; }
  File open(const char* path, const char* mode = "r", bool = false) {
    File f;
    if (mode[0] == 'w') {
      if (fail_writes) return f;
      files[path].clear();
      f.writing = true;
    } else if (!exists(path)) {
      return f;
    }
    f.body = &files[path];
    return f;
  }
};

extern FakeFS ModFS;
