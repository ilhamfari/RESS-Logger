#pragma once
#include "FS.h"

static inline std::string text(const char *p) { return p; }
static inline std::string text(const String &p) { return p.s; }

struct FakeLittleFS {
    bool begin(bool) { return true; }
    template <typename P> bool exists(const P &p) { return disk.files.count(text(p)) || disk.folders.count(text(p)); }
    template <typename P> bool mkdir(const P &p) { disk.folders.insert(text(p)); return true; }
    template <typename P> File open(const P &p, const char *mode = "r") {
        const std::string path = text(p);
        File f;
        auto st = std::make_shared<File::State>();
        st->path = path; st->base = path.substr(path.rfind('/') + 1);
        if (mode[0] == 'w') { disk.files[path] = ""; }
        else if (disk.folders.count(path)) {
            st->dir = true;
            for (auto &e : disk.files) if (e.first.rfind(path + "/", 0) == 0) st->entries.push_back(e.first);
        } else if (!disk.files.count(path)) return f;
        f.st = st; return f;
    }
    template <typename A, typename B> bool rename(const A &a, const B &b) {
        if (!disk.files.count(text(a))) return false;
        disk.files[text(b)] = disk.files[text(a)]; disk.files.erase(text(a)); return true;
    }
    template <typename P> bool remove(const P &p) { return disk.files.erase(text(p)) > 0; }
};
inline FakeLittleFS LittleFS;
