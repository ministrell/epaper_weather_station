// Minimal host-side stand-in for the Arduino core: just enough of String, Stream and
// friends for src/renderer.cpp and src/weather_decode.cpp to compile and run on a desktop.
#pragma once

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <string>
#include <algorithm>
#include <type_traits>

typedef uint8_t byte;
typedef bool boolean;

#define F(x) (x)
#define PROGMEM
#define RTC_DATA_ATTR

template <class A, class B> auto min(A a, B b) -> typename std::common_type<A, B>::type { return a < b ? a : b; }
template <class A, class B> auto max(A a, B b) -> typename std::common_type<A, B>::type { return a > b ? a : b; }
template <class T> T sq(T x) { return x * x; }
template <class T, class L, class H> T constrain(T x, L lo, H hi) { return x < lo ? lo : (x > hi ? hi : x); }

inline unsigned long millis() { return 0; }
inline void delay(unsigned long) {}

// The firmware's clock is set from the API response; the simulator does the same by
// pointing sim_now at the "current" record's dt, so renders are reproducible from saved JSON.
extern time_t sim_now;
inline time_t sim_time(time_t *t) { if (t) *t = sim_now; return sim_now; }
#define time(t) sim_time(t)

class String {
 public:
  String() {}
  String(const char *s) : s_(s ? s : "") {}
  String(const std::string &s) : s_(s) {}
  String(char c) : s_(1, c) {}
  String(int v) : s_(std::to_string(v)) {}
  String(unsigned int v) : s_(std::to_string(v)) {}
  String(long v) : s_(std::to_string(v)) {}
  String(unsigned long v) : s_(std::to_string(v)) {}
  String(long long v) : s_(std::to_string(v)) {}
  String(unsigned long long v) : s_(std::to_string(v)) {}
  String(float v, unsigned int decimals = 2) { fmt(v, decimals); }
  String(double v, unsigned int decimals = 2) { fmt(v, decimals); }

  const char *c_str() const { return s_.c_str(); }
  unsigned int length() const { return s_.size(); }
  bool isEmpty() const { return s_.empty(); }
  char charAt(unsigned int i) const { return i < s_.size() ? s_[i] : 0; }
  char operator[](unsigned int i) const { return charAt(i); }

  String substring(unsigned int from) const { return from >= s_.size() ? String() : String(s_.substr(from)); }
  String substring(unsigned int from, unsigned int to) const {
    if (from > to) std::swap(from, to);
    if (from >= s_.size()) return String();
    return String(s_.substr(from, std::min<size_t>(to, s_.size()) - from));
  }
  int indexOf(char c, unsigned int from = 0) const { auto p = s_.find(c, from); return p == std::string::npos ? -1 : (int)p; }
  int indexOf(const String &x, unsigned int from = 0) const { auto p = s_.find(x.s_, from); return p == std::string::npos ? -1 : (int)p; }
  int lastIndexOf(char c) const { auto p = s_.rfind(c); return p == std::string::npos ? -1 : (int)p; }
  bool startsWith(const String &p) const { return s_.compare(0, p.s_.size(), p.s_) == 0; }
  bool endsWith(const String &p) const {
    return p.s_.size() <= s_.size() && s_.compare(s_.size() - p.s_.size(), p.s_.size(), p.s_) == 0;
  }
  long toInt() const { return atol(s_.c_str()); }
  float toFloat() const { return atof(s_.c_str()); }
  void trim() {
    size_t b = s_.find_first_not_of(" \t\r\n"), e = s_.find_last_not_of(" \t\r\n");
    s_ = b == std::string::npos ? "" : s_.substr(b, e - b + 1);
  }
  void toUpperCase() { for (auto &c : s_) c = toupper(c); }
  void toLowerCase() { for (auto &c : s_) c = tolower(c); }
  void replace(const String &from, const String &to) {
    if (from.s_.empty()) return;
    for (size_t p = 0; (p = s_.find(from.s_, p)) != std::string::npos; p += to.s_.size()) s_.replace(p, from.s_.size(), to.s_);
  }
  bool concat(const String &x) { s_ += x.s_; return true; }
  bool concat(char c) { s_ += c; return true; }

  String &operator+=(const String &x) { s_ += x.s_; return *this; }
  String &operator+=(const char *x) { s_ += x; return *this; }
  String &operator+=(char c) { s_ += c; return *this; }
  template <class N, class = typename std::enable_if<std::is_arithmetic<N>::value && !std::is_same<N, char>::value>::type>
  String &operator+=(N n) { s_ += String(n).s_; return *this; }

  friend String operator+(const String &a, const String &b) { return String(a.s_ + b.s_); }
  friend String operator+(const String &a, const char *b) { return String(a.s_ + b); }
  friend String operator+(const char *a, const String &b) { return String(a + b.s_); }
  friend String operator+(const String &a, char c) { return String(a.s_ + c); }
  template <class N, class = typename std::enable_if<std::is_arithmetic<N>::value && !std::is_same<N, char>::value>::type>
  friend String operator+(const String &a, N n) { return a + String(n); }

  friend bool operator==(const String &a, const String &b) { return a.s_ == b.s_; }
  friend bool operator==(const String &a, const char *b) { return a.s_ == b; }
  friend bool operator!=(const String &a, const String &b) { return a.s_ != b.s_; }
  friend bool operator!=(const String &a, const char *b) { return a.s_ != b; }
  friend bool operator<(const String &a, const String &b) { return a.s_ < b.s_; }

 private:
  void fmt(double v, unsigned int decimals) {
    char buf[64];
    snprintf(buf, sizeof(buf), "%.*f", (int)decimals, v);
    s_ = buf;
  }
  std::string s_;
};

// ArduinoJson's String adapter names this Arduino type; on the host, sums are plain Strings.
class StringSumHelper : public String {
 public:
  using String::String;
};

// Byte stream as ArduinoJson expects it (read/readBytes).
class Stream {
 public:
  virtual ~Stream() {}
  virtual int read() = 0;
  virtual size_t readBytes(char *buf, size_t len) {
    size_t n = 0;
    for (int c; n < len && (c = read()) >= 0;) buf[n++] = (char)c;
    return n;
  }
};

// Serial output is disabled in the simulator (the firmware builds with DEBUG_LEVEL 0 too).
struct SerialStub {
  explicit operator bool() const { return false; }
  template <class... T> void print(T...) {}
  template <class... T> void println(T...) {}
  template <class... T> void printf(T...) {}
};
extern SerialStub Serial;
