#include "QueryCore.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char* const READS[] = {
  "ver", "board", "clock", "region", "powersaving", "powersaving auto", "powersaving safe", "tryset", "diag", "sinkhole stats", "sinkhole advert", "sinkhole list",
  "sync.region", "sync.region publish.status", "sync.radio publish.status", "sync.time publish.status", "sync.policy publish.status",
  "stats-core", "stats-radio", "stats-packets", "power",
};

// `sinkhole list <from>`: the only read that takes an argument, and only digits.
static bool sinkholeListFrom(const char* command) {
  if (strncmp(command, "sinkhole list ", 14) != 0 || command[14] == 0) return false;
  for (const char* p = command + 14; *p; p++) if (*p < '0' || *p > '9') return false;
  return true;
}

bool queryAllowed(const char* command) {
  if (strncmp(command, "get ", 4) == 0) return true;
  for (const char* r : READS) if (strcmp(command, r) == 0) return true;
  return sinkholeListFrom(command);
}

void queryTrim(char* text) {
  char* p = text;
  while (*p == ' ' || *p == '\r' || *p == '\n') p++;
  if (p[0] == '>' && p[1] == ' ') p += 2;
  else if (p[0] == '-' && p[1] == '>' && p[2] == ' ') p += 3;
  size_t n = strlen(p);
  while (n > 0 && (p[n - 1] == ' ' || p[n - 1] == '\r' || p[n - 1] == '\n')) n--;
  memmove(text, p, n);
  text[n] = 0;
}

// Keeps text[from, from+len).
static void keep(char* text, const char* from, size_t len) {
  memmove(text, from, len);
  text[len] = 0;
}

// Field n (1-based): comma-separated when the text has a comma, else blank-separated.
static void field(char* text, int n) {
  bool commas = strchr(text, ',') != NULL;
  const char* p = text;
  for (int i = 1; ; i++) {
    while (*p == ' ' || (!commas && (*p == '\n' || *p == '\r'))) p++;
    const char* e = p;
    while (*e && (commas ? *e != ',' : (*e != ' ' && *e != '\n' && *e != '\r'))) e++;
    if (i == n) {
      const char* t = e;
      while (t > p && t[-1] == ' ') t--;
      keep(text, p, t - p);
      return;
    }
    if (!*e) { text[0] = 0; return; }
    p = e + 1;
  }
}

// The value after `key=` or `key:` at the start of a word; JSON `"key":"value"` quoting is skipped.
static void named(char* text, const char* key, size_t key_len) {
  for (const char* p = text; *p; p++) {
    bool start = p == text || p[-1] == ' ' || p[-1] == ',' || p[-1] == '\n' || p[-1] == '{' || p[-1] == '"';
    if (!start || strncmp(p, key, key_len) != 0) continue;
    const char* v = p + key_len;
    if (*v == '"') v++;
    if (*v != '=' && *v != ':') continue;
    v++;
    while (*v == ' ') v++;
    if (*v == '"') v++;
    const char* e = v;
    while (*e && *e != ',' && *e != ' ' && *e != '\n' && *e != '\r' && *e != '}' && *e != '"') e++;
    keep(text, v, e - v);
    return;
  }
  text[0] = 0;
}

// Line n (1-based), or the first line containing `needle` when needle is set.
static void line(char* text, int n, const char* needle) {
  const char* p = text;
  for (int i = 1; ; i++) {
    const char* e = p;
    while (*e && *e != '\n') e++;
    const char* t = e;
    if (t > p && t[-1] == '\r') t--;
    bool hit = needle ? false : i == n;
    if (needle) {
      for (const char* s = p; s + strlen(needle) <= t; s++) if (strncmp(s, needle, strlen(needle)) == 0) { hit = true; break; }
    }
    if (hit) { keep(text, p, t - p); return; }
    if (!*e) { text[0] = 0; return; }
    p = e + 1;
  }
}

// The first number: optional sign, digits, optional decimals.
static void number(char* text) {
  for (const char* p = text; *p; p++) {
    const char* d = p;
    if ((*d == '-' || *d == '+') && isdigit((unsigned char)d[1])) d++;
    if (!isdigit((unsigned char)*d)) continue;
    const char* e = d;
    while (isdigit((unsigned char)*e)) e++;
    if (*e == '.' && isdigit((unsigned char)e[1])) { e++; while (isdigit((unsigned char)*e)) e++; }
    keep(text, p, e - p);
    return;
  }
  text[0] = 0;
}

bool queryFilter(char* text, const char* filter) {
  if (filter[0] == '#' && filter[1] == 0) { number(text); return true; }
  if (filter[0] == '~' && filter[1]) { line(text, 0, filter + 1); return true; }
  if (filter[0] == 'L' && isdigit((unsigned char)filter[1])) { line(text, atoi(filter + 1), NULL); return true; }
  if (isdigit((unsigned char)filter[0])) { field(text, atoi(filter)); return true; }
  size_t n = strlen(filter);
  if (n > 1 && (filter[n - 1] == '=' || filter[n - 1] == ':')) { named(text, filter, n - 1); return true; }
  return false;
}

void queryRun(char* items, char* reply, size_t reply_max, void (*run)(char* command, char* out, void* ctx), void* ctx) {
  char value[161];
  size_t used = 0;
  reply[0] = 0;
  int index = 0;
  char* next = items;
  while (next && index < QUERY_MAX_ITEMS) {
    char* item = next;
    next = strchr(item, ';');
    if (next) *next++ = 0;
    index++;
    // Command, then its filters.
    char* filters = strchr(item, '|');
    if (filters) *filters++ = 0;
    while (*item == ' ') item++;
    size_t cl = strlen(item);
    while (cl > 0 && item[cl - 1] == ' ') item[--cl] = 0;

    if (!queryAllowed(item)) {
      strcpy(value, "!");
    } else {
      char command[161];
      strncpy(command, item, sizeof(command) - 1);
      command[sizeof(command) - 1] = 0;
      value[0] = 0;
      run(command, value, ctx);
      // Upstream's replies to an unknown command or setting.
      if (strncmp(value, "Unknown command", 15) == 0 || strncmp(value, "??:", 3) == 0 || value[0] == 0) strcpy(value, "?");
      else {
        queryTrim(value);
        bool ok = true;
        for (char* f = filters; f && ok; ) {
          char* fe = strchr(f, '|');
          if (fe) *fe++ = 0;
          ok = queryFilter(value, f);
          f = fe;
        }
        if (!ok) strcpy(value, "!");
      }
    }
    // Separators inside a value would split it.
    for (char* c = value; *c; c++) if (*c == QUERY_SEP || *c == QUERY_MORE) *c = ' ';

    size_t need = strlen(value) + (index > 1 ? 1 : 0);
    // Room for this value and, if more follow, the paging marker.
    size_t marker = next ? 4 : 0;
    if (used + need + marker >= reply_max) {
      if (index == 1) {  // a single value too long for one reply: cut it
        size_t room = reply_max - 1 - marker;
        value[room] = 0;
        need = room;
      } else {
        used += snprintf(reply + used, reply_max - used, "%c%d", QUERY_MORE, index);
        return;
      }
    }
    if (index > 1) reply[used++] = QUERY_SEP;
    memcpy(reply + used, value, strlen(value));
    used += strlen(value);
    reply[used] = 0;
  }
  if (next) snprintf(reply + used, reply_max - used, "%c%d", QUERY_MORE, index + 1);
}
