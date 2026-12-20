// VisibleWeather - self-drawn weather card for the Windows desktop (Win32 + Direct2D / DirectWrite).
// Live data: Xiaomi weather API. Tray icon: temperature / weather glyph / app icon.
// Desktop rain/snow overlay follows the current weather, or a fixed off/rain/snow setting.
// Build from the project root (w64devkit / MinGW-w64 g++ + windres):
//   windres -O coff -i src/VisibleWeather.rc -o VisibleWeather.res
//   g++ -std=c++17 -O2 -municode -mwindows -finput-charset=UTF-8 -fexec-charset=UTF-8 ^
//       src/main.cpp VisibleWeather.res -o VisibleWeather.exe ^
//       -ld2d1 -ldwrite -lwindowscodecs -lole32 -luuid -lgdi32 -luser32 -lshell32 -lwinhttp -limm32 -ladvapi32 ^
//       -static-libgcc -static-libstdc++
// Run:
//   VisibleWeather.exe                      floating card + tray icon (default city: Beijing)
//   VisibleWeather.exe --city 101020100     start with another city_num
//   VisibleWeather.exe --export out.png [--city 101020100] [--dpi 192]   fetch, render, save PNG, exit
// Single-file build: VisibleWeather.exe embeds the app icon (101), the five SVG geometry sources
// (RCDATA 201-205) and the city table (RCDATA 301) via src/VisibleWeather.rc, so the exe runs
// standalone. icon\ and data\ are build-time sources (tools/build_icon.py, tools/build_cities.py);
// the code still falls back to files next to the exe if a resource is missing (dev builds without rc).

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <d2d1.h>
#include <dwrite.h>
#include <winhttp.h>
#include <winreg.h>
#include <imm.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <utility>
#include <vector>

template <class T>
struct Com {
  T* p = nullptr;
  Com() = default;
  ~Com() { reset(); }
  Com(const Com&) = delete;
  Com& operator=(const Com&) = delete;
  Com(Com&& o) noexcept : p(o.p) { o.p = nullptr; }
  Com& operator=(Com&& o) noexcept {
    if (this != &o) { reset(); p = o.p; o.p = nullptr; }
    return *this;
  }
  void reset() { if (p) { p->Release(); p = nullptr; } }
  T** put() { reset(); return &p; }
  T* operator->() const { return p; }
  explicit operator bool() const { return p != nullptr; }
};

// Explicit GUIDs: single-TU build, no dependence on uuid import symbols.
static const GUID kIID_ID2D1Factory        = { 0x06152247, 0x6f50, 0x465a, { 0x92, 0x45, 0x11, 0x8b, 0xfd, 0x3b, 0x60, 0x07 } };
static const GUID kIID_IDWriteFactory       = { 0xb859ee5a, 0xd838, 0x4b5b, { 0xa2, 0xe8, 0x1a, 0xdc, 0x7d, 0x93, 0xdb, 0x48 } };
static const GUID kCLSID_WICImagingFactory  = { 0xcacaf262, 0x9370, 0x4615, { 0xa1, 0x3b, 0x9f, 0x55, 0x39, 0xda, 0x4c, 0x0a } };
static const GUID kIID_IWICImagingFactory   = { 0xec5ec8a9, 0xc395, 0x4314, { 0x9c, 0x77, 0x54, 0xd7, 0xa9, 0x35, 0xff, 0x70 } };
static const GUID kPBgra                    = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x10 } };
static const GUID kBgra                     = { 0x6fddc324, 0x4e03, 0x4bfe, { 0xb1, 0x85, 0x3d, 0x77, 0x76, 0x8d, 0xc9, 0x0f } };
static const GUID kPngContainer             = { 0x1b7cfaf4, 0x713f, 0x473c, { 0xbb, 0xcd, 0x61, 0x37, 0x42, 0x5f, 0xae, 0xaf } };

// ---------------------------------------------------------------- layout ----
constexpr float CARD_W = 400.0f;
constexpr float CARD_H = 680.0f;
constexpr float PAD    = 24.0f;
constexpr float WIN_W  = CARD_W + PAD * 2.0f;
constexpr float WIN_H  = CARD_H + PAD * 2.0f;
constexpr float CARD_R = 26.0f;

constexpr D2D1_COLOR_F Rgb(unsigned rgb, float a = 1.0f) {
  return D2D1_COLOR_F{ float((rgb >> 16) & 0xFF) / 255.0f, float((rgb >> 8) & 0xFF) / 255.0f,
                       float(rgb & 0xFF) / 255.0f, a };
}
constexpr D2D1_COLOR_F White(float a) { return D2D1_COLOR_F{ 1.0f, 1.0f, 1.0f, a }; }
static D2D1_COLOR_F Fade(const D2D1_COLOR_F& c, float k) { return D2D1_COLOR_F{ c.r, c.g, c.b, c.a * k }; }

static const wchar_t* kWndClass = L"VisibleWeatherCard";
static const wchar_t* kWndTitle = L"Visible Weather · 天气卡片";

enum IconKind { ICON_SUN = 0, ICON_RAIN = 1, ICON_SNOW = 2, ICON_CLOUD = 3, ICON_COUNT = 4 };
enum TrayIconMode { TRAY_ICON_TEMP = 0, TRAY_ICON_WEATHER = 1, TRAY_ICON_APP = 2 };
enum LaunchMode { LAUNCH_POPUP = 0, LAUNCH_SILENT = 1 };
enum CardPositionMode { CARD_POS_CENTER = 0, CARD_POS_BOTTOM_RIGHT = 1 };
enum EffectMode { EFFECT_OFF = 0, EFFECT_RAIN = 1, EFFECT_SNOW = 2, EFFECT_AUTO = 3 };

struct Palette { D2D1_COLOR_F accent, accent2, bgTop, bgBottom, glow; };
static const Palette kPalettes[ICON_COUNT] = {
  { Rgb(0xFFD27A), Rgb(0xFF8B3D), Rgb(0x231C15, 0.97f), Rgb(0x0B0A0D, 0.97f), Rgb(0xFF9D45) }, // sunny
  { Rgb(0xC9DCFF), Rgb(0x6B98E8), Rgb(0x111B2D, 0.97f), Rgb(0x070C15, 0.97f), Rgb(0x3F78E8) }, // rain
  { Rgb(0xF2FAFF), Rgb(0x9CC9F0), Rgb(0x121C29, 0.97f), Rgb(0x070C13, 0.97f), Rgb(0x5E9FE0) }, // snow
  { Rgb(0xE6EDF6), Rgb(0x8FA5C2), Rgb(0x191F29, 0.97f), Rgb(0x0A0C11, 0.97f), Rgb(0x7E95B5) }, // cloudy / overcast
};

// ---------------------------------------------------------- weather codes ---
struct WeatherCode { int code; const wchar_t* name; };
static const WeatherCode kWeatherCodes[] = {
  { 0, L"晴" }, { 1, L"多云" }, { 2, L"阴" }, { 3, L"阵雨" }, { 4, L"雷阵雨" }, { 5, L"雷阵雨并伴有冰雹" },
  { 6, L"雨夹雪" }, { 7, L"小雨" }, { 8, L"中雨" }, { 9, L"大雨" }, { 10, L"暴雨" }, { 11, L"大暴雨" },
  { 12, L"特大暴雨" }, { 13, L"阵雪" }, { 14, L"小雪" }, { 15, L"中雪" }, { 16, L"大雪" }, { 17, L"暴雪" },
  { 18, L"雾" }, { 19, L"冻雨" }, { 20, L"沙尘暴" }, { 21, L"小雨-中雨" }, { 22, L"中雨-大雨" },
  { 23, L"大雨-暴雨" }, { 24, L"暴雨-大暴雨" }, { 25, L"大暴雨-特大暴雨" }, { 26, L"小雪-中雪" },
  { 27, L"中雪-大雪" }, { 28, L"大雪-暴雪" }, { 29, L"浮尘" }, { 30, L"扬沙" }, { 31, L"强沙尘暴" },
  { 32, L"飑" }, { 33, L"龙卷风" }, { 34, L"若高吹雪" }, { 35, L"轻雾" }, { 53, L"霾" }, { 99, L"未知" },
};

static const wchar_t* WeatherName(int code) {
  for (const WeatherCode& w : kWeatherCodes) if (w.code == code) return w.name;
  return L"未知";
}
static int IconForCode(int code) {
  const wchar_t* n = WeatherName(code);
  if (wcsstr(n, L"雪")) return ICON_SNOW;
  if (wcsstr(n, L"雨")) return ICON_RAIN;
  // cloudy / overcast, plus fog, haze and dust (no dedicated icon yet): slate cloud
  if (code == 1 || code == 2 || wcsstr(n, L"雾") || wcsstr(n, L"霾") || wcsstr(n, L"沙") || wcsstr(n, L"尘"))
    return ICON_CLOUD;
  return ICON_SUN;
}
static const wchar_t* AqiShort(int aqi) {
  if (aqi < 0) return L"";
  if (aqi <= 50) return L"优";
  if (aqi <= 100) return L"良";
  if (aqi <= 150) return L"轻度";
  if (aqi <= 200) return L"中度";
  if (aqi <= 300) return L"重度";
  return L"严重";
}

// --------------------------------------------------------------- strings ----
static std::wstring Utf8ToWide(const std::string& s) {
  if (s.empty()) return std::wstring();
  int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
  if (n <= 0) return std::wstring();
  std::wstring w((size_t)n, L'\0');
  MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
  return w;
}
static std::wstring TempStr(int v) { return std::to_wstring(v) + L"°"; }
static std::wstring OneDec(double v) {
  int t = (int)lround(v * 10.0);
  int ip = t / 10, fp = std::abs(t % 10);
  return std::to_wstring(ip) + L"." + std::to_wstring(fp);
}
static std::wstring TrimWs(const std::wstring& s) {
  size_t a = 0, b = s.size();
  while (a < b && (s[a] == L' ' || s[a] == L'\t')) ++a;
  while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t')) --b;
  return s.substr(a, b - a);
}
static bool ReadAll(const std::wstring& path, std::string& out) {
  HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                         OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE) return false;
  DWORD size = GetFileSize(h, nullptr);
  if (size == INVALID_FILE_SIZE || size == 0 || size > (1u << 20)) { CloseHandle(h); return false; }
  out.resize(size);
  DWORD got = 0;
  BOOL ok = ReadFile(h, &out[0], size, &got, nullptr);
  CloseHandle(h);
  if (!ok) { out.clear(); return false; }
  out.resize(got);
  return true;
}
static std::wstring ExeDir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  std::wstring s(buf, n ? n : 0);
  size_t p = s.find_last_of(L"\\/");
  return p == std::wstring::npos ? L"." : s.substr(0, p);
}

// ------------------------------------------------------------------ json ----
struct JVal {
  enum Type { Null, Bool, Num, Str, Arr, Obj };
  Type type = Null;
  bool b = false;
  double num = 0.0;
  std::string str;
  std::vector<JVal> arr;
  std::vector<std::pair<std::string, JVal>> obj;

  const JVal* get(const char* key) const {
    if (type != Obj) return nullptr;
    for (const auto& kv : obj) if (kv.first == key) return &kv.second;
    return nullptr;
  }
  const JVal* at(size_t i) const { return (type == Arr && i < arr.size()) ? &arr[i] : nullptr; }
  size_t count() const { return type == Arr ? arr.size() : 0; }
  double toNum(double def = 0.0) const {
    if (type == Num) return num;
    if (type == Str) {
      char* e = nullptr;
      double v = strtod(str.c_str(), &e);
      return (e && e != str.c_str()) ? v : def;
    }
    return def;
  }
  std::string toStr() const {
    if (type == Str) return str;
    if (type == Num) {
      char buf[48];
      snprintf(buf, sizeof(buf), "%.15g", num);
      return std::string(buf);
    }
    return std::string();
  }
};

static void AppendUtf8(std::string& out, unsigned cp) {
  if (cp < 0x80) out.push_back(char(cp));
  else if (cp < 0x800) {
    out.push_back(char(0xC0 | (cp >> 6)));
    out.push_back(char(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(char(0xE0 | (cp >> 12)));
    out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(char(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(char(0xF0 | (cp >> 18)));
    out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(char(0x80 | (cp & 0x3F)));
  }
}

class JParser {
 public:
  explicit JParser(const std::string& src) : s_(src) {}
  bool parse(JVal& out) {
    ws();
    if (!value(out, 0)) return false;
    ws();
    return i_ == s_.size();
  }
 private:
  const std::string& s_;
  size_t i_ = 0;
  void ws() {
    while (i_ < s_.size()) {
      char c = s_[i_];
      if (c == ' ' || c == '\n' || c == '\r' || c == '\t') ++i_;
      else break;
    }
  }
  bool hex4(unsigned& v) {
    if (i_ + 4 > s_.size()) return false;
    v = 0;
    for (int k = 0; k < 4; ++k) {
      char c = s_[i_++];
      v <<= 4;
      if (c >= '0' && c <= '9') v |= unsigned(c - '0');
      else if (c >= 'a' && c <= 'f') v |= unsigned(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') v |= unsigned(c - 'A' + 10);
      else return false;
    }
    return true;
  }
  bool string(std::string& out) {
    if (i_ >= s_.size() || s_[i_] != '"') return false;
    ++i_;
    out.clear();
    while (i_ < s_.size()) {
      unsigned char c = (unsigned char)s_[i_++];
      if (c == '"') return true;
      if (c != '\\') { out.push_back(char(c)); continue; }
      if (i_ >= s_.size()) return false;
      char e = s_[i_++];
      switch (e) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        unsigned cp = 0;
        if (!hex4(cp)) return false;
        if (cp >= 0xD800 && cp <= 0xDBFF && i_ + 1 < s_.size() && s_[i_] == '\\' && s_[i_ + 1] == 'u') {
          size_t save = i_;
          i_ += 2;
          unsigned lo = 0;
          if (hex4(lo) && lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          else i_ = save;
        }
        AppendUtf8(out, cp);
        break;
      }
      default: return false;
      }
    }
    return false;
  }
  bool value(JVal& out, int depth) {
    if (depth > 64) return false;
    ws();
    if (i_ >= s_.size()) return false;
    char c = s_[i_];
    if (c == '{') return object(out, depth);
    if (c == '[') return array(out, depth);
    if (c == '"') { out.type = JVal::Str; return string(out.str); }
    if (s_.compare(i_, 4, "true") == 0) { i_ += 4; out.type = JVal::Bool; out.b = true; return true; }
    if (s_.compare(i_, 5, "false") == 0) { i_ += 5; out.type = JVal::Bool; out.b = false; return true; }
    if (s_.compare(i_, 4, "null") == 0) { i_ += 4; out.type = JVal::Null; return true; }
    char* end = nullptr;
    double v = strtod(s_.c_str() + i_, &end);
    if (end == s_.c_str() + i_) return false;
    i_ = size_t(end - s_.c_str());
    out.type = JVal::Num;
    out.num = v;
    return true;
  }
  bool array(JVal& out, int depth) {
    out.type = JVal::Arr;
    ++i_;
    ws();
    if (i_ < s_.size() && s_[i_] == ']') { ++i_; return true; }
    while (true) {
      JVal v;
      if (!value(v, depth + 1)) return false;
      out.arr.push_back(std::move(v));
      ws();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == ',') { ++i_; continue; }
      if (s_[i_] == ']') { ++i_; return true; }
      return false;
    }
  }
  bool object(JVal& out, int depth) {
    out.type = JVal::Obj;
    ++i_;
    ws();
    if (i_ < s_.size() && s_[i_] == '}') { ++i_; return true; }
    while (true) {
      ws();
      std::string key;
      if (!string(key)) return false;
      ws();
      if (i_ >= s_.size() || s_[i_] != ':') return false;
      ++i_;
      JVal v;
      if (!value(v, depth + 1)) return false;
      out.obj.emplace_back(std::move(key), std::move(v));
      ws();
      if (i_ >= s_.size()) return false;
      if (s_[i_] == ',') { ++i_; continue; }
      if (s_[i_] == '}') { ++i_; return true; }
      return false;
    }
  }
};

// ------------------------------------------------------------ weather data --
struct HourPoint { int hour = 0; int temp = 0; int code = 0; };
struct DayPoint { int lo = 0, hi = 0, code = 0; bool dated = false; SYSTEMTIME date{}; };

struct WeatherData {
  bool valid = false;
  bool loading = false;
  std::wstring error;
  int temp = 0, feels = 0, humidity = 0, pressure = 0, code = 0;
  double windKmh = 0.0, windDir = 0.0;
  int aqi = -1;
  std::wstring updated;
  HourPoint hours[5];
  int hourCount = 0;
  DayPoint days[4];
  int dayCount = 0;
};

static double JNum(const JVal* o) { return o ? o->toNum(0.0) : 0.0; }

static bool ParseDate10(const std::string& s, SYSTEMTIME& out) {
  if (s.size() < 10) return false;
  int y = 0, m = 0, d = 0;
  if (sscanf(s.c_str(), "%d-%d-%d", &y, &m, &d) != 3) return false;
  if (y < 1970 || m < 1 || m > 12 || d < 1 || d > 31) return false;
  SYSTEMTIME st{};
  st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)d;
  FILETIME ft{};
  if (!SystemTimeToFileTime(&st, &ft)) return false;
  SYSTEMTIME loc{};
  if (!FileTimeToSystemTime(&ft, &loc)) return false;
  out = st;
  out.wDayOfWeek = loc.wDayOfWeek;
  return true;
}

static const JVal* Sub(const JVal* o, const char* key) { return o ? o->get(key) : nullptr; }
static const JVal* ValOf(const JVal* o, const char* key) { const JVal* v = Sub(o, key); return v ? v->get("value") : nullptr; }

static bool ApplyWeatherJson(const std::string& raw, WeatherData& out, std::wstring& err) {
  JVal root;
  JParser jp(raw);
  if (!jp.parse(root) || root.type != JVal::Obj) { err = L"服务器返回的数据无法解析"; return false; }
  const JVal* current = root.get("current");
  if (!current || current->type != JVal::Obj) { err = L"响应里没有当前天气"; return false; }

  WeatherData w;
  w.temp = (int)lround(JNum(ValOf(current, "temperature")));
  w.feels = (int)lround(JNum(ValOf(current, "feelsLike")));
  w.humidity = (int)lround(JNum(ValOf(current, "humidity")));
  w.pressure = (int)lround(JNum(ValOf(current, "pressure")));
  w.code = (int)lround(JNum(current->get("weather")));
  const JVal* wind = current->get("wind");
  w.windKmh = JNum(ValOf(wind, "speed"));
  w.windDir = JNum(ValOf(wind, "direction"));

  std::string pub = Sub(current, "pubTime") ? Sub(current, "pubTime")->toStr() : std::string();
  if (pub.size() >= 16 && pub[10] == 'T' && pub[13] == ':') w.updated = Utf8ToWide(pub.substr(11, 5)) + L" 更新";

  const JVal* fd = root.get("forecastDaily");
  const JVal* dTemps = ValOf(fd, "temperature");
  const JVal* dWeathers = ValOf(fd, "weather");
  const JVal* dSuns = ValOf(fd, "sunRiseSet");
  if (dTemps && dTemps->type == JVal::Arr && dWeathers && dWeathers->type == JVal::Arr) {
    size_t n = std::min<size_t>(4, std::min(dTemps->count(), dWeathers->count()));
    for (size_t i = 0; i < n; ++i) {
      DayPoint& dp = w.days[w.dayCount];
      const JVal* tv = dTemps->at(i);
      const JVal* wv = dWeathers->at(i);
      dp.hi = (int)lround(JNum(Sub(tv, "from")));
      dp.lo = (int)lround(JNum(Sub(tv, "to")));
      const JVal* fromCode = wv ? wv->get("from") : nullptr;
      dp.code = (int)lround(JNum(fromCode ? fromCode : wv));
      if (dSuns && dSuns->type == JVal::Arr && dSuns->at(i)) {
        const JVal* sv = dSuns->at(i)->get("from");
        if (sv) dp.dated = ParseDate10(sv->toStr(), dp.date);
      }
      w.dayCount++;
    }
  }

  const JVal* fh = root.get("forecastHourly");
  const JVal* hTemps = ValOf(fh, "temperature");
  const JVal* hWeathers = ValOf(fh, "weather");
  const JVal* hWinds = ValOf(fh, "wind");
  int baseHour = 0;
  if (pub.size() >= 13 && pub[10] == 'T') baseHour = atoi(pub.c_str() + 11);
  if (hTemps && hTemps->type == JVal::Arr && hWeathers && hWeathers->type == JVal::Arr) {
    size_t n = std::min<size_t>(5, std::min(hTemps->count(), hWeathers->count()));
    for (size_t i = 0; i < n; ++i) {
      HourPoint hp;
      hp.temp = (int)lround(JNum(hTemps->at(i)));
      hp.code = (int)lround(JNum(hWeathers->at(i)));
      hp.hour = (baseHour + 1 + (int)i) % 24;
      if (hWinds && hWinds->type == JVal::Arr && hWinds->at(i)) {
        const JVal* dt = hWinds->at(i)->get("datetime");
        std::string ds = dt ? dt->toStr() : std::string();
        if (ds.size() >= 13 && ds[10] == 'T') hp.hour = atoi(ds.c_str() + 11);
      }
      w.hours[w.hourCount++] = hp;
    }
  }

  int aqi = -1;
  const JVal* topAqi = root.get("aqi");
  if (topAqi && topAqi->get("aqi")) {
    double v = topAqi->get("aqi")->toNum(-1.0);
    if (v >= 0.0) aqi = (int)lround(v);
  }
  if (aqi < 0 && fd) {
    const JVal* av = ValOf(fd, "aqi");
    if (av && av->type == JVal::Arr && av->at(0)) {
      double v = av->at(0)->toNum(-1.0);
      if (v >= 0.0) aqi = (int)lround(v);
    }
  }
  w.aqi = aqi;
  w.valid = true;
  w.loading = false;
  out = std::move(w);
  return true;
}

// ------------------------------------------------------------------ cities --
struct City { std::wstring num, province, name, display; };
static std::vector<City> g_cities;
static std::vector<int> g_hot;
static int g_cityIndex = -1;
static int g_refreshMin = 30;      // auto refresh interval in minutes (5..180, step 5)
static int g_trayMode = TRAY_ICON_TEMP; // tray icon: 0 current temperature, 1 weather condition glyph, 2 app icon
static int g_launchMode = LAUNCH_POPUP; // how a normal launch starts: show the card or stay in the tray
static bool g_autoStart = false;        // HKCU Run entry currently points at this exe
static int g_cardPos = CARD_POS_CENTER; // where the card appears: center or bottom-right of the work area
static int g_effectMode = EFFECT_AUTO;   // desktop rain/snow: off, always rain, always snow, or follow weather

// Embedded resources (src/VisibleWeather.rc). A normal build needs no files next to the exe;
// the on-disk icon/ and data/ copies are build-time sources and a dev fallback.
static constexpr int kResIconApp = 101;
static constexpr int kResSvgSun = 201;
static constexpr int kResSvgCloud = 202;
static constexpr int kResSvgRain = 203;
static constexpr int kResSvgSnow = 204;
static constexpr int kResSvgGear = 205;
static constexpr int kResCities = 301;

static bool LoadResourceBytes(int id, const void*& data, DWORD& size) {
  HMODULE mod = GetModuleHandleW(nullptr);
  HRSRC hr = FindResourceW(mod, MAKEINTRESOURCEW(id), RT_RCDATA);
  if (!hr) return false;
  DWORD sz = SizeofResource(mod, hr);
  HGLOBAL hg = LoadResource(mod, hr);
  if (!hg) return false;
  const void* p = LockResource(hg);
  if (!p || sz == 0) return false;
  data = p;
  size = sz;
  return true;
}

static bool LoadCities() {
  std::string raw;
  bool found = false;
  // 1) city table embedded in the exe
  const void* resData = nullptr;
  DWORD resSize = 0;
  if (LoadResourceBytes(kResCities, resData, resSize)) {
    raw.assign(static_cast<const char*>(resData), resSize);
    found = true;
  }
  // 2) dev fallback: table next to the exe
  if (!found) {
    std::wstring exe = ExeDir();
    std::vector<std::wstring> paths = {
      exe + L"\\data\\cities.tsv", exe + L"\\cities.tsv", exe + L"\\..\\data\\cities.tsv",
      L"data\\cities.tsv", L"cities.tsv",
    };
    for (const std::wstring& p : paths) {
      if (ReadAll(p, raw)) { found = true; break; }
    }
  }
  if (!found) return false;
  g_cities.clear();
  size_t pos = 0;
  while (pos < raw.size()) {
    size_t nl = raw.find('\n', pos);
    if (nl == std::string::npos) nl = raw.size();
    std::string line = raw.substr(pos, nl - pos);
    pos = nl + 1;
    if (!line.empty() && line.back() == '\r') line.pop_back();
    if (line.empty()) continue;
    size_t t1 = line.find('\t');
    if (t1 == std::string::npos) continue;
    size_t t2 = line.find('\t', t1 + 1);
    if (t2 == std::string::npos) continue;
    City c;
    c.num = Utf8ToWide(line.substr(0, t1));
    c.province = Utf8ToWide(line.substr(t1 + 1, t2 - t1 - 1));
    c.name = Utf8ToWide(line.substr(t2 + 1));
    c.display = c.name;
    size_t dot;
    while ((dot = c.display.find(L'.')) != std::wstring::npos) c.display.replace(dot, 1, L" · ");
    g_cities.push_back(std::move(c));
  }
  if (g_cities.empty()) return false;
  g_hot.clear();
  const wchar_t* hot[] = { L"北京", L"上海", L"广州", L"深圳", L"杭州", L"成都", L"武汉", L"西安", L"南京", L"重庆", L"天津", L"苏州" };
  for (const wchar_t* hn : hot) {
    for (int i = 0; i < (int)g_cities.size(); ++i) {
      if (g_cities[i].name == hn) { g_hot.push_back(i); break; }
    }
  }
  return true;
}
static int FindCityNum(const std::wstring& num) {
  for (int i = 0; i < (int)g_cities.size(); ++i) if (g_cities[i].num == num) return i;
  return -1;
}
static void RunSearch(const std::wstring& rawQ, std::vector<int>& out) {
  out.clear();
  std::wstring q = TrimWs(rawQ);
  if (q.empty()) { out = g_hot; return; }
  struct Hit { int score; int idx; };
  std::vector<Hit> hits;
  for (int i = 0; i < (int)g_cities.size(); ++i) {
    const City& c = g_cities[i];
    int score = -1;
    if (c.name == q || c.num == q) score = 0;
    else if (c.name.compare(0, q.size(), q) == 0) score = 1;
    else if (c.name.find(q) != std::wstring::npos) score = 2;
    else if (c.province == q) score = 3;
    else if (c.province.find(q) != std::wstring::npos) score = 4;
    else if (c.num.find(q) != std::wstring::npos) score = 5;
    if (score >= 0) hits.push_back({ score, i });
  }
  std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) { return a.score < b.score; });
  for (const Hit& h : hits) out.push_back(h.idx);
}

// Remember the chosen city across launches (digits only, no parsing risk).
static std::wstring ConfigDir() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return std::wstring();
  std::wstring dir = std::wstring(buf, n) + L"\\VisibleWeather";
  CreateDirectoryW(dir.c_str(), nullptr);
  return dir;
}
static void SaveCityPref(const std::wstring& num) {
  std::wstring dir = ConfigDir();
  if (dir.empty()) return;
  HANDLE h = CreateFileW((dir + L"\\city.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD wr = 0;
  WriteFile(h, num.data(), (DWORD)(num.size() * sizeof(wchar_t)), &wr, nullptr);
  CloseHandle(h);
}
static std::wstring LoadCityPref() {
  std::wstring dir = ConfigDir();
  if (dir.empty()) return std::wstring();
  std::string raw;
  if (!ReadAll(dir + L"\\city.txt", raw)) return std::wstring();
  std::wstring w;
  for (char c : raw) if (c >= '0' && c <= '9') w.push_back((wchar_t)c);
  return w;
}

// Start with Windows: HKCU\Software\Microsoft\Windows\CurrentVersion\Run, value "VisibleWeather".
static const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
static const wchar_t* kRunValue = L"VisibleWeather";
static std::wstring AutoStartCommand() {
  wchar_t buf[MAX_PATH];
  DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
  if (n == 0 || n >= MAX_PATH) return std::wstring();
  return L"\"" + std::wstring(buf, n) + L"\"";
}
static bool IsAutoStartEnabled() {
  HKEY h = nullptr;
  if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &h) != ERROR_SUCCESS) return false;
  wchar_t data[MAX_PATH * 2 + 4];
  DWORD sz = sizeof(data), type = 0;
  LONG r = RegQueryValueExW(h, kRunValue, nullptr, &type, (LPBYTE)data, &sz);
  RegCloseKey(h);
  if (r != ERROR_SUCCESS || type != REG_SZ) return false;
  std::wstring val(data, sz / sizeof(wchar_t));
  while (!val.empty() && val.back() == L'\0') val.pop_back();
  return _wcsicmp(val.c_str(), AutoStartCommand().c_str()) == 0;
}
static bool SetAutoStart(bool enable) {
  HKEY h = nullptr;
  if (RegCreateKeyExW(HKEY_CURRENT_USER, kRunKey, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr) != ERROR_SUCCESS)
    return false;
  LONG r;
  if (enable) {
    std::wstring cmd = AutoStartCommand();
    r = RegSetValueExW(h, kRunValue, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
  } else {
    r = RegDeleteValueW(h, kRunValue);
    if (r == ERROR_FILE_NOT_FOUND) r = ERROR_SUCCESS;
  }
  RegCloseKey(h);
  return r == ERROR_SUCCESS;
}

// Settings (auto refresh minutes, tray icon kind, launch mode), stored next to the city preference.
static void LoadSettings() {
  g_autoStart = IsAutoStartEnabled();
  std::wstring dir = ConfigDir();
  if (dir.empty()) return;
  std::string raw;
  if (!ReadAll(dir + L"\\settings.txt", raw)) return;
  const char* p = strstr(raw.c_str(), "refresh=");
  if (p) {
    int m = atoi(p + 8);
    if (m >= 5 && m <= 180) g_refreshMin = m;
    if (g_refreshMin > 180) g_refreshMin = 180;
    if (g_refreshMin < 5) g_refreshMin = 5;
  }
  const char* t = strstr(raw.c_str(), "tray=");
  if (t) {
    if (strncmp(t + 5, "app", 3) == 0) g_trayMode = TRAY_ICON_APP;
    else if (strncmp(t + 5, "weather", 7) == 0) g_trayMode = TRAY_ICON_WEATHER;
    else if (strncmp(t + 5, "temp", 4) == 0) g_trayMode = TRAY_ICON_TEMP;
  }
  const char* l = strstr(raw.c_str(), "launch=");
  if (l && strncmp(l + 7, "silent", 6) == 0) g_launchMode = LAUNCH_SILENT;
  else if (l) g_launchMode = LAUNCH_POPUP;
  const char* ps = strstr(raw.c_str(), "pos=");
  if (ps) {
    if (strncmp(ps + 4, "bottomright", 11) == 0) g_cardPos = CARD_POS_BOTTOM_RIGHT;
    else if (strncmp(ps + 4, "center", 6) == 0) g_cardPos = CARD_POS_CENTER;
  }
  const char* ef = strstr(raw.c_str(), "effect=");
  if (ef) {
    if (strncmp(ef + 7, "off", 3) == 0) g_effectMode = EFFECT_OFF;
    else if (strncmp(ef + 7, "rain", 4) == 0) g_effectMode = EFFECT_RAIN;
    else if (strncmp(ef + 7, "snow", 4) == 0) g_effectMode = EFFECT_SNOW;
    else if (strncmp(ef + 7, "auto", 4) == 0) g_effectMode = EFFECT_AUTO;
  }
}
static void SaveSettings() {
  std::wstring dir = ConfigDir();
  if (dir.empty()) return;
  const char* tm = g_trayMode == TRAY_ICON_WEATHER ? "weather" : (g_trayMode == TRAY_ICON_APP ? "app" : "temp");
  const char* em = g_effectMode == EFFECT_OFF ? "off" : g_effectMode == EFFECT_RAIN ? "rain" : g_effectMode == EFFECT_SNOW ? "snow" : "auto";
  std::string body = "refresh=" + std::to_string(g_refreshMin) + "\ntray=" + tm + "\nlaunch=" +
                     (g_launchMode == LAUNCH_SILENT ? "silent" : "popup") + "\npos=" +
                     (g_cardPos == CARD_POS_BOTTOM_RIGHT ? "bottomright" : "center") + "\neffect=" + em + "\n";
  HANDLE h = CreateFileW((dir + L"\\settings.txt").c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (h == INVALID_HANDLE_VALUE) return;
  DWORD wr = 0;
  WriteFile(h, body.data(), (DWORD)body.size(), &wr, nullptr);
  CloseHandle(h);
}

// ------------------------------------------------------------------ model ---
struct ModelMetric { std::wstring label, value; };
struct ModelHour { std::wstring label, temp; int icon = -1; };
struct ModelDay { std::wstring label, low, high; int icon = -1; float lo = 0.0f, hi = 1.0f; };
struct CardModel {
  bool valid = false, loading = false;
  std::wstring statusTitle, statusSub;
  std::wstring place, temp, condition, sub, updated;
  ModelMetric metrics[4];
  ModelHour hours[6];
  ModelDay days[4];
  int heroIcon = ICON_SUN;
  Palette pal{};
};

static WeatherData g_weather;
static CardModel g_model;
static void RefreshTray();
static void SyncOverlayWithWeather();

static int WeekdayAfter(int addDays) {
  SYSTEMTIME now{};
  GetLocalTime(&now);
  FILETIME ft{};
  if (!SystemTimeToFileTime(&now, &ft)) return 0;
  ULARGE_INTEGER u;
  u.LowPart = ft.dwLowDateTime;
  u.HighPart = ft.dwHighDateTime;
  u.QuadPart += (ULONGLONG)addDays * 864000000000ULL;
  ft.dwLowDateTime = u.LowPart;
  ft.dwHighDateTime = u.HighPart;
  SYSTEMTIME st{};
  if (!FileTimeToSystemTime(&ft, &st)) return 0;
  return st.wDayOfWeek;
}
static const wchar_t* kWeekdays[7] = { L"周日", L"周一", L"周二", L"周三", L"周四", L"周五", L"周六" };
static std::wstring DayLabel(int i, const DayPoint& d) {
  if (i == 0) return L"今天";
  if (i == 1) return L"明天";
  int wd = d.dated ? (int)d.date.wDayOfWeek : WeekdayAfter(i);
  return kWeekdays[wd & 7];
}

static void BuildModel() {
  static const City kNoCity;
  CardModel m;
  const City& city = (g_cityIndex >= 0 && g_cityIndex < (int)g_cities.size()) ? g_cities[g_cityIndex] : kNoCity;
  m.place = city.display;
  m.heroIcon = ICON_SUN;
  m.pal = kPalettes[ICON_SUN];
  if (!g_weather.valid) {
    m.valid = false;
    m.loading = g_weather.loading;
    if (g_weather.loading) {
      m.statusTitle = L"正在获取天气…";
      m.statusSub = (city.display.empty() ? std::wstring() : city.display + L" · ") + L"请稍候";
    } else {
      m.statusTitle = L"天气获取失败";
      m.statusSub = (g_weather.error.empty() ? std::wstring(L"网络不可用") : g_weather.error) + L" · 点击重试";
    }
    g_model = std::move(m);
    RefreshTray();
    SyncOverlayWithWeather();
    return;
  }
  const WeatherData& w = g_weather;
  m.valid = true;
  m.heroIcon = IconForCode(w.code);
  m.pal = kPalettes[m.heroIcon];
  m.temp = TempStr(w.temp);
  m.condition = WeatherName(w.code);
  m.sub = L"体感 " + TempStr(w.feels);
  if (w.dayCount > 0) m.sub += L"   最高 " + TempStr(w.days[0].hi) + L" · 最低 " + TempStr(w.days[0].lo);
  m.updated = w.loading ? std::wstring(L"刷新中…") : w.updated;
  m.metrics[0] = { L"湿度", std::to_wstring(w.humidity) + L"%" };
  m.metrics[1] = { L"风速", OneDec(w.windKmh / 3.6) + L" m/s" };
  m.metrics[2] = { L"气压", std::to_wstring(w.pressure) + L" hPa" };
  if (w.aqi >= 0) m.metrics[3] = { L"空气质量", std::to_wstring(w.aqi) + L" " + AqiShort(w.aqi) };
  else m.metrics[3] = { L"空气质量", L"--" };
  m.hours[0] = { L"现在", TempStr(w.temp), m.heroIcon };
  for (int i = 0; i < 5; ++i) {
    if (i < w.hourCount) {
      m.hours[1 + i] = { std::to_wstring(w.hours[i].hour) + L"时", TempStr(w.hours[i].temp), IconForCode(w.hours[i].code) };
    } else {
      m.hours[1 + i] = { L"—", L"", -1 };
    }
  }
  int minLo = 0, maxHi = 0;
  if (w.dayCount > 0) {
    minLo = w.days[0].lo;
    maxHi = w.days[0].hi;
    for (int i = 1; i < w.dayCount; ++i) {
      minLo = std::min(minLo, w.days[i].lo);
      maxHi = std::max(maxHi, w.days[i].hi);
    }
  }
  float span = float(std::max(1, maxHi - minLo));
  for (int i = 0; i < 4; ++i) {
    ModelDay md;
    if (i < w.dayCount) {
      const DayPoint& d = w.days[i];
      md.label = DayLabel(i, d);
      md.low = TempStr(d.lo);
      md.high = TempStr(d.hi);
      md.icon = IconForCode(d.code);
      md.lo = float(d.lo - minLo) / span;
      md.hi = float(d.hi - minLo) / span;
    } else {
      md.label = L"—";
      md.icon = -1;
    }
    m.days[i] = md;
  }
  g_model = std::move(m);
  RefreshTray();
  SyncOverlayWithWeather();
}

// ------------------------------------------------------------- app state ----
static HWND g_hwnd = nullptr;
static float g_scale = 1.0f;
static bool g_hoverClose = false;
static bool g_hoverLoc = false;
static bool g_hoverHero = false;
static bool g_hoverGear = false;
static bool g_pickerOpen = false;
static bool g_settingsOpen = false;
static bool g_refreshEditing = false;
static std::wstring g_refreshBuf;
static std::wstring g_query;
static std::vector<int> g_pickResults;
static int g_pickSel = 0;
static int g_pickScroll = 0;
static int g_hoverRow = -1;
static bool g_caretOn = true;
static LONG g_fetchSeq = 0;

static constexpr int kRows = 10;
static constexpr float kRowTop = 158.0f;
static constexpr float kRowH = 46.0f;
static constexpr UINT_PTR kTimerCaret = 1;
static constexpr UINT_PTR kTimerRefresh = 2;
static constexpr UINT WM_APP_WEATHER = WM_APP + 1;
static constexpr UINT WM_APP_TRAY = WM_APP + 2;

static void Redraw();
static void BuildModel();
static void UpdateImePos();
static void RefreshTray();
static void AddTrayIcon();
static void RemoveTrayIcon();

static void ApplyRefreshTimer() {
  if (!g_hwnd) return;
  KillTimer(g_hwnd, kTimerRefresh);
  SetTimer(g_hwnd, kTimerRefresh, (UINT)g_refreshMin * 60000u, nullptr);
}
static int ClampRefresh(int m) {
  if (m < 5) m = 5;
  if (m > 180) m = 180;
  return m;
}
static void AdjustRefresh(int delta) {
  int v = ClampRefresh(g_refreshMin + delta);
  if (v == g_refreshMin) return;
  g_refreshMin = v;
  SaveSettings();
  ApplyRefreshTimer();
  Redraw();
}
static void SetTrayMode(int mode) {
  if (mode < TRAY_ICON_TEMP || mode > TRAY_ICON_APP || mode == g_trayMode) return;
  g_trayMode = mode;
  SaveSettings();
  RefreshTray();
  Redraw();
}
static void ToggleAutoStart() {
  SetAutoStart(!g_autoStart);
  g_autoStart = IsAutoStartEnabled();
  Redraw();
}
static void SetLaunchMode(int mode) {
  if (mode < LAUNCH_POPUP || mode > LAUNCH_SILENT || mode == g_launchMode) return;
  g_launchMode = mode;
  SaveSettings();
  Redraw();
}

// Card window position (pixels). The window carries a 24-DIP transparent shadow padding,
// so aligning its right/bottom edge to the work area leaves the visible card 24 DIP clear
// of the screen edge and the taskbar.
static void CardWindowPosFor(int pos, UINT pxW, UINT pxH, int& x, int& y) {
  if (pos == CARD_POS_BOTTOM_RIGHT) {
    RECT wa{};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0) && wa.right > wa.left && wa.bottom > wa.top) {
      x = wa.right - (int)pxW;
      y = wa.bottom - (int)pxH;
      if (x < wa.left) x = wa.left;
      if (y < wa.top) y = wa.top;
      return;
    }
    x = GetSystemMetrics(SM_CXSCREEN) - (int)pxW;
    y = GetSystemMetrics(SM_CYSCREEN) - (int)pxH;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
  } else {
    x = (GetSystemMetrics(SM_CXSCREEN) - (int)pxW) / 2;
    y = (GetSystemMetrics(SM_CYSCREEN) - (int)pxH) / 2;
  }
}
static void ApplyCardPosition() {
  if (!g_hwnd || IsIconic(g_hwnd)) return;
  RECT r{};
  if (!GetWindowRect(g_hwnd, &r)) return;
  int w = r.right - r.left, h = r.bottom - r.top;
  if (w <= 0 || h <= 0) return;
  int x = r.left, y = r.top;
  CardWindowPosFor(g_cardPos, (UINT)w, (UINT)h, x, y);
  SetWindowPos(g_hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}
static void SetCardPos(int pos) {
  if (pos < CARD_POS_CENTER || pos > CARD_POS_BOTTOM_RIGHT || pos == g_cardPos) return;
  g_cardPos = pos;
  SaveSettings();
  ApplyCardPosition();
  Redraw();
}
static void SetEffectMode(int mode) {
  if (mode < EFFECT_OFF || mode > EFFECT_AUTO || mode == g_effectMode) return;
  g_effectMode = mode;
  SaveSettings();
  SyncOverlayWithWeather();
  Redraw();
}

// Manual entry inside the refresh value box: digits only (max 3), Enter commits, Esc cancels.
static void StartRefreshEdit() {
  if (!g_settingsOpen) return;
  g_refreshEditing = true;
  g_refreshBuf.clear();
  g_caretOn = true;
  if (g_hwnd) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
  Redraw();
}
static bool CommitRefreshEdit() {
  if (!g_refreshEditing) return false;
  g_refreshEditing = false;
  bool changed = false;
  if (!g_refreshBuf.empty()) {
    int v = ClampRefresh(_wtoi(g_refreshBuf.c_str()));
    if (v != g_refreshMin) {
      g_refreshMin = v;
      SaveSettings();
      ApplyRefreshTimer();
      changed = true;
    }
  }
  g_refreshBuf.clear();
  if (g_hwnd) KillTimer(g_hwnd, kTimerCaret);
  g_caretOn = true;
  return changed;
}
static void CancelRefreshEdit() {
  if (!g_refreshEditing) return;
  g_refreshEditing = false;
  g_refreshBuf.clear();
  if (g_hwnd) KillTimer(g_hwnd, kTimerCaret);
  g_caretOn = true;
}

// -------------------------------------------------------------- graphics ----
static Com<ID2D1Factory> g_d2d;
static Com<IDWriteFactory> g_dwr;
static Com<IWICImagingFactory> g_wic;
static Com<ID2D1RoundedRectangleGeometry> g_cardClip;
static Com<ID2D1StrokeStyle> g_roundStroke;
static Com<ID2D1PathGeometry> g_iconGeo[ICON_COUNT];
static Com<ID2D1PathGeometry> g_gearGeo;

static Com<IDWriteTextFormat> g_fCity, g_fBig, g_fCond, g_fSub, g_fUpdated,
    g_fMetricLabel, g_fMetricValue, g_fPanelTitle, g_fHourLabel, g_fHourTemp,
    g_fDay, g_fDayLow, g_fDayHigh, g_fHint, g_fSearch, g_fInfo, g_fInfoRight,
    g_fRowName, g_fRowSub, g_fStatusTitle, g_fStatusSub, g_fEmptyTitle, g_fEmptySub,
    g_fSetTitle, g_fSetLabel, g_fSetValue, g_fSetBtn, g_fSeg, g_fSetInput;

static void MakeFormat(Com<IDWriteTextFormat>& out, const wchar_t* family, float size,
                       DWRITE_FONT_WEIGHT weight, DWRITE_TEXT_ALIGNMENT align) {
  if (FAILED(g_dwr->CreateTextFormat(family, nullptr, weight, DWRITE_FONT_STYLE_NORMAL,
                                     DWRITE_FONT_STRETCH_NORMAL, size, L"zh-CN", out.put())))
    return;
  out->SetTextAlignment(align);
  out->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
  out->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
}

static float TextWidth(const std::wstring& s, IDWriteTextFormat* f) {
  if (!f || s.empty()) return 0.0f;
  Com<IDWriteTextLayout> layout;
  if (FAILED(g_dwr->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, 2000.0f, 100.0f, layout.put())))
    return 0.0f;
  DWRITE_TEXT_METRICS tm{};
  if (FAILED(layout->GetMetrics(&tm))) return 0.0f;
  return tm.widthIncludingTrailingWhitespace;
}

static bool BuildGeometryFromSvgPath(const std::string& d, Com<ID2D1PathGeometry>& out) {
  Com<ID2D1PathGeometry> geo;
  if (FAILED(g_d2d->CreatePathGeometry(geo.put()))) return false;
  Com<ID2D1GeometrySink> sink;
  if (FAILED(geo->Open(sink.put()))) return false;
  sink->SetFillMode(D2D1_FILL_MODE_WINDING);

  const char* s = d.c_str();
  const size_t n = d.size();
  size_t i = 0;
  auto ws = [&]() { while (i < n && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == ',')) ++i; };
  auto num = [&](float& v) -> bool {
    ws();
    if (i >= n) return false;
    char* end = nullptr;
    v = strtof(s + i, &end);
    if (end == s + i) return false;
    i = size_t(end - s);
    return true;
  };

  float cx = 0, cy = 0, sx = 0, sy = 0;
  char cmd = 0;
  bool open = false;
  bool ok = true;
  while (ok) {
    ws();
    if (i >= n) break;
    if (isalpha((unsigned char)s[i])) cmd = s[i++];
    else if (cmd == 0) break;
    bool rel = (cmd >= 'a' && cmd <= 'z');
    char c = (char)toupper((unsigned char)cmd);
    if (c == 'M') {
      float x, y;
      if (!num(x) || !num(y)) { ok = false; break; }
      if (rel) { x += cx; y += cy; }
      if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
      sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED);
      open = true; cx = sx = x; cy = sy = y;
      cmd = rel ? 'l' : 'L';
    } else if (c == 'L') {
      float x, y;
      if (!num(x) || !num(y)) { ok = false; break; }
      if (rel) { x += cx; y += cy; }
      sink->AddLine(D2D1::Point2F(x, y)); cx = x; cy = y;
    } else if (c == 'H') {
      float x;
      if (!num(x)) { ok = false; break; }
      if (rel) x += cx;
      sink->AddLine(D2D1::Point2F(x, cy)); cx = x;
    } else if (c == 'V') {
      float y;
      if (!num(y)) { ok = false; break; }
      if (rel) y += cy;
      sink->AddLine(D2D1::Point2F(cx, y)); cy = y;
    } else if (c == 'C') {
      float x1, y1, x2, y2, x, y;
      if (!num(x1) || !num(y1) || !num(x2) || !num(y2) || !num(x) || !num(y)) { ok = false; break; }
      if (rel) { x1 += cx; y1 += cy; x2 += cx; y2 += cy; x += cx; y += cy; }
      D2D1_BEZIER_SEGMENT seg = D2D1::BezierSegment(D2D1::Point2F(x1, y1), D2D1::Point2F(x2, y2), D2D1::Point2F(x, y));
      sink->AddBezier(&seg); cx = x; cy = y;
    } else if (c == 'Z') {
      if (open) { sink->EndFigure(D2D1_FIGURE_END_CLOSED); open = false; }
      cx = sx; cy = sy; cmd = 0;
    } else {
      ok = false;
    }
  }
  if (open && ok) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
  if (!ok || FAILED(sink->Close())) return false;
  sink.reset();
  out = std::move(geo);
  return true;
}

static bool BuildGeometryFromSvgText(const std::string& text, Com<ID2D1PathGeometry>& out) {
  size_t p = text.find("d=\"");
  if (p == std::string::npos) return false;
  p += 3;
  size_t e = text.find('"', p);
  if (e == std::string::npos) return false;
  return BuildGeometryFromSvgPath(text.substr(p, e - p), out);
}
static bool LoadSvgPathGeometry(int resId, const wchar_t* fileName, Com<ID2D1PathGeometry>& out) {
  // 1) SVG text embedded in the exe
  const void* resData = nullptr;
  DWORD resSize = 0;
  if (LoadResourceBytes(resId, resData, resSize)) {
    std::string embedded(static_cast<const char*>(resData), resSize);
    if (BuildGeometryFromSvgText(embedded, out)) return true;
  }
  // 2) dev fallback: file next to the exe
  std::wstring exe = ExeDir();
  std::string text;
  bool found = false;
  const wchar_t* rels[] = { L"\\icon\\", L"\\..\\icon\\", L"\\..\\..\\icon\\", L"\\..\\..\\..\\icon\\" };
  for (const wchar_t* rel : rels) {
    if (ReadAll(exe + rel + fileName, text)) { found = true; break; }
  }
  if (!found) {
    text.clear();
    std::wstring local = std::wstring(L"icon\\") + fileName;
    found = ReadAll(local, text);
  }
  if (!found) return false;
  return BuildGeometryFromSvgText(text, out);
}
static bool LoadIconGeometry(int idx, int resId, const wchar_t* fileName) {
  return LoadSvgPathGeometry(resId, fileName, g_iconGeo[idx]);
}

// -------------------------------------------------------------- drawing -----
static void Text(ID2D1RenderTarget* rt, const wchar_t* s, IDWriteTextFormat* f,
                 float x, float y, float w, float h, const D2D1_COLOR_F& c) {
  if (!f || !s || !*s) return;
  Com<ID2D1SolidColorBrush> b;
  rt->CreateSolidColorBrush(c, b.put());
  rt->DrawText(s, (UINT32)wcslen(s), f, D2D1::RectF(x, y, x + w, y + h), b.p,
               D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
}
static void Text(ID2D1RenderTarget* rt, const std::wstring& s, IDWriteTextFormat* f,
                 float x, float y, float w, float h, const D2D1_COLOR_F& c) {
  Text(rt, s.c_str(), f, x, y, w, h, c);
}
static void FillRR(ID2D1RenderTarget* rt, float x, float y, float w, float h, float r, const D2D1_COLOR_F& c) {
  Com<ID2D1SolidColorBrush> b;
  rt->CreateSolidColorBrush(c, b.put());
  rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r), b.p);
}
static void Panel(ID2D1RenderTarget* rt, float x, float y, float w, float h, float r) {
  Com<ID2D1SolidColorBrush> fill, stroke;
  rt->CreateSolidColorBrush(White(0.058f), fill.put());
  rt->CreateSolidColorBrush(White(0.080f), stroke.put());
  D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + h), r, r);
  rt->FillRoundedRectangle(rr, fill.p);
  rt->DrawRoundedRectangle(rr, stroke.p, 1.0f);
}
static void DrawGlow(ID2D1RenderTarget* rt, float cx, float cy, float radius, const D2D1_COLOR_F& color, float alpha) {
  D2D1_GRADIENT_STOP stops[2] = {
    { 0.0f, D2D1_COLOR_F{ color.r, color.g, color.b, alpha } },
    { 1.0f, D2D1_COLOR_F{ color.r, color.g, color.b, 0.0f } },
  };
  Com<ID2D1GradientStopCollection> coll;
  rt->CreateGradientStopCollection(stops, 2, coll.put());
  Com<ID2D1RadialGradientBrush> br;
  rt->CreateRadialGradientBrush(
      D2D1::RadialGradientBrushProperties(D2D1::Point2F(cx, cy), D2D1::Point2F(0.0f, 0.0f), radius, radius),
      coll.p, br.put());
  rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), radius, radius), br.p);
}
static void DrawIcon(ID2D1RenderTarget* rt, int icon, float x, float y, float size,
                     const D2D1_COLOR_F& c0, const D2D1_COLOR_F& c1) {
  if (icon < 0 || icon >= ICON_COUNT || !g_iconGeo[icon]) return;
  float s = size / 640.0f;
  D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(x, y);
  Com<ID2D1TransformedGeometry> tg;
  if (FAILED(g_d2d->CreateTransformedGeometry(g_iconGeo[icon].p, m, tg.put()))) return;
  D2D1_GRADIENT_STOP stops[2] = { { 0.0f, c0 }, { 1.0f, c1 } };
  Com<ID2D1GradientStopCollection> coll;
  rt->CreateGradientStopCollection(stops, 2, coll.put());
  Com<ID2D1LinearGradientBrush> br;
  rt->CreateLinearGradientBrush(
      D2D1::LinearGradientBrushProperties(D2D1::Point2F(x + size * 0.18f, y + size * 0.04f),
                                          D2D1::Point2F(x + size * 0.82f, y + size * 1.00f)),
      coll.p, br.put());
  rt->FillGeometry(tg.p, br.p);
}

static void DrawWeatherBody(ID2D1RenderTarget* rt, const CardModel& m) {
  const Palette& pal = m.pal;
  if (g_hoverHero) {
    Com<ID2D1SolidColorBrush> hb;
    rt->CreateSolidColorBrush(White(0.055f), hb.put());
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(310.0f, 122.0f), 68.0f, 68.0f), hb.p);
  }
  DrawIcon(rt, m.heroIcon, 244.0f, 56.0f, 132.0f, pal.accent, pal.accent2);
  Text(rt, m.temp, g_fBig.p, 26.0f, 40.0f, 240.0f, 140.0f, White(0.97f));
  Text(rt, m.condition, g_fCond.p, 30.0f, 168.0f, 240.0f, 30.0f, White(0.96f));
  Text(rt, m.sub, g_fSub.p, 30.0f, 204.0f, 250.0f, 20.0f, White(0.58f));
  Text(rt, m.updated, g_fUpdated.p, 256.0f, 204.0f, 118.0f, 20.0f, White(0.40f));

  Panel(rt, 26.0f, 244.0f, 348.0f, 78.0f, 20.0f);
  {
    Com<ID2D1SolidColorBrush> div;
    rt->CreateSolidColorBrush(White(0.07f), div.put());
    for (int i = 1; i < 4; ++i) {
      float x = 26.0f + i * 87.0f;
      rt->DrawLine(D2D1::Point2F(x, 262.0f), D2D1::Point2F(x, 304.0f), div.p, 1.0f);
    }
  }
  for (int i = 0; i < 4; ++i) {
    float x = 26.0f + i * 87.0f;
    Text(rt, m.metrics[i].label, g_fMetricLabel.p, x, 258.0f, 87.0f, 16.0f, White(0.52f));
    Text(rt, m.metrics[i].value, g_fMetricValue.p, x, 281.0f, 87.0f, 22.0f, White(0.94f));
  }

  Panel(rt, 26.0f, 334.0f, 348.0f, 132.0f, 20.0f);
  Text(rt, L"逐小时预报", g_fPanelTitle.p, 44.0f, 346.0f, 180.0f, 18.0f, White(0.56f));
  for (int i = 0; i < 6; ++i) {
    float c = 65.0f + i * 54.0f;
    if (i == 0) {
      Com<ID2D1SolidColorBrush> pf, ps;
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.13f }, pf.put());
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.30f }, ps.put());
      D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(c - 25.0f, 370.0f, c + 25.0f, 456.0f), 22.0f, 22.0f);
      rt->FillRoundedRectangle(rr, pf.p);
      rt->DrawRoundedRectangle(rr, ps.p, 1.0f);
    }
    Text(rt, m.hours[i].label, g_fHourLabel.p, c - 27.0f, 380.0f, 54.0f, 16.0f, i == 0 ? White(0.92f) : White(0.55f));
    if (m.hours[i].icon >= 0 && m.hours[i].icon < ICON_COUNT) {
      // each forecast hour is coloured by its own weather kind, not by the current theme
      const Palette& ip = kPalettes[m.hours[i].icon];
      DrawIcon(rt, m.hours[i].icon, c - 14.0f, 400.0f, 28.0f, ip.accent, ip.accent2);
    }
    Text(rt, m.hours[i].temp, g_fHourTemp.p, c - 27.0f, 432.0f, 54.0f, 22.0f, White(0.95f));
  }

  Panel(rt, 26.0f, 478.0f, 348.0f, 170.0f, 20.0f);
  Text(rt, L"逐日预报", g_fPanelTitle.p, 44.0f, 490.0f, 180.0f, 18.0f, White(0.56f));
  for (int i = 0; i < 4; ++i) {
    const ModelDay& d = m.days[i];
    float cy = 530.0f + i * 32.0f;
    Text(rt, d.label, g_fDay.p, 44.0f, cy - 10.0f, 60.0f, 20.0f, White(0.82f));
    if (d.icon < 0) continue;
    if (d.icon < ICON_COUNT) {
      const Palette& ip = kPalettes[d.icon];
      DrawIcon(rt, d.icon, 92.0f, cy - 10.0f, 20.0f, ip.accent, ip.accent2);
    }
    Text(rt, d.low, g_fDayLow.p, 150.0f, cy - 10.0f, 74.0f, 20.0f, White(0.55f));
    FillRR(rt, 236.0f, cy - 2.0f, 86.0f, 4.0f, 2.0f, White(0.10f));
    float x0 = 236.0f + 86.0f * d.lo;
    float x1 = 236.0f + 86.0f * d.hi;
    if (x1 - x0 < 6.0f) x1 = x0 + 6.0f;
    {
      D2D1_GRADIENT_STOP stops[2] = { { 0.0f, pal.accent2 }, { 1.0f, pal.accent } };
      Com<ID2D1GradientStopCollection> coll;
      rt->CreateGradientStopCollection(stops, 2, coll.put());
      Com<ID2D1LinearGradientBrush> br;
      rt->CreateLinearGradientBrush(
          D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, 0.0f), D2D1::Point2F(x1, 0.0f)),
          coll.p, br.put());
      rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, cy - 2.5f, x1, cy + 2.5f), 2.5f, 2.5f), br.p);
    }
    Text(rt, d.high, g_fDayHigh.p, 332.0f, cy - 10.0f, 36.0f, 20.0f, White(0.95f));
  }
}

static void DrawStatusBody(ID2D1RenderTarget* rt, const CardModel& m) {
  DrawIcon(rt, m.heroIcon, 152.0f, 190.0f, 96.0f, Fade(m.pal.accent, 0.22f), Fade(m.pal.accent2, 0.12f));
  Text(rt, m.statusTitle, g_fStatusTitle.p, 26.0f, 330.0f, 348.0f, 30.0f, White(0.88f));
  Text(rt, m.statusSub, g_fStatusSub.p, 26.0f, 370.0f, 348.0f, 22.0f, White(0.45f));
  if (g_weather.loading) {
    FillRR(rt, 60.0f, 440.0f, 280.0f, 14.0f, 7.0f, White(0.045f));
    FillRR(rt, 60.0f, 466.0f, 220.0f, 14.0f, 7.0f, White(0.035f));
    FillRR(rt, 60.0f, 492.0f, 150.0f, 14.0f, 7.0f, White(0.028f));
  }
}

static void DrawPicker(ID2D1RenderTarget* rt, const CardModel& m) {
  const Palette& pal = m.pal;
  D2D1_ROUNDED_RECT field = D2D1::RoundedRect(D2D1::RectF(26.0f, 64.0f, 374.0f, 110.0f), 23.0f, 23.0f);
  {
    Com<ID2D1SolidColorBrush> fill, stroke;
    rt->CreateSolidColorBrush(White(0.065f), fill.put());
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.55f }, stroke.put());
    rt->FillRoundedRectangle(field, fill.p);
    rt->DrawRoundedRectangle(field, stroke.p, 1.2f);
  }
  {
    Com<ID2D1SolidColorBrush> b;
    rt->CreateSolidColorBrush(White(0.50f), b.put());
    rt->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(52.0f, 85.5f), 5.6f, 5.6f), b.p, 1.6f);
    rt->DrawLine(D2D1::Point2F(56.2f, 89.7f), D2D1::Point2F(60.5f, 94.0f), b.p, 1.8f);
  }
  if (g_query.empty()) {
    Text(rt, L"搜索城市 / 省份 / city_num", g_fSearch.p, 72.0f, 76.0f, 290.0f, 26.0f, White(0.30f));
  } else {
    Text(rt, g_query, g_fSearch.p, 72.0f, 76.0f, 290.0f, 26.0f, White(0.95f));
  }
  if (g_caretOn) {
    float tw = g_query.empty() ? 0.0f : TextWidth(g_query, g_fSearch.p);
    Com<ID2D1SolidColorBrush> cb;
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.95f }, cb.put());
    rt->DrawLine(D2D1::Point2F(73.0f + tw, 78.0f), D2D1::Point2F(73.0f + tw, 96.0f), cb.p, 1.6f);
  }
  {
    int n = (int)g_pickResults.size();
    std::wstring left = g_query.empty() ? std::wstring(L"热门城市") : (L"找到 " + std::to_wstring(n) + L" 个结果");
    Text(rt, left, g_fInfo.p, 44.0f, 122.0f, 200.0f, 18.0f, White(0.50f));
    Text(rt, L"↑↓ 选择 · Enter 确认 · Esc 取消", g_fInfoRight.p, 140.0f, 122.0f, 234.0f, 18.0f, White(0.32f));
  }
  Panel(rt, 26.0f, 148.0f, 348.0f, 478.0f, 20.0f);

  const int n = (int)g_pickResults.size();
  if (n == 0) {
    Text(rt, L"没有找到匹配的城市", g_fEmptyTitle.p, 26.0f, 340.0f, 348.0f, 24.0f, White(0.68f));
    Text(rt, L"换个关键词试试，支持城市名、省份或 city_num", g_fEmptySub.p, 26.0f, 372.0f, 348.0f, 18.0f, White(0.38f));
    return;
  }
  int first = std::max(0, std::min(g_pickScroll, std::max(0, n - kRows)));
  for (int r = 0; r < kRows; ++r) {
    int idx = first + r;
    if (idx >= n) break;
    const City& c = g_cities[g_pickResults[idx]];
    float top = kRowTop + r * kRowH;
    bool sel = (idx == g_pickSel);
    bool hov = (idx == g_hoverRow);
    if (sel || hov) {
      Com<ID2D1SolidColorBrush> b;
      if (sel) rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.14f }, b.put());
      else rt->CreateSolidColorBrush(White(0.055f), b.put());
      rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(36.0f, top + 3.0f, 364.0f, top + 43.0f), 12.0f, 12.0f), b.p);
    }
    Text(rt, c.display, g_fRowName.p, 50.0f, top + 5.0f, 280.0f, 22.0f, White(sel ? 1.0f : 0.92f));
    std::wstring subline = c.province + L" · " + c.num;
    Text(rt, subline, g_fRowSub.p, 50.0f, top + 26.0f, 280.0f, 16.0f, White(0.42f));
    if (sel) {
      Com<ID2D1SolidColorBrush> b;
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.95f }, b.put());
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(350.0f, top + 23.0f), 3.2f, 3.2f), b.p);
    }
  }
  if (n > kRows) {
    float trackX = 367.0f, trackY = 160.0f, trackH = 452.0f;
    FillRR(rt, trackX, trackY, 3.0f, trackH, 1.5f, White(0.07f));
    float thumbH = std::max(24.0f, trackH * float(kRows) / float(n));
    int maxScroll = std::max(1, n - kRows);
    float thumbY = trackY + (trackH - thumbH) * float(first) / float(maxScroll);
    FillRR(rt, trackX, thumbY, 3.0f, thumbH, 1.5f, D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.65f });
  }
}

static float GearCenterX(float placeW) {
  float pillR = 42.0f + placeW + 26.0f;
  return std::min(pillR + 21.0f, 318.0f);
}

// Settings page: auto refresh, tray icon kind, card position, desktop effect, startup/launch.
static void DrawSettings(ID2D1RenderTarget* rt, const CardModel& m) {
  const Palette& pal = m.pal;
  Text(rt, L"设置", g_fSetTitle.p, 30.0f, 58.0f, 200.0f, 28.0f, White(0.95f));

  auto seg = [&](float x, float y, float w, const wchar_t* label, bool active) {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(x, y, x + w, y + 40.0f), 20.0f, 20.0f);
    Com<ID2D1SolidColorBrush> fill, stroke;
    if (active) {
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.16f }, fill.put());
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.55f }, stroke.put());
    } else {
      rt->CreateSolidColorBrush(White(0.045f), fill.put());
      rt->CreateSolidColorBrush(White(0.085f), stroke.put());
    }
    rt->FillRoundedRectangle(rr, fill.p);
    rt->DrawRoundedRectangle(rr, stroke.p, 1.0f);
    Text(rt, label, g_fSeg.p, x, y + 9.0f, w, 22.0f, active ? White(0.98f) : White(0.58f));
  };

  // --- auto refresh ---
  Panel(rt, 26.0f, 92.0f, 348.0f, 84.0f, 20.0f);
  Text(rt, L"自动刷新", g_fSetLabel.p, 44.0f, 100.0f, 200.0f, 20.0f, White(0.92f));
  Text(rt, L"5–180 分钟 · 可点击输入", g_fInfoRight.p, 152.0f, 102.0f, 204.0f, 16.0f, White(0.36f));
  {
    // minus button
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(44.0f, 126.0f, 88.0f, 166.0f), 12.0f, 12.0f);
    Com<ID2D1SolidColorBrush> fill, stroke, ink;
    rt->CreateSolidColorBrush(White(0.065f), fill.put());
    rt->CreateSolidColorBrush(White(0.10f), stroke.put());
    rt->CreateSolidColorBrush(White(g_refreshMin > 5 ? 0.90f : 0.28f), ink.put());
    rt->FillRoundedRectangle(rr, fill.p);
    rt->DrawRoundedRectangle(rr, stroke.p, 1.0f);
    rt->DrawLine(D2D1::Point2F(59.0f, 146.0f), D2D1::Point2F(73.0f, 146.0f), ink.p, 1.8f, g_roundStroke.p);
  }
  {
    // value box (click to type minutes directly)
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(98.0f, 126.0f, 302.0f, 166.0f), 12.0f, 12.0f);
    Com<ID2D1SolidColorBrush> fill, stroke;
    rt->CreateSolidColorBrush(White(g_refreshEditing ? 0.075f : 0.045f), fill.put());
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, g_refreshEditing ? 0.85f : 0.30f }, stroke.put());
    rt->FillRoundedRectangle(rr, fill.p);
    rt->DrawRoundedRectangle(rr, stroke.p, g_refreshEditing ? 1.3f : 1.0f);
    if (!g_refreshEditing) {
      Text(rt, std::to_wstring(g_refreshMin) + L" 分钟", g_fSetValue.p, 98.0f, 133.0f, 204.0f, 24.0f, White(0.95f));
    } else {
      Com<ID2D1SolidColorBrush> cb;
      rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.95f }, cb.put());
      if (g_refreshBuf.empty()) {
        if (g_caretOn) rt->DrawLine(D2D1::Point2F(115.0f, 134.0f), D2D1::Point2F(115.0f, 158.0f), cb.p, 1.6f);
        Text(rt, L"输入 5–180", g_fSetInput.p, 121.0f, 133.0f, 170.0f, 24.0f, White(0.30f));
      } else {
        Text(rt, g_refreshBuf, g_fSetInput.p, 114.0f, 133.0f, 170.0f, 24.0f, White(0.97f));
        if (g_caretOn) {
          float tw = TextWidth(g_refreshBuf, g_fSetInput.p);
          rt->DrawLine(D2D1::Point2F(114.0f + tw + 1.5f, 134.0f), D2D1::Point2F(114.0f + tw + 1.5f, 158.0f), cb.p, 1.6f);
        }
      }
    }
  }
  {
    // plus button
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(312.0f, 126.0f, 356.0f, 166.0f), 12.0f, 12.0f);
    Com<ID2D1SolidColorBrush> fill, stroke, ink;
    rt->CreateSolidColorBrush(White(0.065f), fill.put());
    rt->CreateSolidColorBrush(White(0.10f), stroke.put());
    rt->CreateSolidColorBrush(White(g_refreshMin < 180 ? 0.90f : 0.28f), ink.put());
    rt->FillRoundedRectangle(rr, fill.p);
    rt->DrawRoundedRectangle(rr, stroke.p, 1.0f);
    rt->DrawLine(D2D1::Point2F(327.0f, 146.0f), D2D1::Point2F(341.0f, 146.0f), ink.p, 1.8f, g_roundStroke.p);
    rt->DrawLine(D2D1::Point2F(334.0f, 139.0f), D2D1::Point2F(334.0f, 153.0f), ink.p, 1.8f, g_roundStroke.p);
  }

  // --- tray icon ---
  Panel(rt, 26.0f, 185.0f, 348.0f, 84.0f, 20.0f);
  Text(rt, L"托盘图标", g_fSetLabel.p, 44.0f, 193.0f, 150.0f, 20.0f, White(0.92f));
  Text(rt, L"按当前天气显示 晴 / 云 / 雨 / 雪", g_fInfoRight.p, 152.0f, 195.0f, 204.0f, 16.0f, White(0.36f));
  seg(44.0f, 219.0f, 98.0f, L"当前温度", g_trayMode == TRAY_ICON_TEMP);
  seg(151.0f, 219.0f, 98.0f, L"天气状况", g_trayMode == TRAY_ICON_WEATHER);
  seg(258.0f, 219.0f, 98.0f, L"应用图标", g_trayMode == TRAY_ICON_APP);

  // --- card position ---
  Panel(rt, 26.0f, 278.0f, 348.0f, 64.0f, 20.0f);
  Text(rt, L"卡片出现位置", g_fSetLabel.p, 44.0f, 296.0f, 100.0f, 20.0f, White(0.92f));
  seg(152.0f, 290.0f, 98.0f, L"右下", g_cardPos == CARD_POS_BOTTOM_RIGHT);
  seg(258.0f, 290.0f, 98.0f, L"中央", g_cardPos == CARD_POS_CENTER);

  // --- desktop rain/snow effect ---
  Panel(rt, 26.0f, 351.0f, 348.0f, 84.0f, 20.0f);
  Text(rt, L"桌面雨雪", g_fSetLabel.p, 44.0f, 360.0f, 160.0f, 20.0f, White(0.92f));
  Text(rt, L"托盘右键菜单也可切换", g_fInfoRight.p, 180.0f, 362.0f, 176.0f, 16.0f, White(0.36f));
  seg(44.0f, 385.0f, 72.0f, L"不显示", g_effectMode == EFFECT_OFF);
  seg(124.0f, 385.0f, 72.0f, L"雨", g_effectMode == EFFECT_RAIN);
  seg(204.0f, 385.0f, 72.0f, L"雪", g_effectMode == EFFECT_SNOW);
  seg(284.0f, 385.0f, 72.0f, L"跟随天气", g_effectMode == EFFECT_AUTO);

  // --- startup ---
  Panel(rt, 26.0f, 444.0f, 348.0f, 132.0f, 20.0f);
  Text(rt, L"开机自启动", g_fSetLabel.p, 44.0f, 452.0f, 240.0f, 20.0f, White(0.92f));
  Text(rt, L"登录 Windows 后自动运行本程序", g_fInfo.p, 44.0f, 471.0f, 260.0f, 16.0f, White(0.42f));
  {
    // toggle switch (the whole row is clickable)
    D2D1_ROUNDED_RECT tr = D2D1::RoundedRect(D2D1::RectF(302.0f, 452.0f, 356.0f, 480.0f), 14.0f, 14.0f);
    Com<ID2D1SolidColorBrush> fill, knob;
    if (g_autoStart) rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.60f }, fill.put());
    else rt->CreateSolidColorBrush(White(0.12f), fill.put());
    rt->FillRoundedRectangle(tr, fill.p);
    rt->CreateSolidColorBrush(g_autoStart ? D2D1_COLOR_F{ 1.0f, 1.0f, 1.0f, 0.98f } : White(0.62f), knob.put());
    float kx = g_autoStart ? 341.0f : 317.0f;
    rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, 466.0f), 10.0f, 10.0f), knob.p);
  }
  {
    Com<ID2D1SolidColorBrush> div;
    rt->CreateSolidColorBrush(White(0.065f), div.put());
    rt->DrawLine(D2D1::Point2F(44.0f, 492.0f), D2D1::Point2F(356.0f, 492.0f), div.p, 1.0f);
  }
  Text(rt, L"启动方式", g_fSetLabel.p, 44.0f, 500.0f, 130.0f, 20.0f, White(0.92f));
  Text(rt, L"开机自启动与双击均生效", g_fInfoRight.p, 190.0f, 502.0f, 166.0f, 16.0f, White(0.36f));
  seg(44.0f, 526.0f, 150.0f, L"静默启动", g_launchMode == LAUNCH_SILENT);
  seg(206.0f, 526.0f, 150.0f, L"弹窗卡片", g_launchMode == LAUNCH_POPUP);

  // --- done ---
  {
    D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(130.0f, 592.0f, 270.0f, 628.0f), 18.0f, 18.0f);
    Com<ID2D1SolidColorBrush> fill, stroke;
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.16f }, fill.put());
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.42f }, stroke.put());
    rt->FillRoundedRectangle(rr, fill.p);
    rt->DrawRoundedRectangle(rr, stroke.p, 1.0f);
    Text(rt, L"完成", g_fSetBtn.p, 130.0f, 598.5f, 140.0f, 24.0f, White(0.96f));
  }
}

static void DrawCard(ID2D1RenderTarget* rt, const CardModel& m) {
  const Palette& pal = m.pal;
  rt->SetTransform(D2D1::Matrix3x2F::Identity());
  rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);

  {
    Com<ID2D1SolidColorBrush> b;
    rt->CreateSolidColorBrush(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.022f }, b.put());
    for (int i = 0; i < 18; ++i) {
      float e = 1.5f + (17 - i) * 0.9f;
      b->SetColor(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.022f });
      D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(
          D2D1::RectF(PAD - e, PAD - e + 7.0f, PAD + CARD_W + e, PAD + CARD_H + e + 7.0f), CARD_R + e, CARD_R + e);
      rt->FillRoundedRectangle(rr, b.p);
    }
  }

  rt->SetTransform(D2D1::Matrix3x2F::Translation(PAD, PAD));

  {
    D2D1_GRADIENT_STOP stops[2] = { { 0.0f, pal.bgTop }, { 1.0f, pal.bgBottom } };
    Com<ID2D1GradientStopCollection> coll;
    rt->CreateGradientStopCollection(stops, 2, coll.put());
    Com<ID2D1LinearGradientBrush> bg;
    rt->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(110.0f, 0.0f), D2D1::Point2F(290.0f, CARD_H)),
        coll.p, bg.put());
    rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, CARD_W, CARD_H), CARD_R, CARD_R), bg.p);
  }

  rt->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), g_cardClip.p), nullptr);
  DrawGlow(rt, 310.0f, 122.0f, 176.0f, pal.glow, 0.34f);
  DrawGlow(rt, 310.0f, 122.0f, 88.0f, pal.accent, 0.18f);
  DrawGlow(rt, 10.0f, 670.0f, 190.0f, pal.glow, 0.10f);
  {
    D2D1_GRADIENT_STOP stops[2] = { { 0.0f, White(0.055f) }, { 1.0f, White(0.0f) } };
    Com<ID2D1GradientStopCollection> coll;
    rt->CreateGradientStopCollection(stops, 2, coll.put());
    Com<ID2D1LinearGradientBrush> sheen;
    rt->CreateLinearGradientBrush(
        D2D1::LinearGradientBrushProperties(D2D1::Point2F(0.0f, 0.0f), D2D1::Point2F(0.0f, 170.0f)),
        coll.p, sheen.put());
    rt->FillRectangle(D2D1::RectF(0, 0, CARD_W, 170.0f), sheen.p);
  }
  rt->PopLayer();

  {
    Com<ID2D1SolidColorBrush> rim;
    rt->CreateSolidColorBrush(White(0.085f), rim.put());
    rt->DrawRoundedRectangle(
        D2D1::RoundedRect(D2D1::RectF(0.5f, 0.5f, CARD_W - 0.5f, CARD_H - 0.5f), CARD_R - 0.5f, CARD_R - 0.5f), rim.p, 1.0f);
  }

  // Header: place button (dot + name + chevron + hover pill) and close button.
  {
    float placeW = TextWidth(m.place, g_fCity.p);
    if (g_hoverLoc || g_pickerOpen) {
      float pillR = 42.0f + placeW + 26.0f;
      FillRR(rt, 18.0f, 16.0f, pillR - 18.0f, 34.0f, 17.0f, White(g_pickerOpen ? 0.085f : 0.065f));
    }
    FillRR(rt, 29.0f, 30.0f, 5.0f, 5.0f, 2.5f, D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.95f });
    Text(rt, m.place, g_fCity.p, 42.0f, 21.0f, 300.0f, 22.0f, White(0.74f));
    {
      float cxp = 42.0f + placeW + 9.0f;
      float cyp = 32.0f;
      Com<ID2D1SolidColorBrush> cb;
      rt->CreateSolidColorBrush(White(g_pickerOpen ? 0.85f : 0.50f), cb.put());
      ID2D1StrokeStyle* round = g_roundStroke.p;
      if (g_pickerOpen) {
        rt->DrawLine(D2D1::Point2F(cxp - 3.5f, cyp + 1.5f), D2D1::Point2F(cxp, cyp - 2.0f), cb.p, 1.6f, round);
        rt->DrawLine(D2D1::Point2F(cxp, cyp - 2.0f), D2D1::Point2F(cxp + 3.5f, cyp + 1.5f), cb.p, 1.6f, round);
      } else {
        rt->DrawLine(D2D1::Point2F(cxp - 3.5f, cyp - 1.5f), D2D1::Point2F(cxp, cyp + 2.0f), cb.p, 1.6f, round);
        rt->DrawLine(D2D1::Point2F(cxp, cyp + 2.0f), D2D1::Point2F(cxp + 3.5f, cyp - 1.5f), cb.p, 1.6f, round);
      }
    }
  }
  // Settings (gear) button, right of the place pill.
  {
    float gx = GearCenterX(TextWidth(m.place, g_fCity.p));
    float gy = 33.0f;
    if (g_hoverGear || g_settingsOpen) {
      Com<ID2D1SolidColorBrush> hb;
      if (g_settingsOpen) rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.16f }, hb.put());
      else rt->CreateSolidColorBrush(White(0.065f), hb.put());
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(gx, gy), 15.0f, 15.0f), hb.p);
    }
    Com<ID2D1SolidColorBrush> ib;
    if (g_settingsOpen) rt->CreateSolidColorBrush(D2D1_COLOR_F{ pal.accent.r, pal.accent.g, pal.accent.b, 0.95f }, ib.put());
    else rt->CreateSolidColorBrush(White(g_hoverGear ? 0.92f : 0.58f), ib.put());
    if (g_gearGeo) {
      float sz = 18.0f;
      D2D1_MATRIX_3X2_F gm = D2D1::Matrix3x2F::Scale(sz / 640.0f, sz / 640.0f) *
                             D2D1::Matrix3x2F::Translation(gx - sz * 0.5f, gy - sz * 0.5f);
      Com<ID2D1TransformedGeometry> tg;
      if (SUCCEEDED(g_d2d->CreateTransformedGeometry(g_gearGeo.p, gm, tg.put()))) rt->FillGeometry(tg.p, ib.p);
    }
  }
  {
    float cx = CARD_W - 39.0f, cy = 37.0f;
    if (g_hoverClose) {
      Com<ID2D1SolidColorBrush> hb;
      rt->CreateSolidColorBrush(White(0.13f), hb.put());
      rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 15.0f, 15.0f), hb.p);
    }
    Com<ID2D1SolidColorBrush> xb;
    rt->CreateSolidColorBrush(White(g_hoverClose ? 0.95f : 0.55f), xb.put());
    rt->DrawLine(D2D1::Point2F(cx - 4.5f, cy - 4.5f), D2D1::Point2F(cx + 4.5f, cy + 4.5f), xb.p, 1.6f);
    rt->DrawLine(D2D1::Point2F(cx + 4.5f, cy - 4.5f), D2D1::Point2F(cx - 4.5f, cy + 4.5f), xb.p, 1.6f);
  }

  if (g_pickerOpen) DrawPicker(rt, m);
  else if (g_settingsOpen) DrawSettings(rt, m);
  else if (m.valid) DrawWeatherBody(rt, m);
  else DrawStatusBody(rt, m);

  {
    const wchar_t* hint = g_pickerOpen ? L"选择城市后将立即获取该城市的实时天气"
                         : g_settingsOpen ? L"设置会自动保存并立即生效"
                                          : L"数据来源小米天气，点击天气图标手动刷新";
    Text(rt, hint, g_fHint.p, 26.0f, 654.0f, 348.0f, 16.0f, White(0.32f));
  }
}

// --------------------------------------------------------------- surface ----
struct Surface {
  UINT pxW = 0, pxH = 0;
  float dpi = 96.0f;
  HDC memDC = nullptr;
  HBITMAP bmp = nullptr;
  void* bits = nullptr;
  HGDIOBJ oldBmp = nullptr;
  Com<ID2D1DCRenderTarget> rt;
};
static Surface g_s;

static void DestroySurface(Surface& s) {
  s.rt.reset();
  if (s.memDC) {
    if (s.oldBmp) SelectObject(s.memDC, s.oldBmp);
    DeleteDC(s.memDC);
  }
  if (s.bmp) DeleteObject(s.bmp);
  s.memDC = nullptr; s.bmp = nullptr; s.bits = nullptr; s.oldBmp = nullptr; s.pxW = 0; s.pxH = 0;
}

static bool CreateSurface(Surface& s, UINT pxW, UINT pxH, float dpi) {
  DestroySurface(s);
  HDC screen = GetDC(nullptr);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = (LONG)pxW;
  bi.bmiHeader.biHeight = -(LONG)pxH;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (!bmp) return false;
  HDC mem = CreateCompatibleDC(nullptr);
  if (!mem) { DeleteObject(bmp); return false; }
  HGDIOBJ old = SelectObject(mem, bmp);
  D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
      D2D1_RENDER_TARGET_TYPE_DEFAULT,
      D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dpi, dpi);
  Com<ID2D1DCRenderTarget> rt;
  if (FAILED(g_d2d->CreateDCRenderTarget(&props, rt.put()))) {
    SelectObject(mem, old); DeleteDC(mem); DeleteObject(bmp); return false;
  }
  RECT rc = { 0, 0, (LONG)pxW, (LONG)pxH };
  if (FAILED(rt->BindDC(mem, &rc))) {
    SelectObject(mem, old); DeleteDC(mem); DeleteObject(bmp); return false;
  }
  rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
  rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
  s.pxW = pxW; s.pxH = pxH; s.dpi = dpi; s.memDC = mem; s.bmp = bmp; s.bits = bits; s.oldBmp = old;
  s.rt = std::move(rt);
  return true;
}

static bool RenderCard() {
  if (!g_s.rt) return false;
  ID2D1RenderTarget* rt = g_s.rt.p;
  rt->BeginDraw();
  rt->SetTransform(D2D1::Matrix3x2F::Identity());
  rt->Clear(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.0f });
  DrawCard(rt, g_model);
  return SUCCEEDED(rt->EndDraw());
}

static bool ExportPng(const std::wstring& path) {
  if (!g_s.bits) return false;
  UINT stride = g_s.pxW * 4;
  Com<IWICBitmap> wbmp;
  if (FAILED(g_wic->CreateBitmapFromMemory(g_s.pxW, g_s.pxH, kPBgra, stride,
                                           stride * g_s.pxH, (BYTE*)g_s.bits, wbmp.put())))
    return false;
  Com<IWICStream> stream;
  if (FAILED(g_wic->CreateStream(stream.put()))) return false;
  if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
  Com<IWICBitmapEncoder> enc;
  if (FAILED(g_wic->CreateEncoder(kPngContainer, nullptr, enc.put()))) return false;
  if (FAILED(enc->Initialize(stream.p, WICBitmapEncoderNoCache))) return false;
  Com<IWICBitmapFrameEncode> frame;
  if (FAILED(enc->CreateNewFrame(frame.put(), nullptr))) return false;
  if (FAILED(frame->Initialize(nullptr))) return false;
  if (FAILED(frame->SetSize(g_s.pxW, g_s.pxH))) return false;
  WICPixelFormatGUID pf = kBgra;
  frame->SetPixelFormat(&pf);
  if (FAILED(frame->WriteSource(wbmp.p, nullptr))) return false;
  if (FAILED(frame->Commit())) return false;
  return SUCCEEDED(enc->Commit());
}

// ---------------------------------------------------------------- network ---
struct FetchJob {
  std::wstring num;
  LONG seq = 0;
  bool ok = false;
  std::string raw;
  std::wstring error;
};

static bool HttpGet(const wchar_t* host, const std::wstring& path, std::string& out, std::wstring& err) {
  out.clear();
  HINTERNET ses = WinHttpOpen(L"VisibleWeather/0.1", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                              WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
  if (!ses) { err = L"无法初始化网络 (" + std::to_wstring(GetLastError()) + L")"; return false; }
  WinHttpSetTimeouts(ses, 5000, 5000, 8000, 12000);
  HINTERNET con = WinHttpConnect(ses, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
  HINTERNET req = nullptr;
  bool good = false;
  do {
    if (!con) { err = L"无法连接服务器 (" + std::to_wstring(GetLastError()) + L")"; break; }
    req = WinHttpOpenRequest(con, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                             WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!req) { err = L"无法创建请求 (" + std::to_wstring(GetLastError()) + L")"; break; }
    WinHttpAddRequestHeaders(req, L"Accept: application/json", (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD);
    if (!WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(req, nullptr)) {
      err = L"网络请求失败 (" + std::to_wstring(GetLastError()) + L")";
      break;
    }
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                        WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz, WINHTTP_NO_HEADER_INDEX);
    if (status != 200) { err = L"服务器返回 " + std::to_wstring(status); break; }
    good = true;
    for (;;) {
      DWORD avail = 0;
      if (!WinHttpQueryDataAvailable(req, &avail)) {
        err = L"读取响应失败 (" + std::to_wstring(GetLastError()) + L")";
        good = false; break;
      }
      if (avail == 0) break;
      std::string chunk((size_t)avail, '\0');
      DWORD got = 0;
      if (!WinHttpReadData(req, &chunk[0], avail, &got)) {
        err = L"读取响应失败 (" + std::to_wstring(GetLastError()) + L")";
        good = false; break;
      }
      out.append(chunk.data(), got);
      if (out.size() > (1u << 20)) { err = L"响应数据过大"; good = false; break; }
    }
  } while (false);
  if (req) WinHttpCloseHandle(req);
  if (con) WinHttpCloseHandle(con);
  WinHttpCloseHandle(ses);
  return good;
}

static std::wstring WeatherPath(const std::wstring& num) {
  return L"/wtr-v3/weather/all?latitude=0&longitude=0&isLocated=true&locationKey=weathercn%3A" + num +
         L"&days=5&appKey=weather20151024&sign=zUFJoAR2ZVrDy1vF3D07&isGlobal=false&locale=zh_cn";
}

static DWORD WINAPI FetchThreadProc(LPVOID param) {
  FetchJob* job = (FetchJob*)param;
  job->ok = HttpGet(L"weatherapi.market.xiaomi.com", WeatherPath(job->num), job->raw, job->error);
  HWND hwnd = g_hwnd;
  if (!hwnd || !PostMessageW(hwnd, WM_APP_WEATHER, 0, (LPARAM)job)) delete job;
  return 0;
}

static void StartFetch(bool keepExisting) {
  if (g_cityIndex < 0 || g_cityIndex >= (int)g_cities.size()) return;
  LONG seq = ++g_fetchSeq;
  if (!keepExisting) {
    WeatherData w;
    w.loading = true;
    g_weather = std::move(w);
  } else {
    g_weather.loading = true;
  }
  BuildModel();
  Redraw();
  FetchJob* job = new FetchJob();
  job->num = g_cities[g_cityIndex].num;
  job->seq = seq;
  HANDLE th = CreateThread(nullptr, 0, FetchThreadProc, job, 0, nullptr);
  if (th) CloseHandle(th);
  else {
    delete job;
    g_weather.loading = false;
    g_weather.error = L"无法创建网络线程";
    BuildModel();
    Redraw();
  }
}

// ----------------------------------------------------------- picker actions --
static void EnsureSelVisible() {
  int n = (int)g_pickResults.size();
  int maxScroll = std::max(0, n - kRows);
  if (g_pickSel < g_pickScroll) g_pickScroll = g_pickSel;
  if (g_pickSel >= g_pickScroll + kRows) g_pickScroll = g_pickSel - kRows + 1;
  g_pickScroll = std::max(0, std::min(g_pickScroll, maxScroll));
}
static void RecomputeSearch() {
  RunSearch(g_query, g_pickResults);
  if (g_pickResults.empty()) { g_pickSel = 0; g_pickScroll = 0; return; }
  g_pickSel = std::max(0, std::min(g_pickSel, (int)g_pickResults.size() - 1));
  EnsureSelVisible();
}
static void UpdateImePos() {
  if (!g_hwnd || !g_pickerOpen) return;
  HIMC himc = ImmGetContext(g_hwnd);
  if (!himc) return;
  COMPOSITIONFORM cf{};
  cf.dwStyle = CFS_POINT;
  float tw = TextWidth(g_query, g_fSearch.p);
  cf.ptCurrentPos.x = (LONG)lroundf((PAD + 73.0f + tw) * g_scale);
  cf.ptCurrentPos.y = (LONG)lroundf((PAD + 97.0f) * g_scale);
  ImmSetCompositionWindow(himc, &cf);
  ImmReleaseContext(g_hwnd, himc);
}
static void OnQueryChanged() {
  g_pickSel = 0;
  g_pickScroll = 0;
  RecomputeSearch();
  g_caretOn = true;
  if (g_hwnd) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
  UpdateImePos();
  Redraw();
}
static void OpenPicker() {
  CommitRefreshEdit();
  g_settingsOpen = false;
  g_pickerOpen = true;
  g_query.clear();
  g_pickSel = 0;
  g_pickScroll = 0;
  g_hoverRow = -1;
  g_hoverHero = false;
  g_caretOn = true;
  RecomputeSearch();
  if (g_hwnd) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
  UpdateImePos();
  Redraw();
}
static void ClosePicker(bool redraw) {
  g_pickerOpen = false;
  g_hoverRow = -1;
  g_hoverHero = false;
  if (g_hwnd) KillTimer(g_hwnd, kTimerCaret);
  if (redraw) Redraw();
}
static void ConfirmCity(int cityIdx) {
  if (cityIdx < 0 || cityIdx >= (int)g_cities.size()) return;
  ClosePicker(false);
  g_cityIndex = cityIdx;
  SaveCityPref(g_cities[cityIdx].num);
  StartFetch(false);
}

static void OpenSettings() {
  if (!g_hwnd) return;
  CommitRefreshEdit();
  g_autoStart = IsAutoStartEnabled();
  if (g_pickerOpen) ClosePicker(false);
  g_settingsOpen = true;
  g_hoverRow = -1;
  g_hoverHero = false;
  Redraw();
}
static void CloseSettings(bool redraw) {
  CommitRefreshEdit();
  g_settingsOpen = false;
  if (redraw) Redraw();
}

// ----------------------------------------------------------------- window ---
static bool HitClose(float x, float y) {
  float cx = CARD_W - 39.0f, cy = 37.0f;
  float dx = x - cx, dy = y - cy;
  return dx * dx + dy * dy <= 18.0f * 18.0f;
}
static bool HitHero(float x, float y) {
  return x >= 240.0f && x <= 380.0f && y >= 50.0f && y <= 196.0f;
}
static bool LocHit(float x, float y) {
  if (y < 12.0f || y > 54.0f) return false;
  float right = 42.0f + TextWidth(g_model.place, g_fCity.p) + 26.0f;
  return x >= 12.0f && x <= std::min(right, 320.0f);
}
static bool InRect(float x, float y, float rx, float ry, float rw, float rh) {
  return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh;
}
static bool GearHit(float x, float y) {
  float gx = GearCenterX(TextWidth(g_model.place, g_fCity.p));
  float dx = x - gx, dy = y - 33.0f;
  return dx * dx + dy * dy <= 17.0f * 17.0f;
}
static int PickRowAt(float x, float y) {
  if (x < 36.0f || x > 364.0f) return -1;
  if (y < kRowTop || y >= kRowTop + kRows * kRowH) return -1;
  int r = int((y - kRowTop) / kRowH);
  int idx = g_pickScroll + r;
  if (idx < 0 || idx >= (int)g_pickResults.size()) return -1;
  return idx;
}
static void ClientToCard(HWND hwnd, LPARAM lParam, float& x, float& y) {
  POINT p = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
  x = p.x / g_scale - PAD;
  y = p.y / g_scale - PAD;
}

static void Present() {
  HDC screen = GetDC(nullptr);
  SIZE sz = { (LONG)g_s.pxW, (LONG)g_s.pxH };
  POINT src = { 0, 0 };
  BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
  UpdateLayeredWindow(g_hwnd, screen, nullptr, &sz, g_s.memDC, &src, 0, &bf, ULW_ALPHA);
  ReleaseDC(nullptr, screen);
}
static void Redraw() {
  if (!g_hwnd) return;
  if (!IsWindowVisible(g_hwnd)) return;
  if (RenderCard()) Present();
}

// -------------------------------------------------------------------- tray ---
static HICON g_appIconSmall = nullptr;
static NOTIFYICONDATAW g_nid{};
static HICON g_trayOwned = nullptr;   // tray icon we created (temperature text or weather glyph), destroyed on replace / exit
static bool g_trayAdded = false;
static UINT g_msgTaskbarCreated = 0;

enum { IDM_TRAY_OPEN = 1, IDM_TRAY_REFRESH = 2, IDM_TRAY_CITY = 3, IDM_TRAY_EXIT = 4, IDM_TRAY_SETTINGS = 5 };
enum { IDM_EFFECT_OFF = 10, IDM_EFFECT_RAIN = 11, IDM_EFFECT_SNOW = 12, IDM_EFFECT_AUTO = 13 };

// Renders the tray icon: the temperature text (digits + ℃), white with a dark halo,
// transparent background, at SM_CXSMICON pixels, via Direct2D into a 32-bit DIB.
static HICON BuildTempIcon(const std::wstring& label) {
  UINT S = (UINT)GetSystemMetrics(SM_CXSMICON);
  if (S < 16) S = 16;
  if (S > 64) S = 64;

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = (LONG)S;
  bi.bmiHeader.biHeight = -(LONG)S;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!color) return nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) { DeleteObject(color); return nullptr; }
  HGDIOBJ old = SelectObject(dc, color);

  bool ok = false;
  {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    Com<ID2D1DCRenderTarget> rt;
    RECT rc = { 0, 0, (LONG)S, (LONG)S };
    if (SUCCEEDED(g_d2d->CreateDCRenderTarget(&props, rt.put())) && SUCCEEDED(rt->BindDC(dc, &rc))) {
      rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
      rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
      rt->BeginDraw();
      rt->SetTransform(D2D1::Matrix3x2F::Identity());
      rt->Clear(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.0f });

      Com<IDWriteTextFormat> fmt;
      auto makeFmt = [&](float px) {
        if (FAILED(g_dwr->CreateTextFormat(L"Microsoft YaHei UI", nullptr, DWRITE_FONT_WEIGHT_BOLD,
                                           DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, px, L"zh-CN", fmt.put())))
          return;
        fmt->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
      };
      float fs = float(S) * 0.52f;
      makeFmt(fs);
      if (fmt) {
        Com<IDWriteTextLayout> tl;
        if (SUCCEEDED(g_dwr->CreateTextLayout(label.c_str(), (UINT32)label.size(), fmt.p, 400.0f, 200.0f, tl.put()))) {
          DWRITE_TEXT_METRICS tm{};
          tl->GetMetrics(&tm);
          if (tm.widthIncludingTrailingWhitespace > float(S) - 2.0f) {
            fs *= (float(S) - 2.0f) / tm.widthIncludingTrailingWhitespace;
            makeFmt(fs);
          }
        }
      }
      if (fmt) {
        Com<ID2D1SolidColorBrush> halo, ink;
        rt->CreateSolidColorBrush(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.60f }, halo.put());
        rt->CreateSolidColorBrush(D2D1_COLOR_F{ 1.0f, 1.0f, 1.0f, 1.0f }, ink.put());
        float o = std::max(0.7f, float(S) * 0.03f);
        const float dirs[8][2] = {
          { 1.0f, 0.0f }, { -1.0f, 0.0f }, { 0.0f, 1.0f }, { 0.0f, -1.0f },
          { 0.7071f, 0.7071f }, { -0.7071f, 0.7071f }, { 0.7071f, -0.7071f }, { -0.7071f, -0.7071f },
        };
        for (const auto& d : dirs) {
          D2D1_RECT_F rr = D2D1::RectF(d[0] * o, d[1] * o - 0.5f, float(S) + d[0] * o, float(S) + d[1] * o - 0.5f);
          rt->DrawText(label.c_str(), (UINT32)label.size(), fmt.p, rr, halo.p,
                       D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
        }
        rt->DrawText(label.c_str(), (UINT32)label.size(), fmt.p,
                     D2D1::RectF(0.0f, -0.5f, float(S), float(S) - 0.5f), ink.p,
                     D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
        ok = SUCCEEDED(rt->EndDraw());
      } else {
        rt->EndDraw();
      }
    }
  }
  SelectObject(dc, old);
  DeleteDC(dc);

  HICON icon = nullptr;
  if (ok) {
    size_t maskStride = ((S + 15) / 16) * 2;
    std::vector<unsigned char> zeros(maskStride * S, 0);
    HBITMAP mask = CreateBitmap((int)S, (int)S, 1, 1, zeros.data());
    if (mask) {
      ICONINFO ii{};
      ii.fIcon = TRUE;
      ii.hbmColor = color;
      ii.hbmMask = mask;
      icon = CreateIconIndirect(&ii);
      DeleteObject(mask);
    }
  }
  DeleteObject(color);
  return icon;
}

// Renders one weather-condition glyph (sun / cloud / rain / snow) as a tray icon, coloured with
// that condition's own palette plus a dark outline so it stays readable on light and dark taskbars.
static HICON BuildWeatherIcon(int kind) {
  if (kind < 0 || kind >= ICON_COUNT || !g_iconGeo[kind]) return nullptr;
  UINT S = (UINT)GetSystemMetrics(SM_CXSMICON);
  if (S < 16) S = 16;
  if (S > 64) S = 64;

  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
  bi.bmiHeader.biWidth = (LONG)S;
  bi.bmiHeader.biHeight = -(LONG)S;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  void* bits = nullptr;
  HBITMAP color = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
  if (!color) return nullptr;
  HDC dc = CreateCompatibleDC(nullptr);
  if (!dc) { DeleteObject(color); return nullptr; }
  HGDIOBJ old = SelectObject(dc, color);

  bool ok = false;
  {
    D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
        D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96.0f, 96.0f);
    Com<ID2D1DCRenderTarget> rt;
    RECT rc = { 0, 0, (LONG)S, (LONG)S };
    if (SUCCEEDED(g_d2d->CreateDCRenderTarget(&props, rt.put())) && SUCCEEDED(rt->BindDC(dc, &rc))) {
      rt->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
      rt->BeginDraw();
      rt->SetTransform(D2D1::Matrix3x2F::Identity());
      rt->Clear(D2D1_COLOR_F{ 0.0f, 0.0f, 0.0f, 0.0f });

      float sz = float(S) * 0.86f;
      float off = (float(S) - sz) * 0.5f;
      D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Scale(sz / 640.0f, sz / 640.0f) * D2D1::Matrix3x2F::Translation(off, off);
      Com<ID2D1TransformedGeometry> tg;
      if (SUCCEEDED(g_d2d->CreateTransformedGeometry(g_iconGeo[kind].p, m, tg.put()))) {
        const Palette& p = kPalettes[kind];
        // dark outline first: half of the stroke stays visible outside the filled shape
        Com<ID2D1SolidColorBrush> halo;
        rt->CreateSolidColorBrush(D2D1_COLOR_F{ 0.05f, 0.08f, 0.12f, 0.70f }, halo.put());
        rt->DrawGeometry(tg.p, halo.p, std::max(1.0f, float(S) * 0.07f), g_roundStroke.p);
        // gradient fill in this weather kind's own colours
        D2D1_GRADIENT_STOP stops[2] = { { 0.0f, p.accent }, { 1.0f, p.accent2 } };
        Com<ID2D1GradientStopCollection> coll;
        rt->CreateGradientStopCollection(stops, 2, coll.put());
        Com<ID2D1LinearGradientBrush> fill;
        rt->CreateLinearGradientBrush(
            D2D1::LinearGradientBrushProperties(D2D1::Point2F(off + sz * 0.18f, off + sz * 0.04f),
                                                D2D1::Point2F(off + sz * 0.82f, off + sz * 1.00f)),
            coll.p, fill.put());
        rt->FillGeometry(tg.p, fill.p);
      }
      ok = SUCCEEDED(rt->EndDraw());
    }
  }
  SelectObject(dc, old);
  DeleteDC(dc);

  HICON icon = nullptr;
  if (ok) {
    size_t maskStride = ((S + 15) / 16) * 2;
    std::vector<unsigned char> zeros(maskStride * S, 0);
    HBITMAP mask = CreateBitmap((int)S, (int)S, 1, 1, zeros.data());
    if (mask) {
      ICONINFO ii{};
      ii.fIcon = TRUE;
      ii.hbmColor = color;
      ii.hbmMask = mask;
      icon = CreateIconIndirect(&ii);
      DeleteObject(mask);
    }
  }
  DeleteObject(color);
  return icon;
}

static std::wstring TrayTipText() {
  if (g_model.valid) {
    return L"小米天气 · " + g_model.place + L" " + std::to_wstring(g_weather.temp) + L"℃ " + g_model.condition;
  }
  if (g_weather.loading) return L"小米天气 · 正在获取 " + g_model.place + L" 天气…";
  return L"小米天气 · " + g_model.place + L" 获取失败";
}

static void FillTrayTip(NOTIFYICONDATAW& nid) {
  std::wstring tip = TrayTipText();
  wcsncpy(nid.szTip, tip.c_str(), 127);
  nid.szTip[127] = 0;
}

static HICON TrayAppIcon() {
  return g_appIconSmall ? g_appIconSmall : LoadIconW(nullptr, IDI_APPLICATION);
}

static void RefreshTray() {
  if (!g_trayAdded) return;
  HICON old = nullptr;
  HICON fresh = nullptr;
  if (g_trayMode == TRAY_ICON_TEMP) {
    std::wstring label = g_model.valid ? (std::to_wstring(g_weather.temp) + L"℃") : std::wstring(L"--℃");
    fresh = BuildTempIcon(label);
  } else if (g_trayMode == TRAY_ICON_WEATHER && g_model.valid) {
    fresh = BuildWeatherIcon(IconForCode(g_weather.code));
  }
  if (fresh) {
    old = g_trayOwned;
    g_trayOwned = fresh;
    g_nid.hIcon = fresh;
  } else if (g_trayMode != TRAY_ICON_TEMP) {
    // app icon mode, or weather mode before the first data arrives (or if drawing failed)
    old = g_trayOwned;
    g_trayOwned = nullptr;
    g_nid.hIcon = TrayAppIcon();
  }
  FillTrayTip(g_nid);
  g_nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
  g_nid.uCallbackMessage = WM_APP_TRAY;
  Shell_NotifyIconW(NIM_MODIFY, &g_nid);
  if (old) DestroyIcon(old);
}

static void AddTrayIcon() {
  if (g_trayAdded || !g_hwnd) return;
  g_nid = {};
  g_nid.cbSize = sizeof(g_nid);
  g_nid.hWnd = g_hwnd;
  g_nid.uID = 1;
  g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
  g_nid.uCallbackMessage = WM_APP_TRAY;
  HICON icon = nullptr;
  if (g_trayMode == TRAY_ICON_TEMP) {
    std::wstring label = g_model.valid ? (std::to_wstring(g_weather.temp) + L"℃") : std::wstring(L"--℃");
    icon = BuildTempIcon(label);
  } else if (g_trayMode == TRAY_ICON_WEATHER && g_model.valid) {
    icon = BuildWeatherIcon(IconForCode(g_weather.code));
  }
  if (icon) {
    g_trayOwned = icon;
    g_nid.hIcon = icon;
  } else {
    g_trayOwned = nullptr;
    g_nid.hIcon = TrayAppIcon();
  }
  FillTrayTip(g_nid);
  if (!Shell_NotifyIconW(NIM_ADD, &g_nid)) {
    if (g_trayOwned) { DestroyIcon(g_trayOwned); g_trayOwned = nullptr; }
    g_nid.hIcon = nullptr;
    return;
  }
  g_trayAdded = true;
}

static void RemoveTrayIcon() {
  if (g_trayAdded) {
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
  }
  if (g_trayOwned) {
    DestroyIcon(g_trayOwned);
    g_trayOwned = nullptr;
  }
  g_nid.hIcon = nullptr;
}

static void ShowCardFromTray() {
  if (!g_hwnd) return;
  if (IsIconic(g_hwnd)) ShowWindow(g_hwnd, SW_RESTORE);
  else if (!IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_SHOW);
  SetWindowPos(g_hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
  SetForegroundWindow(g_hwnd);
  Redraw();
}

static void HideCard() {
  if (!g_hwnd) return;
  CommitRefreshEdit();
  if (g_pickerOpen) ClosePicker(false);
  ShowWindow(g_hwnd, SW_HIDE);
}

static void ShowTrayMenu() {
  if (!g_hwnd) return;
  HMENU menu = CreatePopupMenu();
  if (!menu) return;
  AppendMenuW(menu, MF_STRING, IDM_TRAY_OPEN, L"打开天气卡片");
  AppendMenuW(menu, MF_STRING, IDM_TRAY_REFRESH, L"刷新天气");
  AppendMenuW(menu, MF_STRING, IDM_TRAY_CITY, L"切换城市…");
  AppendMenuW(menu, MF_STRING, IDM_TRAY_SETTINGS, L"设置");
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  HMENU fx = CreatePopupMenu();
  if (fx) {
    AppendMenuW(fx, MF_STRING, IDM_EFFECT_OFF, L"不显示");
    AppendMenuW(fx, MF_STRING, IDM_EFFECT_RAIN, L"雨");
    AppendMenuW(fx, MF_STRING, IDM_EFFECT_SNOW, L"雪");
    AppendMenuW(fx, MF_STRING, IDM_EFFECT_AUTO, L"跟随天气");
    CheckMenuRadioItem(fx, IDM_EFFECT_OFF, IDM_EFFECT_AUTO, (UINT)(IDM_EFFECT_OFF + g_effectMode), MF_BYCOMMAND);
    AppendMenuW(menu, MF_POPUP, (UINT_PTR)fx, L"桌面雨雪");
  }
  AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
  AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, L"退出");
  SetMenuDefaultItem(menu, IDM_TRAY_OPEN, FALSE);
  POINT pt{};
  GetCursorPos(&pt);
  SetForegroundWindow(g_hwnd);
  UINT cmd = (UINT)TrackPopupMenuEx(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, g_hwnd, nullptr);
  PostMessageW(g_hwnd, WM_NULL, 0, 0);
  DestroyMenu(menu);
  if (cmd == IDM_TRAY_OPEN) {
    ShowCardFromTray();
  } else if (cmd == IDM_TRAY_REFRESH) {
    if (!g_weather.loading) StartFetch(true);
  } else if (cmd == IDM_TRAY_CITY) {
    ShowCardFromTray();
    OpenPicker();
  } else if (cmd == IDM_TRAY_SETTINGS) {
    ShowCardFromTray();
    OpenSettings();
  } else if (cmd >= IDM_EFFECT_OFF && cmd <= IDM_EFFECT_AUTO) {
    SetEffectMode((int)cmd - IDM_EFFECT_OFF);
  } else if (cmd == IDM_TRAY_EXIT) {
    DestroyWindow(g_hwnd);
  }
}

// ------------------------------------------------------- rain/snow overlay ---
// Desktop precipitation layer adapted from snow.cpp: a click-through layered window
// parented to the hidden WorkerW between wallpaper and desktop icons. It runs only
// while the current weather calls for rain or snow; otherwise the timer, particles
// and the full-screen DIB are released.
enum OvMode { OV_NONE = 0, OV_SNOW = 1, OV_RAIN = 2 };

struct OvFlake { float x = 0, y = 0, r = 2, speedY = 30, drift = 10, phase = 0, spin = 1; };
struct OvDrop { float x = 0, y = 0, len = 20, speedY = 700, vx = -60, halfWidth = 0.7f, alpha = 120; };
struct OvSplash { float x = 0, y = 0, age = 0, life = 0.25f, radius = 6, alpha = 160; };

static const wchar_t* kOvClass = L"VisibleWeatherOverlay";
static const wchar_t* kOvTitle = L"Visible Weather Overlay";
static const wchar_t* kOvCtlClass = L"VisibleWeatherOverlayCtl";
static constexpr UINT_PTR kOvTimerId = 1;
static constexpr UINT WM_APP_OV_SYNC = WM_APP + 3;
static constexpr UINT WM_APP_OV_QUIT = WM_APP + 4;

static HWND g_ovHwnd = nullptr;
static HWND g_ovParent = nullptr;
static HDC g_ovMemDC = nullptr;
static HBITMAP g_ovBitmap = nullptr;
static void* g_ovBits = nullptr;
static int g_ovW = 0, g_ovH = 0;
static std::vector<OvFlake> g_ovFlakes;
static std::vector<OvDrop> g_ovRain;
static std::vector<OvSplash> g_ovSplashes;
static OvMode g_ovMode = OV_NONE;
static float g_ovLastX = 0, g_ovLastY = 0;
static bool g_ovRunning = false;
static DWORD g_ovTick = 0, g_ovLastWatchdog = 0, g_ovLastRescan = 0;
static int g_ovGroundY = 0;
static bool g_ovSeeded = false;

// Cross-thread control: the card UI thread only publishes the wanted mode and posts
// WM_APP_OV_SYNC; all overlay windows, timers and rendering live on a dedicated thread,
// so card clicks / redraws / drag loops can never stall the precipitation animation.
static HANDLE g_ovThread = nullptr;
static HANDLE g_ovReady = nullptr;
static HWND g_ovCtlHwnd = nullptr;   // message-only command window on the overlay thread
static volatile LONG g_ovWant = OV_NONE;
static bool g_ovQuitting = false;

static void OvSeedRandom() {
  if (g_ovSeeded) return;
  g_ovSeeded = true;
  LARGE_INTEGER qpc{};
  QueryPerformanceCounter(&qpc);
  uint64_t s = static_cast<uint64_t>(qpc.QuadPart);
  s ^= static_cast<uint64_t>(GetTickCount64()) << 21;
  s ^= static_cast<uint64_t>(GetCurrentProcessId()) << 42;
  s ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr))) << 7;
  s ^= s >> 33; s *= 0xff51afd7ed558ccdULL; s ^= s >> 33;
  srand(static_cast<unsigned int>(s ^ (s >> 32)));
}

// Same lookup as snow.cpp: find the WorkerW immediately below the one hosting the
// desktop icons; ask Explorer once (0x052C) to materialise it if needed.
static HWND OvFindTargetWorkerW() {
  struct EnumCtx { HWND progman = nullptr; HWND iconWorker = nullptr; HWND target = nullptr; } ctx;
  auto scan = [](HWND hwnd, LPARAM lp) -> BOOL {
    auto* c = reinterpret_cast<EnumCtx*>(lp);
    wchar_t cls[64];
    if (!GetClassNameW(hwnd, cls, 64)) return TRUE;
    if (wcscmp(cls, L"Progman") == 0) {
      if (!c->progman) c->progman = hwnd;
      return TRUE;
    }
    if (wcscmp(cls, L"WorkerW") != 0) return TRUE;
    HWND defView = FindWindowExW(hwnd, nullptr, L"SHELLDLL_DefView", nullptr);
    if (!defView) return TRUE;
    HWND listView = FindWindowExW(defView, nullptr, L"SysListView32", nullptr);
    if (!listView) return TRUE;
    c->iconWorker = hwnd;
    HWND next = FindWindowExW(nullptr, hwnd, L"WorkerW", nullptr);
    if (!next) next = GetNextWindow(hwnd, GW_HWNDNEXT);
    c->target = next;
    return FALSE;
  };
  EnumWindows(scan, reinterpret_cast<LPARAM>(&ctx));
  static bool asked = false;
  if (ctx.progman && !asked) {
    SendMessageTimeoutW(ctx.progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, nullptr);
    asked = true;
    ctx = EnumCtx{};
    EnumWindows(scan, reinterpret_cast<LPARAM>(&ctx));
  }
  if (ctx.target) return ctx.target;
  if (ctx.progman) return ctx.progman;
  return nullptr;
}

static float OvRand01() { return static_cast<float>(rand()) / RAND_MAX; }

static void OvCreateFlakes() {
  g_ovFlakes.clear();
  int count = std::max(60, g_ovW * g_ovH / 18000);
  if (count > 500) count = 500;
  g_ovFlakes.reserve(count);
  for (int i = 0; i < count; ++i) {
    OvFlake f;
    f.r = 1.5f + OvRand01() * 2.8f;
    f.speedY = 18 + OvRand01() * 55;
    f.drift = 4 + OvRand01() * 22;
    f.phase = OvRand01() * 6.2831853f;
    f.spin = (OvRand01() - 0.5f) * 0.8f;
    f.x = OvRand01() * g_ovW;
    f.y = OvRand01() * g_ovH;
    g_ovFlakes.push_back(f);
  }
}

static void OvCreateRain() {
  g_ovRain.clear();
  int count = std::max(80, g_ovW * g_ovH / 9000);
  if (count > 600) count = 600;
  g_ovRain.reserve(count);
  for (int i = 0; i < count; ++i) {
    OvDrop d;
    d.speedY = 480.0f + OvRand01() * 420.0f;
    d.len = d.speedY * (0.022f + OvRand01() * 0.022f);
    d.vx = -(40.0f + OvRand01() * 120.0f);
    d.halfWidth = 0.5f + OvRand01() * 0.5f;
    d.alpha = 112.0f + OvRand01() * 20.0f;
    d.x = OvRand01() * (g_ovW + 160.0f) - 80.0f;
    d.y = OvRand01() * g_ovH;
    g_ovRain.push_back(d);
  }
}

static void OvCreateParticles() {
  g_ovSplashes.clear();
  if (g_ovMode == OV_RAIN) {
    g_ovFlakes.clear();
    OvCreateRain();
  } else if (g_ovMode == OV_SNOW) {
    g_ovRain.clear();
    OvCreateFlakes();
  }
}

static void OvReleaseBackbuffer() {
  if (g_ovMemDC) { DeleteDC(g_ovMemDC); g_ovMemDC = nullptr; }
  if (g_ovBitmap) { DeleteObject(g_ovBitmap); g_ovBitmap = nullptr; }
  g_ovBits = nullptr;
}

static void OvResizeBackbuffer(int w, int h) {
  OvReleaseBackbuffer();
  g_ovW = w; g_ovH = h;
  g_ovGroundY = h;
  HDC screen = GetDC(nullptr);
  g_ovMemDC = CreateCompatibleDC(screen);
  BITMAPINFO bi{};
  bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
  bi.bmiHeader.biWidth = w;
  bi.bmiHeader.biHeight = -h;
  bi.bmiHeader.biPlanes = 1;
  bi.bmiHeader.biBitCount = 32;
  bi.bmiHeader.biCompression = BI_RGB;
  g_ovBitmap = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &g_ovBits, nullptr, 0);
  ReleaseDC(nullptr, screen);
  if (g_ovMemDC && g_ovBitmap) SelectObject(g_ovMemDC, g_ovBitmap);
  else OvReleaseBackbuffer();
}

static void OvUpdateFlakes(float dt) {
  POINT p{};
  if (GetCursorPos(&p)) {
    float dx = static_cast<float>(p.x - g_ovLastX);
    float dy = static_cast<float>(p.y - g_ovLastY);
    g_ovLastX = static_cast<float>(p.x);
    g_ovLastY = static_cast<float>(p.y);
    float gust = std::min(60.0f, std::hypot(dx, dy) * 0.8f);
    if (gust > 0) {
      for (auto& f : g_ovFlakes) {
        f.x += gust * 0.12f;
        f.y += gust * 0.04f;
      }
    }
  }
  for (auto& f : g_ovFlakes) {
    f.phase += dt * 1.5f;
    f.x += std::sin(f.phase) * f.drift * dt;
    f.y += f.speedY * dt;
    if (f.y - f.r > g_ovH) {
      f.y = -f.r - 1;
      f.x = OvRand01() * g_ovW;
    }
    if (f.x < -20) f.x += g_ovW + 40;
    if (f.x > g_ovW + 20) f.x -= g_ovW + 40;
  }
}

static void OvUpdateRain(float dt) {
  int ground = g_ovGroundY > 0 ? g_ovGroundY : g_ovH;
  for (auto& d : g_ovRain) {
    d.x += d.vx * dt;
    d.y += d.speedY * dt;
    if (d.y >= ground) {
      if (d.x > -10.0f && d.x < g_ovW + 10.0f && g_ovSplashes.size() < 240) {
        OvSplash s;
        s.x = d.x;
        s.y = static_cast<float>(ground) - 1.0f;
        s.life = 0.22f + OvRand01() * 0.18f;
        s.radius = 3.0f + OvRand01() * 6.0f;
        s.alpha = 120.0f + OvRand01() * 90.0f;
        g_ovSplashes.push_back(s);
      }
      d.y = -d.len;
      d.x = OvRand01() * (g_ovW + 160.0f) - 80.0f;
      d.speedY = 480.0f + OvRand01() * 420.0f;
      d.len = d.speedY * (0.022f + OvRand01() * 0.022f);
      d.vx = -(40.0f + OvRand01() * 120.0f);
    }
    if (d.x < -80.0f) d.x += g_ovW + 160.0f;
    if (d.x > g_ovW + 80.0f) d.x -= g_ovW + 160.0f;
  }
  for (auto& s : g_ovSplashes) s.age += dt;
  g_ovSplashes.erase(std::remove_if(g_ovSplashes.begin(), g_ovSplashes.end(),
      [](const OvSplash& s) { return s.age >= s.life; }), g_ovSplashes.end());
}

static inline void OvPutPixel(unsigned char* p, int x, int y, unsigned char alpha) {
  if (alpha == 0 || x < 0 || y < 0 || x >= g_ovW || y >= g_ovH) return;
  unsigned char* q = p + (y * g_ovW + x) * 4;
  unsigned char v = static_cast<unsigned char>(std::max(q[3], alpha));
  q[0] = v; q[1] = v; q[2] = v; q[3] = v;   // premultiplied white
}

static void OvRasterizeFlake(unsigned char* p, int px, int py, int radius, float angle) {
  auto put = [&](int x, int y) {
    if (x < 0 || y < 0 || x >= g_ovW || y >= g_ovH) return;
    unsigned char* q = p + (y * g_ovW + x) * 4;
    q[0] = q[1] = q[2] = q[3] = 255;
  };
  if (radius <= 0) return;
  for (int arm = 0; arm < 6; ++arm) {
    float th = angle + arm * 3.14159265f / 3.0f;
    float cx = std::cos(th), sy = std::sin(th);
    for (int r = 0; r <= radius; ++r) {
      int x = px + static_cast<int>(std::lround(cx * r));
      int y = py + static_cast<int>(std::lround(sy * r));
      put(x, y);
      if (r > 0 && r < radius) {
        float br = r * 0.40f;
        int bx = px + static_cast<int>(std::lround(cx * r - sy * br));
        int by = py + static_cast<int>(std::lround(sy * r + cx * br));
        put(bx, by);
        bx = px + static_cast<int>(std::lround(cx * r + sy * br));
        by = py + static_cast<int>(std::lround(sy * r - cx * br));
        put(bx, by);
      }
    }
  }
  for (int dy = -1; dy <= 1; ++dy)
    for (int dx = -1; dx <= 1; ++dx)
      put(px + dx, py + dy);
}

static void OvRasterizeRaindrop(unsigned char* p, const OvDrop& d) {
  float slope = d.speedY > 0 ? d.vx / d.speedY : 0.0f;
  float tailX = d.x - slope * d.len, tailY = d.y - d.len;
  int yStart = static_cast<int>(std::floor(tailY));
  int yEnd = static_cast<int>(std::ceil(d.y));
  if (yEnd < 0 || yStart >= g_ovH) return;
  int ya = std::max(0, yStart), yb = std::min(g_ovH - 1, yEnd);
  float span = std::max(1.0f, d.y - tailY);
  for (int y = ya; y <= yb; ++y) {
    float t = std::min(1.0f, std::max(0.0f, (y - tailY) / span));
    float xf = tailX + (d.x - tailX) * t;
    float a = d.alpha * (0.60f + 0.40f * t);
    int xa = static_cast<int>(std::floor(xf - d.halfWidth - 0.5f));
    int xb = static_cast<int>(std::ceil(xf + d.halfWidth + 0.5f));
    for (int x = xa; x <= xb; ++x) {
      float cov = d.halfWidth + 0.5f - std::fabs(x - xf);
      if (cov <= 0.0f) continue;
      cov = std::min(1.0f, cov);
      OvPutPixel(p, x, y, static_cast<unsigned char>(a * cov));
    }
  }
}

static void OvRasterizeSplash(unsigned char* p, const OvSplash& s) {
  float t = s.age / s.life;
  if (t >= 1.0f) return;
  float rx = 1.0f + s.radius * t;
  float ry = rx * 0.35f;
  float fade = (1.0f - t) * (1.0f - t);
  unsigned char a = static_cast<unsigned char>(s.alpha * fade);
  int cx = static_cast<int>(std::lround(s.x));
  int cy = static_cast<int>(std::lround(s.y));
  for (int dx = -static_cast<int>(rx); dx <= static_cast<int>(rx); ++dx) {
    float u = dx / rx;
    float yy = std::sqrt(std::max(0.0f, 1.0f - u * u)) * ry;
    OvPutPixel(p, cx + dx, cy - static_cast<int>(std::lround(yy)), a);
  }
}

static void OvRender() {
  if (!g_ovHwnd || !g_ovMemDC || !g_ovBits) return;
  auto* p = static_cast<unsigned char*>(g_ovBits);
  memset(p, 0, static_cast<size_t>(g_ovW) * static_cast<size_t>(g_ovH) * 4);
  if (g_ovMode == OV_RAIN) {
    for (const auto& s : g_ovSplashes) OvRasterizeSplash(p, s);
    for (const auto& d : g_ovRain) OvRasterizeRaindrop(p, d);
  } else if (g_ovMode == OV_SNOW) {
    for (const auto& f : g_ovFlakes) {
      int px = static_cast<int>(std::lround(f.x));
      int py = static_cast<int>(std::lround(f.y));
      OvRasterizeFlake(p, px, py, static_cast<int>(f.r + 0.5f), f.phase * f.spin);
    }
  }
  SIZE sz{ static_cast<LONG>(g_ovW), static_cast<LONG>(g_ovH) };
  POINT src{ 0, 0 };
  BLENDFUNCTION blend{};
  blend.BlendOp = AC_SRC_OVER;
  blend.BlendFlags = 0;
  blend.SourceConstantAlpha = 255;
  blend.AlphaFormat = AC_SRC_ALPHA;
  UpdateLayeredWindow(g_ovHwnd, nullptr, nullptr, &sz, g_ovMemDC, &src, 0, &blend, ULW_ALPHA);
}

static void OvFitToParent(int& x, int& y, int& w, int& h) {
  RECT rc{};
  if (g_ovParent && GetClientRect(g_ovParent, &rc) && rc.right > 0 && rc.bottom > 0) {
    x = 0; y = 0;
    w = rc.right; h = rc.bottom;
  } else {
    x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    w = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
  }
  if (w <= 0 || h <= 0) { w = 1920; h = 1080; }
}

// Rain lands on the taskbar's top edge when the taskbar is docked at the bottom.
static void OvUpdateGroundLevel() {
  g_ovGroundY = g_ovH;
  if (!g_ovHwnd) return;
  APPBARDATA abd{};
  abd.cbSize = sizeof(abd);
  if (!SHAppBarMessage(ABM_GETTASKBARPOS, &abd)) return;
  const RECT& rc = abd.rc;
  if (rc.right <= rc.left || rc.bottom <= rc.top) return;
  POINT origin{ 0, 0 };
  if (!ClientToScreen(g_ovHwnd, &origin)) return;
  int left = rc.left - origin.x;
  int right = rc.right - origin.x;
  int top = rc.top - origin.y;
  int bottom = rc.bottom - origin.y;
  bool horizontal = (rc.right - rc.left) >= (rc.bottom - rc.top);
  bool overlaps = right > 0 && left < g_ovW;
  bool atBottom = top > 0 && top < g_ovH && bottom >= g_ovH - 2;
  if (horizontal && overlaps && atBottom) g_ovGroundY = top;
}

static void OvApplyParentAndSize(HWND parent) {
  if (!g_ovHwnd) return;
  g_ovParent = parent;
  SetParent(g_ovHwnd, parent);
  int x, y, w, h;
  OvFitToParent(x, y, w, h);
  OvResizeBackbuffer(w, h);
  OvCreateParticles();
  SetWindowPos(g_ovHwnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  OvUpdateGroundLevel();
}

// Keep the overlay alive across Win+D (the host WorkerW gets minimised), Explorer
// restarts and host changes, exactly like the watchdog in snow.cpp.
static void OvEnsureVisible() {
  DWORD now = GetTickCount();
  if (now - g_ovLastWatchdog < 250) return;
  g_ovLastWatchdog = now;
  if (!g_ovRunning || !g_ovHwnd) return;

  if (!g_ovParent || !IsWindow(g_ovParent)) {
    HWND target = OvFindTargetWorkerW();
    if (target) OvApplyParentAndSize(target);
    return;
  }

  if (now - g_ovLastRescan > 2000) {
    g_ovLastRescan = now;
    OvUpdateGroundLevel();
    HWND target = OvFindTargetWorkerW();
    if (target && target != g_ovParent) {
      OvApplyParentAndSize(target);
      return;
    }
    int fx, fy, fw, fh;
    OvFitToParent(fx, fy, fw, fh);
    if (fw != g_ovW || fh != g_ovH) {
      OvResizeBackbuffer(fw, fh);
      OvCreateParticles();
      SetWindowPos(g_ovHwnd, HWND_TOP, fx, fy, fw, fh, SWP_NOACTIVATE);
      OvUpdateGroundLevel();
      return;
    }
  }

  if (IsIconic(g_ovParent)) {
    ShowWindow(g_ovParent, SW_RESTORE);
  } else if (!IsWindowVisible(g_ovParent)) {
    ShowWindow(g_ovParent, SW_SHOWNOACTIVATE);
  }

  if (IsIconic(g_ovHwnd)) {
    ShowWindow(g_ovHwnd, SW_RESTORE);
  }

  if (!IsWindowVisible(g_ovHwnd)) {
    int x, y, w, h;
    OvFitToParent(x, y, w, h);
    SetWindowPos(g_ovHwnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
  }
}

static LRESULT CALLBACK OvWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  switch (msg) {
  case WM_TIMER:
    if (g_ovRunning && wparam == kOvTimerId) {
      DWORD now = GetTickCount();
      float dt = static_cast<float>(now - g_ovTick) / 1000.0f;
      g_ovTick = now;
      if (dt > 0.15f) dt = 0.15f;
      if (g_ovMode == OV_RAIN) OvUpdateRain(dt);
      else if (g_ovMode == OV_SNOW) OvUpdateFlakes(dt);
      OvRender();
      OvEnsureVisible();
    }
    return 0;
  case WM_DISPLAYCHANGE:
  case WM_SETTINGCHANGE: {
    if (!g_ovRunning) return 0;
    HWND newp = OvFindTargetWorkerW();
    if (newp && newp != g_ovParent) {
      OvApplyParentAndSize(newp);
    } else {
      int x, y, w, h;
      OvFitToParent(x, y, w, h);
      OvResizeBackbuffer(w, h);
      OvCreateParticles();
      SetWindowPos(g_ovHwnd, HWND_TOP, x, y, w, h, SWP_NOACTIVATE);
      OvUpdateGroundLevel();
    }
    return 0;
  }
  case WM_DESTROY:
    g_ovRunning = false;
    g_ovMode = OV_NONE;
    g_ovParent = nullptr;
    g_ovHwnd = nullptr;
    OvReleaseBackbuffer();
    g_ovFlakes.clear();
    g_ovRain.clear();
    g_ovSplashes.clear();
    g_ovW = g_ovH = 0;
    // If Explorer destroyed the host (restart) the window dies with it; the control
    // window re-syncs and recreates the overlay when the desired mode is not "none".
    if (!g_ovQuitting && g_ovCtlHwnd) PostMessageW(g_ovCtlHwnd, WM_APP_OV_SYNC, 0, 0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static bool OvEnsureWindow() {
  if (g_ovHwnd && IsWindow(g_ovHwnd)) return true;
  g_ovHwnd = nullptr;
  g_ovParent = nullptr;
  g_ovRunning = false;
  static bool clsRegistered = false;
  HINSTANCE hi = GetModuleHandleW(nullptr);
  if (!clsRegistered) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = OvWndProc;
    wc.hInstance = hi;
    wc.lpszClassName = kOvClass;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    if (!RegisterClassW(&wc)) return false;
    clsRegistered = true;
  }
  g_ovHwnd = CreateWindowExW(
      WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
      kOvClass, kOvTitle, WS_POPUP | WS_DISABLED, 0, 0, 1, 1, nullptr, nullptr, hi, nullptr);
  return g_ovHwnd != nullptr;
}

static void OvStart(OvMode mode) {
  if (mode == OV_NONE) return;
  if (!OvEnsureWindow()) return;
  g_ovMode = mode;
  OvSeedRandom();
  HWND target = OvFindTargetWorkerW();
  OvApplyParentAndSize(target);
  POINT cursor{};
  GetCursorPos(&cursor);
  g_ovLastX = static_cast<float>(cursor.x);
  g_ovLastY = static_cast<float>(cursor.y);
  DWORD now = GetTickCount();
  g_ovTick = now;
  g_ovLastWatchdog = now;
  g_ovLastRescan = now;
  if (!g_ovRunning) {
    SetTimer(g_ovHwnd, kOvTimerId, 33, nullptr);
    g_ovRunning = true;
  }
  OvRender();
}

static void OvStop() {
  if (g_ovHwnd && IsWindow(g_ovHwnd)) {
    if (g_ovRunning) KillTimer(g_ovHwnd, kOvTimerId);
    ShowWindow(g_ovHwnd, SW_HIDE);
  }
  g_ovRunning = false;
  g_ovMode = OV_NONE;
  OvReleaseBackbuffer();
  g_ovFlakes.clear();
  g_ovRain.clear();
  g_ovSplashes.clear();
  g_ovW = g_ovH = 0;
}

// ---- overlay thread ---------------------------------------------------------
// Runs on the overlay thread: bring the live overlay in line with g_ovWant.
static void OvApplyDesired() {
  OvMode want = static_cast<OvMode>(InterlockedCompareExchange(&g_ovWant, 0, 0));
  if (want == OV_NONE) {
    if (g_ovRunning || g_ovMode != OV_NONE) OvStop();
  } else if (g_ovRunning && g_ovHwnd && IsWindow(g_ovHwnd)) {
    if (g_ovMode != want) {
      g_ovMode = want;
      if (g_ovW > 0 && g_ovH > 0) OvCreateParticles();
    }
  } else {
    OvStart(want);
  }
}

// Message-only control window: receives commands from the UI thread and owns the
// lifetime of the overlay window (all on the overlay thread).
static LRESULT CALLBACK OvCtlProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
  switch (msg) {
  case WM_APP_OV_SYNC:
    OvApplyDesired();
    return 0;
  case WM_APP_OV_QUIT:
    g_ovQuitting = true;
    if (g_ovHwnd && IsWindow(g_ovHwnd)) DestroyWindow(g_ovHwnd);
    g_ovHwnd = nullptr;
    DestroyWindow(hwnd);
    return 0;
  case WM_DESTROY:
    PostQuitMessage(0);
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wparam, lparam);
}

static DWORD WINAPI OvThreadProc(LPVOID) {
  OvSeedRandom();
  HINSTANCE hi = GetModuleHandleW(nullptr);
  static bool ctlRegistered = false;
  if (!ctlRegistered) {
    WNDCLASSW wc{};
    wc.lpfnWndProc = OvCtlProc;
    wc.hInstance = hi;
    wc.lpszClassName = kOvCtlClass;
    if (!RegisterClassW(&wc)) { SetEvent(g_ovReady); return 1; }
    ctlRegistered = true;
  }
  g_ovCtlHwnd = CreateWindowExW(0, kOvCtlClass, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, hi, nullptr);
  SetEvent(g_ovReady);
  if (!g_ovCtlHwnd) return 1;
  MSG msg{};
  while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
    TranslateMessage(&msg);
    DispatchMessageW(&msg);
  }
  return 0;
}

// Called once from the UI thread at startup (normal GUI runs only, never --export).
static bool OvThreadStart() {
  if (g_ovThread) return g_ovCtlHwnd != nullptr;
  g_ovReady = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  if (!g_ovReady) return false;
  g_ovThread = CreateThread(nullptr, 0, OvThreadProc, nullptr, 0, nullptr);
  if (!g_ovThread) { CloseHandle(g_ovReady); g_ovReady = nullptr; return false; }
  WaitForSingleObject(g_ovReady, 2000);
  return g_ovCtlHwnd != nullptr;
}

static void OvShutdown() {
  if (g_ovThread) {
    if (g_ovCtlHwnd) PostMessageW(g_ovCtlHwnd, WM_APP_OV_QUIT, 0, 0);
    WaitForSingleObject(g_ovThread, 2500);
    CloseHandle(g_ovThread);
    g_ovThread = nullptr;
    g_ovCtlHwnd = nullptr;
  }
  if (g_ovReady) { CloseHandle(g_ovReady); g_ovReady = nullptr; }
}

// Rain/snow overlay follows the current weather: snow-kind codes -> snow, rain-kind
// codes -> rain, everything else (clear, cloudy, fog, haze, dust...) -> no overlay.
static OvMode OvModeForCode(int code) {
  int kind = IconForCode(code);
  if (kind == ICON_SNOW) return OV_SNOW;
  if (kind == ICON_RAIN) return OV_RAIN;
  return OV_NONE;
}

// Called from the UI thread whenever the weather state changes. It never touches an
// overlay window directly: it publishes the wanted mode and wakes the overlay thread.
// Wanted overlay mode: manual "off / rain / snow" override the weather; "auto" follows it.
static OvMode WantedOverlayMode() {
  if (g_effectMode == EFFECT_OFF) return OV_NONE;
  if (g_effectMode == EFFECT_RAIN) return OV_RAIN;
  if (g_effectMode == EFFECT_SNOW) return OV_SNOW;
  return g_weather.valid ? OvModeForCode(g_weather.code) : OV_NONE;
}
static void SyncOverlayWithWeather() {
  if (!g_hwnd) return;   // export mode / no UI: the overlay thread is never started
  OvMode want = WantedOverlayMode();
  InterlockedExchange(&g_ovWant, static_cast<LONG>(want));
  if (g_ovCtlHwnd) PostMessageW(g_ovCtlHwnd, WM_APP_OV_SYNC, 0, 0);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
  switch (msg) {
  case WM_APP_WEATHER: {
    FetchJob* job = (FetchJob*)lp;
    if (job->seq == g_fetchSeq) {
      if (job->ok) {
        WeatherData w;
        std::wstring err;
        if (ApplyWeatherJson(job->raw, w, err)) {
          g_weather = std::move(w);
        } else {
          g_weather.loading = false;
          g_weather.error = err;
        }
      } else {
        g_weather.loading = false;
        if (!g_weather.valid) g_weather.error = job->error;
      }
      if (g_weather.valid) g_weather.loading = false;
      BuildModel();
      Redraw();
    }
    delete job;
    return 0;
  }
  case WM_TIMER:
    if (wp == kTimerCaret) {
      g_caretOn = !g_caretOn;
      if (g_pickerOpen || (g_settingsOpen && g_refreshEditing)) Redraw();
      return 0;
    }
    if (wp == kTimerRefresh) {
      if (!g_weather.loading) StartFetch(true);
      return 0;
    }
    return 0;
  case WM_NCHITTEST: {
    POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    ScreenToClient(hwnd, &p);
    float x = p.x / g_scale - PAD, y = p.y / g_scale - PAD;
    return (x >= 0 && y >= 0 && x < CARD_W && y < CARD_H) ? HTCLIENT : HTTRANSPARENT;
  }
  case WM_LBUTTONDOWN: {
    SetFocus(hwnd);
    float x, y;
    ClientToCard(hwnd, lp, x, y);
    if (g_refreshEditing && !InRect(x, y, 98.0f, 126.0f, 204.0f, 40.0f)) {
      CommitRefreshEdit();
      Redraw();
    }
    if (HitClose(x, y)) { HideCard(); return 0; }
    if (LocHit(x, y)) {
      if (g_pickerOpen) ClosePicker(true);
      else OpenPicker();
      return 0;
    }
    if (GearHit(x, y)) {
      if (g_settingsOpen) CloseSettings(true);
      else OpenSettings();
      return 0;
    }
    if (y >= 0.0f && y < 58.0f && x >= 0.0f && x < CARD_W) {
      ReleaseCapture();
      SendMessageW(hwnd, WM_NCLBUTTONDOWN, HTCAPTION, 0);
      return 0;
    }
    if (g_pickerOpen) {
      int idx = PickRowAt(x, y);
      if (idx >= 0) ConfirmCity(g_pickResults[idx]);
      return 0;
    }
    if (g_settingsOpen) {
      if (InRect(x, y, 98.0f, 126.0f, 204.0f, 40.0f)) { if (!g_refreshEditing) StartRefreshEdit(); return 0; }
      if (InRect(x, y, 44.0f, 126.0f, 44.0f, 40.0f)) { AdjustRefresh(-5); return 0; }
      if (InRect(x, y, 312.0f, 126.0f, 44.0f, 40.0f)) { AdjustRefresh(5); return 0; }
      if (InRect(x, y, 44.0f, 219.0f, 98.0f, 40.0f)) { SetTrayMode(TRAY_ICON_TEMP); return 0; }
      if (InRect(x, y, 151.0f, 219.0f, 98.0f, 40.0f)) { SetTrayMode(TRAY_ICON_WEATHER); return 0; }
      if (InRect(x, y, 258.0f, 219.0f, 98.0f, 40.0f)) { SetTrayMode(TRAY_ICON_APP); return 0; }
      if (InRect(x, y, 152.0f, 290.0f, 98.0f, 40.0f)) { SetCardPos(CARD_POS_BOTTOM_RIGHT); return 0; }
      if (InRect(x, y, 258.0f, 290.0f, 98.0f, 40.0f)) { SetCardPos(CARD_POS_CENTER); return 0; }
      if (InRect(x, y, 44.0f, 385.0f, 72.0f, 40.0f)) { SetEffectMode(EFFECT_OFF); return 0; }
      if (InRect(x, y, 124.0f, 385.0f, 72.0f, 40.0f)) { SetEffectMode(EFFECT_RAIN); return 0; }
      if (InRect(x, y, 204.0f, 385.0f, 72.0f, 40.0f)) { SetEffectMode(EFFECT_SNOW); return 0; }
      if (InRect(x, y, 284.0f, 385.0f, 72.0f, 40.0f)) { SetEffectMode(EFFECT_AUTO); return 0; }
      if (InRect(x, y, 40.0f, 448.0f, 324.0f, 40.0f)) { ToggleAutoStart(); return 0; }
      if (InRect(x, y, 44.0f, 526.0f, 150.0f, 40.0f)) { SetLaunchMode(LAUNCH_SILENT); return 0; }
      if (InRect(x, y, 206.0f, 526.0f, 150.0f, 40.0f)) { SetLaunchMode(LAUNCH_POPUP); return 0; }
      if (InRect(x, y, 130.0f, 592.0f, 140.0f, 36.0f)) { CloseSettings(true); return 0; }
      return 0;
    }
    if (g_model.valid && HitHero(x, y)) {
      if (!g_weather.loading) StartFetch(true);
      return 0;
    }
    if (!g_model.valid && !g_weather.loading) {
      StartFetch(false);
      return 0;
    }
    return 0;
  }
  case WM_MOUSEMOVE: {
    float x, y;
    ClientToCard(hwnd, lp, x, y);
    bool hc = HitClose(x, y);
    bool hl = LocHit(x, y);
    int hr = g_pickerOpen ? PickRowAt(x, y) : -1;
    bool hh = !g_pickerOpen && !g_settingsOpen && g_model.valid && HitHero(x, y);
    bool hg = GearHit(x, y);
    if (hc != g_hoverClose || hl != g_hoverLoc || hr != g_hoverRow || hh != g_hoverHero || hg != g_hoverGear) {
      g_hoverClose = hc;
      g_hoverLoc = hl;
      g_hoverRow = hr;
      g_hoverHero = hh;
      g_hoverGear = hg;
      Redraw();
    }
    TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
    TrackMouseEvent(&tme);
    return 0;
  }
  case WM_MOUSELEAVE:
    if (g_hoverClose || g_hoverLoc || g_hoverHero || g_hoverGear || g_hoverRow >= 0) {
      g_hoverClose = false;
      g_hoverLoc = false;
      g_hoverHero = false;
      g_hoverGear = false;
      g_hoverRow = -1;
      Redraw();
    }
    return 0;
  case WM_SIZE:
    if ((wp == SIZE_RESTORED || wp == SIZE_MAXIMIZED) && g_hwnd) Redraw();
    return 0;
  case WM_MOUSEWHEEL:
    if (g_pickerOpen && (int)g_pickResults.size() > kRows) {
      int delta = GET_WHEEL_DELTA_WPARAM(wp);
      int maxScroll = std::max(0, (int)g_pickResults.size() - kRows);
      g_pickScroll = std::max(0, std::min(g_pickScroll - (delta / WHEEL_DELTA) * 3, maxScroll));
      Redraw();
      return 0;
    }
    return 0;
  case WM_KEYDOWN:
    if (g_pickerOpen) {
      int n = (int)g_pickResults.size();
      if (wp == VK_ESCAPE) { ClosePicker(true); return 0; }
      if (wp == VK_RETURN) {
        if (n > 0 && g_pickSel >= 0 && g_pickSel < n) ConfirmCity(g_pickResults[g_pickSel]);
        return 0;
      }
      if (wp == VK_UP) {
        if (n > 0) { g_pickSel = std::max(0, g_pickSel - 1); EnsureSelVisible(); Redraw(); }
        return 0;
      }
      if (wp == VK_DOWN) {
        if (n > 0) { g_pickSel = std::min(n - 1, g_pickSel + 1); EnsureSelVisible(); Redraw(); }
        return 0;
      }
      if (wp == VK_PRIOR) {
        if (n > 0) { g_pickSel = std::max(0, g_pickSel - kRows); g_pickScroll = std::max(0, g_pickScroll - kRows); EnsureSelVisible(); Redraw(); }
        return 0;
      }
      if (wp == VK_NEXT) {
        if (n > 0) { g_pickSel = std::min(n - 1, g_pickSel + kRows); g_pickScroll = std::min(std::max(0, n - kRows), g_pickScroll + kRows); EnsureSelVisible(); Redraw(); }
        return 0;
      }
      return 0;
    }
    if (g_settingsOpen && g_refreshEditing) {
      if (wp == VK_RETURN) { CommitRefreshEdit(); Redraw(); return 0; }
      if (wp == VK_ESCAPE) { CancelRefreshEdit(); Redraw(); return 0; }
      return 0;
    }
    if (wp == VK_ESCAPE) { if (g_settingsOpen) CloseSettings(true); else HideCard(); return 0; }
    if (wp == VK_F5) { if (!g_weather.loading) StartFetch(true); return 0; }
    return 0;
  case WM_CHAR: {
    if (g_settingsOpen && g_refreshEditing) {
      wchar_t ch = (wchar_t)wp;
      if (ch == 8) {
        if (!g_refreshBuf.empty()) {
          g_refreshBuf.pop_back();
          g_caretOn = true;
          if (g_hwnd) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
          Redraw();
        }
        return 0;
      }
      if (ch >= L'0' && ch <= L'9') {
        if (g_refreshBuf.size() < 3) {
          g_refreshBuf.push_back(ch);
          g_caretOn = true;
          if (g_hwnd) SetTimer(g_hwnd, kTimerCaret, 530, nullptr);
          Redraw();
        }
        return 0;
      }
      return 0;
    }
    if (!g_pickerOpen) return 0;
    wchar_t ch = (wchar_t)wp;
    if (ch == 8) {
      if (!g_query.empty()) { g_query.pop_back(); OnQueryChanged(); }
      return 0;
    }
    if (ch < 32 || ch == 127) return 0;
    if (g_query.size() < 24) { g_query.push_back(ch); OnQueryChanged(); }
    return 0;
  }
  case WM_IME_STARTCOMPOSITION:
    return 0;
  case WM_IME_COMPOSITION: {
    if (!g_pickerOpen) break;
    bool changed = false;
    HIMC himc = ImmGetContext(hwnd);
    if (himc) {
      if (lp & GCS_RESULTSTR) {
        LONG bytes = ImmGetCompositionStringW(himc, GCS_RESULTSTR, nullptr, 0);
        if (bytes > 0) {
          std::wstring s((size_t)bytes / sizeof(wchar_t), L'\0');
          ImmGetCompositionStringW(himc, GCS_RESULTSTR, &s[0], (DWORD)bytes);
          for (wchar_t c : s) {
            if (c >= 32 && g_query.size() < 24) { g_query.push_back(c); changed = true; }
          }
        }
      }
      ImmReleaseContext(hwnd, himc);
    }
    if (changed) OnQueryChanged();
    return 0;
  }
  case WM_CLOSE:
    HideCard();
    return 0;
  case WM_APP_TRAY:
    if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) ShowCardFromTray();
    else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) ShowTrayMenu();
    return 0;
  case WM_DESTROY:
    RemoveTrayIcon();
    g_hwnd = nullptr;
    PostQuitMessage(0);
    return 0;
  }
  if (g_msgTaskbarCreated && msg == g_msgTaskbarCreated) {
    g_trayAdded = false;
    AddTrayIcon();
    SyncOverlayWithWeather();
    return 0;
  }
  return DefWindowProcW(hwnd, msg, wp, lp);
}

static UINT QueryDpi() {
  HMODULE u = GetModuleHandleW(L"user32.dll");
  typedef UINT(WINAPI * Fn)();
  Fn fn = (Fn)(void*)GetProcAddress(u, "GetDpiForSystem");
  if (fn) { UINT d = fn(); if (d >= 48) return d; }
  HDC dc = GetDC(nullptr);
  UINT d = (UINT)GetDeviceCaps(dc, LOGPIXELSX);
  ReleaseDC(nullptr, dc);
  return d ? d : 96;
}

static bool LoadAppIcons(HICON& big, HICON& small) {
  // 1) app icon embedded in the exe (src/VisibleWeather.rc: 101 ICON "icon/clouds-and-sun.ico")
  HMODULE mod = GetModuleHandleW(nullptr);
  HICON lg = (HICON)LoadImageW(mod, MAKEINTRESOURCEW(kResIconApp), IMAGE_ICON, 256, 256, 0);
  if (lg) {
    HICON sm = (HICON)LoadImageW(mod, MAKEINTRESOURCEW(kResIconApp), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    big = lg;
    small = sm ? sm : lg;
    return true;
  }
  // 2) dev fallback: icon/clouds-and-sun.ico next to the exe
  std::wstring exe = ExeDir();
  const wchar_t* candidates[] = {
    L"\\icon\\clouds-and-sun.ico", L"\\..\\icon\\clouds-and-sun.ico", L"\\..\\..\\icon\\clouds-and-sun.ico",
  };
  for (const wchar_t* rel : candidates) {
    std::wstring p = exe + rel;
    HICON flg = (HICON)LoadImageW(nullptr, p.c_str(), IMAGE_ICON, 256, 256, LR_LOADFROMFILE);
    if (!flg) flg = (HICON)LoadImageW(nullptr, p.c_str(), IMAGE_ICON, 0, 0, LR_LOADFROMFILE | LR_DEFAULTSIZE);
    if (!flg) continue;
    HICON sm = (HICON)LoadImageW(nullptr, p.c_str(), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_LOADFROMFILE);
    big = flg;
    small = sm ? sm : flg;
    return true;
  }
  return false;
}

static int RunApp(HINSTANCE hInst) {
  UINT dpi = QueryDpi();
  g_scale = dpi / 96.0f;
  UINT pxW = (UINT)lroundf(WIN_W * g_scale), pxH = (UINT)lroundf(WIN_H * g_scale);
  if (!CreateSurface(g_s, pxW, pxH, (float)dpi)) return 1;

  WNDCLASSEXW wc{};
  wc.cbSize = sizeof(wc);
  wc.lpfnWndProc = WndProc;
  wc.hInstance = hInst;
  wc.lpszClassName = kWndClass;
  wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
  HICON iconBig = nullptr, iconSmall = nullptr;
  if (LoadAppIcons(iconBig, iconSmall)) {
    wc.hIcon = iconBig;
    wc.hIconSm = iconSmall;
    g_appIconSmall = iconSmall;
  } else {
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
  }
  RegisterClassExW(&wc);
  g_msgTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

  int x = 0, y = 0;
  CardWindowPosFor(g_cardPos, pxW, pxH, x, y);
  g_hwnd = CreateWindowExW(WS_EX_LAYERED, kWndClass, kWndTitle, WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, x, y,
                           (int)pxW, (int)pxH, nullptr, nullptr, hInst, nullptr);
  if (!g_hwnd) return 1;

  OvThreadStart();
  BuildModel();
  ApplyRefreshTimer();
  AddTrayIcon();
  if (g_launchMode != LAUNCH_SILENT) {
    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    Redraw();
  }
  StartFetch(false);

  MSG m;
  while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    TranslateMessage(&m);
    DispatchMessageW(&m);
  }
  OvShutdown();
  DestroySurface(g_s);
  return 0;
}

// -------------------------------------------------------------------- init --
static bool InitGraphics() {
  if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) return false;
  if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, kIID_ID2D1Factory, nullptr, (void**)&g_d2d.p)))
    return false;
  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, kIID_IDWriteFactory, (IUnknown**)&g_dwr.p)))
    return false;
  if (FAILED(CoCreateInstance(kCLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, kIID_IWICImagingFactory,
                              (void**)&g_wic.p)))
    return false;
  if (FAILED(g_d2d->CreateRoundedRectangleGeometry(
          D2D1::RoundedRect(D2D1::RectF(0, 0, CARD_W, CARD_H), CARD_R, CARD_R), g_cardClip.put())))
    return false;
  {
    D2D1_STROKE_STYLE_PROPERTIES ssp = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND);
    g_d2d->CreateStrokeStyle(&ssp, nullptr, 0, g_roundStroke.put());
  }

  const wchar_t* YH = L"Microsoft YaHei UI";
  MakeFormat(g_fCity, YH, 14.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fBig, L"Segoe UI", 104.0f, DWRITE_FONT_WEIGHT_LIGHT, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fCond, YH, 21.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fSub, YH, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fUpdated, YH, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
  MakeFormat(g_fMetricLabel, YH, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fMetricValue, YH, 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fPanelTitle, YH, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fHourLabel, YH, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fHourTemp, YH, 16.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fDay, YH, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fDayLow, YH, 13.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
  MakeFormat(g_fDayHigh, YH, 13.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fHint, YH, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fSearch, YH, 15.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fInfo, YH, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fInfoRight, YH, 10.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_TRAILING);
  MakeFormat(g_fRowName, YH, 15.5f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fRowSub, YH, 11.0f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fStatusTitle, YH, 19.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fStatusSub, YH, 12.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fEmptyTitle, YH, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fEmptySub, YH, 11.5f, DWRITE_FONT_WEIGHT_NORMAL, DWRITE_TEXT_ALIGNMENT_CENTER);

  MakeFormat(g_fSetTitle, YH, 20.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fSetLabel, YH, 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);
  MakeFormat(g_fSetValue, YH, 17.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fSetBtn, YH, 15.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fSeg, YH, 14.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_CENTER);
  MakeFormat(g_fSetInput, YH, 17.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD, DWRITE_TEXT_ALIGNMENT_LEADING);

  LoadIconGeometry(ICON_SUN, kResSvgSun, L"sun-solid-full.svg");
  LoadIconGeometry(ICON_RAIN, kResSvgRain, L"cloud-showers-heavy-solid-full.svg");
  LoadIconGeometry(ICON_SNOW, kResSvgSnow, L"snowflake-regular-full.svg");
  LoadIconGeometry(ICON_CLOUD, kResSvgCloud, L"cloud-solid-full.svg");
  LoadSvgPathGeometry(kResSvgGear, L"gear-solid-full.svg", g_gearGeo);
  return true;
}

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
  int argc = 0;
  LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
  std::wstring exportPath;
  std::wstring cityNum;
  float dpi = 0.0f;
  for (int i = 1; argv && i < argc; ++i) {
    std::wstring a = argv[i];
    if (a == L"--export" && i + 1 < argc) exportPath = argv[++i];
    else if (a == L"--city" && i + 1 < argc) cityNum = argv[++i];
    else if (a == L"--dpi" && i + 1 < argc) dpi = (float)_wtof(argv[++i]);
  }
  if (argv) LocalFree(argv);

  {
    HMODULE u = GetModuleHandleW(L"user32.dll");
    typedef BOOL(WINAPI * Fn)();
    Fn fn = (Fn)(void*)GetProcAddress(u, "SetProcessDPIAware");
    if (fn) fn();
  }

  if (!InitGraphics()) return 1;
  LoadSettings();

  if (!LoadCities()) {
    City c;
    c.num = L"101010100";
    c.province = L"北京";
    c.name = L"北京";
    c.display = L"北京";
    g_cities.push_back(c);
    g_hot.push_back(0);
  }
  if (!cityNum.empty()) {
    g_cityIndex = FindCityNum(cityNum);
  } else {
    std::wstring pref = LoadCityPref();
    g_cityIndex = pref.empty() ? -1 : FindCityNum(pref);
  }
  if (g_cityIndex < 0) g_cityIndex = FindCityNum(L"101010100");
  if (g_cityIndex < 0) g_cityIndex = 0;

  if (!exportPath.empty()) {
    FetchJob job;
    job.num = g_cities[g_cityIndex].num;
    job.ok = HttpGet(L"weatherapi.market.xiaomi.com", WeatherPath(job.num), job.raw, job.error);
    if (!job.ok) return 2;
    WeatherData w;
    std::wstring err;
    if (!ApplyWeatherJson(job.raw, w, err)) return 3;
    g_weather = std::move(w);
    BuildModel();
    float d = dpi > 0.0f ? dpi : 192.0f;
    float s = d / 96.0f;
    UINT wpx = (UINT)lroundf(WIN_W * s), hpx = (UINT)lroundf(WIN_H * s);
    if (!CreateSurface(g_s, wpx, hpx, d)) return 4;
    bool ok = RenderCard() && ExportPng(exportPath);
    DestroySurface(g_s);
    return ok ? 0 : 5;
  }
  return RunApp(hInst);
}
