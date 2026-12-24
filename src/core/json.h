// Minimal JSON: enough for ffprobe, yt-dlp -J and our own settings/queue files.
#pragma once
#include <algorithm>
#include <climits>
#include <cstdint>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace ea::json {

struct Value {
    enum Type { Null, Bool, Num, Str, Arr, Obj };
    Type t = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Value> a;
    std::vector<std::pair<std::string, Value>> o;

    Value() = default;
    Value(bool v) : t(Bool), b(v) {}
    Value(int v) : t(Num), n(v) {}
    Value(long long v) : t(Num), n((double)v) {}
    Value(unsigned long long v) : t(Num), n((double)v) {}
    Value(double v) : t(Num), n(v) {}
    Value(const char* v) : t(Str), s(v) {}
    Value(const std::string& v) : t(Str), s(v) {}
    Value(const std::wstring& v);
    static Value array() { Value v; v.t = Arr; return v; }
    static Value object() { Value v; v.t = Obj; return v; }

    bool isNull() const { return t == Null; }
    bool isObj() const { return t == Obj; }
    bool isArr() const { return t == Arr; }
    bool isStr() const { return t == Str; }
    bool has(const char* k) const;
    const Value& operator[](const char* k) const;
    const Value& operator[](const std::string& k) const { return (*this)[k.c_str()]; }
    const Value& operator[](size_t i) const;
    const Value& operator[](int i) const { return (*this)[(size_t)(i < 0 ? 0 : i)]; }
    size_t size() const { return t == Arr ? a.size() : t == Obj ? o.size() : 0; }

    std::string str(const std::string& def = "") const;
    std::wstring wstr(const std::wstring& def = L"") const;
    double num(double def = 0) const;  // also parses numeric strings ("1234")
    long long integer(long long def = 0) const { return (long long)num((double)def); }
    bool boolean(bool def = false) const;

    Value& set(const std::string& k, Value v);
    Value& push(Value v);
};

bool parse(const std::string& text, Value& out, std::string* err = nullptr);
std::string dump(const Value& v, bool pretty = false);
Value load(const std::wstring& path);  // Null when the file is missing or damaged

// A stored struct names its fields once, in a function that hands each one to `f`: f("key", field) or, for a
// number or an enum, f("key", field, lowest, highest). Save writes them; Load reads them back, clamped, and a
// missing or unreadable value leaves the field as it is (its default).
struct Save {
    Value v = Value::object();
    template <class T> void operator()(const char* k, const T& x, double = 0, double = 0) {
        if constexpr (std::is_enum_v<T>) v.set(k, (int)x);
        else if constexpr (requires { x.toJson(); }) v.set(k, x.toJson());
        else if constexpr (std::is_same_v<T, int64_t>) v.set(k, (long long)x);
        else v.set(k, x);
    }
};
struct Load {
    const Value& v;
    template <class T> void operator()(const char* k, T& x, double lo = INT_MIN, double hi = INT_MAX) const {
        const Value& j = v[k];
        if constexpr (std::is_same_v<T, Value>) x = j;
        else if constexpr (std::is_same_v<T, std::string>) x = j.str(x);
        else if constexpr (std::is_same_v<T, std::wstring>) x = j.wstr(x);
        else if constexpr (std::is_same_v<T, bool>) x = j.boolean(x);
        else if constexpr (std::is_same_v<T, int64_t>) x = j.integer(x);
        else if constexpr (std::is_same_v<T, double>) x = std::clamp(j.num(x), lo, hi);
        else if constexpr (requires { T::fromJson(j); }) x = T::fromJson(j);
        else x = (T)std::clamp((int)j.num((double)(int)x), (int)lo, (int)hi);
    }
};

}  // namespace ea::json
