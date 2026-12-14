#pragma once
#include "Arduino.h"
#include <map>
#include <set>
#include <vector>
#include <memory>

struct FakeDisk {
    std::map<std::string, std::string> files;
    std::set<std::string> folders;
    bool fail_writes = false;
};
inline FakeDisk disk;

struct File {
    struct State { std::string path, base; size_t pos = 0, next = 0; bool dir = false; std::vector<std::string> entries; };
    std::shared_ptr<State> st;
    operator bool() const { return static_cast<bool>(st); }
    const char *name() const { return st->base.c_str(); }
    int read() { std::string &d = disk.files[st->path]; return st->pos < d.size() ? (unsigned char)d[st->pos++] : -1; }
    size_t readBytes(char *b, size_t n) {
        std::string &d = disk.files[st->path];
        size_t c = st->pos < d.size() ? d.size() - st->pos : 0; if (c > n) c = n;
        memcpy(b, d.data() + st->pos, c); st->pos += c; return c;
    }
    size_t read(uint8_t *b, size_t n) { return readBytes((char *)b, n); }
    size_t write(const uint8_t *b, size_t n) {
        if (disk.fail_writes) return 0;
        disk.files[st->path].append((const char *)b, n); return n;
    }
    size_t print(const String &s) { return write((const uint8_t *)s.c_str(), s.length()); }
    void close() {}
    File openNextFile() {
        File f;
        if (st->next >= st->entries.size()) return f;
        const std::string p = st->entries[st->next++];
        f.st = std::make_shared<State>(); f.st->path = p; f.st->base = p.substr(p.rfind('/') + 1);
        return f;
    }
};
