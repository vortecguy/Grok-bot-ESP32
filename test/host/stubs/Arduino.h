// Just enough of the Arduino core for Adafruit_GFX, U8g2_for_Adafruit_GFX and src/Ui.cpp to build on a desktop,
// so the firmware's drawing code can render previews.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <string>

#ifndef ARDUINO
#define ARDUINO 100
#endif
#define PROGMEM
#define F(s) (s)
#ifndef PI
#define PI 3.1415926535897932384626433832795
#endif
#define radians(deg) ((deg) * M_PI / 180.0)
#define degrees(rad) ((rad) * 180.0 / M_PI)
typedef bool boolean;
typedef uint8_t byte;
class __FlashStringHelper;

class String {
public:
    String(const char* s = "") : s_(s ? s : "") {}
    String(const std::string& s) : s_(s) {}
    const char* c_str() const { return s_.c_str(); }
    unsigned int length() const { return (unsigned int)s_.size(); }
    void reserve(unsigned int n) { s_.reserve(n); }
    String& operator+=(const String& o) { s_ += o.s_; return *this; }
    String& operator+=(const char* o) { s_ += o; return *this; }
    String& operator+=(char c) { s_ += c; return *this; }
    friend String operator+(const String& a, const String& b) { return String(a.s_ + b.s_); }
    friend String operator+(const String& a, const char* b) { return String(a.s_ + b); }
    friend String operator+(const char* a, const String& b) { return String(a + b.s_); }
    String substring(unsigned int from, unsigned int to) const {
        if (from > s_.size()) from = s_.size();
        if (to > s_.size()) to = s_.size();
        return to > from ? String(s_.substr(from, to - from)) : String("");
    }
    String substring(unsigned int from) const { return substring(from, s_.size()); }
    int lastIndexOf(char c, unsigned int from) const {
        if (s_.empty()) return -1;
        size_t p = s_.rfind(c, from);
        return p == std::string::npos ? -1 : (int)p;
    }
    void trim() {
        size_t a = s_.find_first_not_of(" \t\r\n"), b = s_.find_last_not_of(" \t\r\n");
        s_ = a == std::string::npos ? "" : s_.substr(a, b - a + 1);
    }
    void remove(unsigned int index, unsigned int count) { s_.erase(index, count); }
private:
    std::string s_;
};

#include <algorithm>
using std::max;
using std::min;

#include "Print.h"
