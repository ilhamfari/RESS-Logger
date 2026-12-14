#pragma once
#include <cstdint>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

struct String {
    std::string s;
    String() {}
    String(const char *p) : s(p ? p : "") {}
    String(int v) : s(std::to_string(v)) {}
    String &operator=(const char *p) { s = p ? p : ""; return *this; }
    const char *c_str() const { return s.c_str(); }
    size_t length() const { return s.size(); }
    bool concat(const char *p) { s += p; return true; }
    String operator+(const char *p) const { String r(*this); r.s += p; return r; }
    String operator+(const String &p) const { String r(*this); r.s += p.s; return r; }
    bool operator==(const char *p) const { return s == p; }
};
inline size_t ress_strlcpy(char *d, const char *s, size_t n) {
    size_t len = strlen(s);
    if (n) { size_t c = len < n - 1 ? len : n - 1; memcpy(d, s, c); d[c] = 0; }
    return len;
}
#define strlcpy ress_strlcpy
struct SerialStub {
    template <typename... A> void printf(const char *, A...) {}
    void println(const char *) {}
};
static SerialStub Serial;
inline String operator+(const char *a, const String &b) { String r(a); r.s += b.s; return r; }
