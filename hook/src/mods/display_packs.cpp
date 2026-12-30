// SPDX-License-Identifier: MIT
#include "display_packs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>
#include <limits>
#include <map>
#include <mutex>
#include <set>
#include <utility>

#if defined(QT_GUI_LIB)
#include <QImage>
#endif

namespace mods {

namespace {

// -----------------------------------------------------------------------------
// Minimal strict JSON parser (RFC 8259, zero external deps, pure C++17).
// -----------------------------------------------------------------------------

struct JsonValue
{
    enum class Kind { Null, Bool, Number, String, Array, Object };
    Kind kind = Kind::Null;
    bool b = false;
    double n = 0.0;
    std::string s;
    std::vector<JsonValue> arr;
    std::vector<std::pair<std::string, JsonValue>> obj;

    const JsonValue* find(const char* key) const
    {
        if (kind != Kind::Object)
            return nullptr;
        for (const auto& kv : obj) {
            if (kv.first == key)
                return &kv.second;
        }
        return nullptr;
    }

    bool hasOnlyKeys(const std::set<std::string>& allowed, std::string& badKey) const
    {
        if (kind != Kind::Object)
            return false;
        for (const auto& kv : obj) {
            if (allowed.find(kv.first) == allowed.end()) {
                badKey = kv.first;
                return false;
            }
        }
        return true;
    }
};

class JsonParser
{
public:
    explicit JsonParser(const std::string& src) : m_src(src) {}

    bool parse(JsonValue& out, std::string& err)
    {
        skipWs();
        if (!parseValue(out, err, 0))
            return false;
        skipWs();
        if (m_pos != m_src.size()) {
            err = "unexpected trailing characters in JSON";
            return false;
        }
        return true;
    }

private:
    const std::string& m_src;
    size_t m_pos = 0;

    void skipWs()
    {
        while (m_pos < m_src.size()) {
            const char c = m_src[m_pos];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
                ++m_pos;
            else
                break;
        }
    }

    bool parseHex4(uint32_t& out)
    {
        if (m_pos + 4 > m_src.size())
            return false;
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = m_src[m_pos + size_t(i)];
            v <<= 4;
            if (c >= '0' && c <= '9')
                v |= uint32_t(c - '0');
            else if (c >= 'a' && c <= 'f')
                v |= uint32_t(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F')
                v |= uint32_t(c - 'A' + 10);
            else
                return false;
        }
        m_pos += 4;
        out = v;
        return true;
    }

    static void appendUtf8(std::string& dst, uint32_t cp)
    {
        if (cp <= 0x7Fu) {
            dst.push_back(char(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(char(0xC0u | (cp >> 6)));
            dst.push_back(char(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(char(0xE0u | (cp >> 12)));
            dst.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(char(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            dst.push_back(char(0xF0u | (cp >> 18)));
            dst.push_back(char(0x80u | ((cp >> 12) & 0x3Fu)));
            dst.push_back(char(0x80u | ((cp >> 6) & 0x3Fu)));
            dst.push_back(char(0x80u | (cp & 0x3Fu)));
        }
    }

    bool parseString(std::string& out, std::string& err)
    {
        if (m_pos >= m_src.size() || m_src[m_pos] != '"') {
            err = "expected string";
            return false;
        }
        ++m_pos;
        out.clear();
        while (m_pos < m_src.size()) {
            const unsigned char ch = static_cast<unsigned char>(m_src[m_pos++]);
            if (ch == '"')
                return true;
            if (ch < 0x20u) {
                err = "control character inside JSON string";
                return false;
            }
            if (ch == '\\') {
                if (m_pos >= m_src.size()) {
                    err = "unterminated escape sequence";
                    return false;
                }
                const char e = m_src[m_pos++];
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
                    uint32_t cp = 0;
                    if (!parseHex4(cp)) {
                        err = "invalid \\u escape";
                        return false;
                    }
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (m_pos + 2 > m_src.size() || m_src[m_pos] != '\\' || m_src[m_pos + 1] != 'u') {
                            err = "missing low surrogate in \\u escape";
                            return false;
                        }
                        m_pos += 2;
                        uint32_t low = 0;
                        if (!parseHex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                            err = "invalid low surrogate in \\u escape";
                            return false;
                        }
                        cp = 0x10000u + (((cp - 0xD800u) << 10) | (low - 0xDC00u));
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        err = "unexpected low surrogate in \\u escape";
                        return false;
                    }
                    appendUtf8(out, cp);
                    break;
                }
                default:
                    err = "invalid escape character in JSON string";
                    return false;
                }
            } else {
                out.push_back(char(ch));
            }
        }
        err = "unterminated JSON string";
        return false;
    }

    bool parseNumber(double& out, std::string& err)
    {
        const size_t start = m_pos;
        if (m_pos < m_src.size() && m_src[m_pos] == '-')
            ++m_pos;
        if (m_pos >= m_src.size()) {
            err = "invalid number";
            return false;
        }
        if (m_src[m_pos] == '0') {
            ++m_pos;
        } else if (m_src[m_pos] >= '1' && m_src[m_pos] <= '9') {
            while (m_pos < m_src.size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9')
                ++m_pos;
        } else {
            err = "invalid number";
            return false;
        }
        if (m_pos < m_src.size() && m_src[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_src.size() || m_src[m_pos] < '0' || m_src[m_pos] > '9') {
                err = "invalid fractional number";
                return false;
            }
            while (m_pos < m_src.size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9')
                ++m_pos;
        }
        if (m_pos < m_src.size() && (m_src[m_pos] == 'e' || m_src[m_pos] == 'E')) {
            ++m_pos;
            if (m_pos < m_src.size() && (m_src[m_pos] == '+' || m_src[m_pos] == '-'))
                ++m_pos;
            if (m_pos >= m_src.size() || m_src[m_pos] < '0' || m_src[m_pos] > '9') {
                err = "invalid exponent in number";
                return false;
            }
            while (m_pos < m_src.size() && m_src[m_pos] >= '0' && m_src[m_pos] <= '9')
                ++m_pos;
        }
        const std::string tok = m_src.substr(start, m_pos - start);
        char* endPtr = nullptr;
        const double val = std::strtod(tok.c_str(), &endPtr);
        if (!endPtr || *endPtr != '\0' || !std::isfinite(val)) {
            err = "number out of range";
            return false;
        }
        out = val;
        return true;
    }

    bool parseValue(JsonValue& out, std::string& err, int depth)
    {
        if (depth > 32) {
            err = "JSON nesting too deep";
            return false;
        }
        skipWs();
        if (m_pos >= m_src.size()) {
            err = "unexpected end of JSON";
            return false;
        }
        const char c = m_src[m_pos];
        if (c == '{') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Object;
            ++m_pos;
            skipWs();
            if (m_pos < m_src.size() && m_src[m_pos] == '}') {
                ++m_pos;
                return true;
            }
            std::set<std::string> seenKeys;
            while (true) {
                skipWs();
                std::string key;
                if (!parseString(key, err))
                    return false;
                if (!seenKeys.insert(key).second) {
                    err = "duplicate JSON key: " + key;
                    return false;
                }
                skipWs();
                if (m_pos >= m_src.size() || m_src[m_pos] != ':') {
                    err = "expected ':' after object key";
                    return false;
                }
                ++m_pos;
                JsonValue val;
                if (!parseValue(val, err, depth + 1))
                    return false;
                out.obj.emplace_back(std::move(key), std::move(val));
                skipWs();
                if (m_pos < m_src.size() && m_src[m_pos] == ',') {
                    ++m_pos;
                    continue;
                }
                if (m_pos < m_src.size() && m_src[m_pos] == '}') {
                    ++m_pos;
                    return true;
                }
                err = "expected ',' or '}' in object";
                return false;
            }
        }
        if (c == '[') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Array;
            ++m_pos;
            skipWs();
            if (m_pos < m_src.size() && m_src[m_pos] == ']') {
                ++m_pos;
                return true;
            }
            while (true) {
                JsonValue item;
                if (!parseValue(item, err, depth + 1))
                    return false;
                out.arr.push_back(std::move(item));
                skipWs();
                if (m_pos < m_src.size() && m_src[m_pos] == ',') {
                    ++m_pos;
                    continue;
                }
                if (m_pos < m_src.size() && m_src[m_pos] == ']') {
                    ++m_pos;
                    return true;
                }
                err = "expected ',' or ']' in array";
                return false;
            }
        }
        if (c == '"') {
            out = JsonValue{};
            out.kind = JsonValue::Kind::String;
            return parseString(out.s, err);
        }
        if (c == 't' && m_src.compare(m_pos, 4, "true") == 0) {
            m_pos += 4;
            out = JsonValue{};
            out.kind = JsonValue::Kind::Bool;
            out.b = true;
            return true;
        }
        if (c == 'f' && m_src.compare(m_pos, 5, "false") == 0) {
            m_pos += 5;
            out = JsonValue{};
            out.kind = JsonValue::Kind::Bool;
            out.b = false;
            return true;
        }
        if (c == 'n' && m_src.compare(m_pos, 4, "null") == 0) {
            m_pos += 4;
            out = JsonValue{};
            out.kind = JsonValue::Kind::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out = JsonValue{};
            out.kind = JsonValue::Kind::Number;
            return parseNumber(out.n, err);
        }
        err = "unexpected character in JSON";
        return false;
    }
};

// -----------------------------------------------------------------------------
// Validation helpers matching api/displays.schema.json & wave board contracts.
// -----------------------------------------------------------------------------

bool isLowerAlpha(char c) { return c >= 'a' && c <= 'z'; }
bool isLowerAlnum(char c) { return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'); }
bool isLowerAlnumUnder(char c) { return isLowerAlnum(c) || c == '_'; }
bool isHexChar(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }

int hexVal(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    return c - 'A' + 10;
}

bool isValidPackId(const std::string& id)
{
    // ^[a-z][a-z0-9]{1,39}$
    if (id.size() < 2 || id.size() > 40 || !isLowerAlpha(id[0]))
        return false;
    for (size_t i = 1; i < id.size(); ++i) {
        if (!isLowerAlnum(id[i]))
            return false;
    }
    return true;
}

bool isReservedDisplayPackId(const std::string& id)
{
    return id == "anim" || id == "light" || id == "model" || id == "x" || id == "sys";
}

bool isValidDisplayKind(const std::string& kind)
{
    // ^[a-z][a-z0-9_]{0,31}$ (no hyphens!)
    if (kind.empty() || kind.size() > 32 || !isLowerAlpha(kind[0]))
        return false;
    for (size_t i = 1; i < kind.size(); ++i) {
        if (!isLowerAlnumUnder(kind[i]))
            return false;
    }
    return true;
}

bool isValidPngFileName(const std::string& file)
{
    // ^[A-Za-z0-9_][A-Za-z0-9_.-]{0,99}\.png$ and disallow ".."
    if (file.size() < 5 || file.size() > 104)
        return false;
    if (file.compare(file.size() - 4, 4, ".png") != 0)
        return false;
    if (file.find("..") != std::string::npos)
        return false;
    const char first = file[0];
    if (!((first >= 'A' && first <= 'Z') || (first >= 'a' && first <= 'z') || (first >= '0' && first <= '9') || first == '_'))
        return false;
    for (size_t i = 1; i < file.size() - 4; ++i) {
        const char c = file[i];
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '-';
        if (!ok)
            return false;
    }
    return true;
}

size_t utf8CodePoints(const std::string& s)
{
    size_t n = 0;
    for (unsigned char c : s) {
        if ((c & 0xC0u) != 0x80u)
            ++n;
    }
    return n;
}

bool parseHex6(const std::string& s, DisplayRgb& out)
{
    if (s.size() != 6)
        return false;
    for (char c : s) {
        if (!isHexChar(c))
            return false;
    }
    out.r = uint8_t((hexVal(s[0]) << 4) | hexVal(s[1]));
    out.g = uint8_t((hexVal(s[2]) << 4) | hexVal(s[3]));
    out.b = uint8_t((hexVal(s[4]) << 4) | hexVal(s[5]));
    return true;
}

bool parseColorRef(const JsonValue& v, DisplayColorRef& out)
{
    if (v.kind != JsonValue::Kind::String)
        return false;
    if (v.s == "bg") { out.slot = DisplayColorRef::Slot::Bg; return true; }
    if (v.s == "primary") { out.slot = DisplayColorRef::Slot::Primary; return true; }
    if (v.s == "accent") { out.slot = DisplayColorRef::Slot::Accent; return true; }
    if (v.s == "warn") { out.slot = DisplayColorRef::Slot::Warn; return true; }
    if (v.s == "crit") { out.slot = DisplayColorRef::Slot::Crit; return true; }
    if (v.s == "text") { out.slot = DisplayColorRef::Slot::Text; return true; }
    DisplayRgb rgb;
    if (parseHex6(v.s, rgb)) {
        out.slot = DisplayColorRef::Slot::Literal;
        out.literal = rgb;
        return true;
    }
    return false;
}

bool readFileBytes(const std::string& path, size_t maxBytes, std::vector<uint8_t>& out, std::string& err)
{
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in.is_open()) {
        err = "cannot open file: " + path;
        return false;
    }
    const std::streamoff sz = in.tellg();
    if (sz < 0) {
        err = "cannot determine file size: " + path;
        return false;
    }
    if (static_cast<uint64_t>(sz) > maxBytes) {
        err = "file exceeds size limit: " + path;
        return false;
    }
    out.resize(static_cast<size_t>(sz));
    if (sz > 0) {
        in.seekg(0, std::ios::beg);
        if (!in.read(reinterpret_cast<char*>(out.data()), sz)) {
            err = "failed reading file: " + path;
            return false;
        }
    }
    return true;
}

std::string joinPath(const std::string& folder, const std::string& file)
{
    if (folder.empty())
        return file;
    const char last = folder.back();
    if (last == '/' || last == '\\')
        return folder + file;
    return folder + "/" + file;
}

uint32_t readBe32(const uint8_t* p)
{
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

// Fast PNG signature & IHDR header cap check before handing bytes to any decoder.
bool checkPngHeader(const uint8_t* data, size_t len, uint32_t& outW, uint32_t& outH, std::string& err)
{
    static constexpr uint8_t kSig[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};
    if (len < 24 || std::memcmp(data, kSig, 8) != 0) {
        err = "invalid PNG signature or truncated header";
        return false;
    }
    const uint32_t ihdrLen = readBe32(data + 8);
    if (ihdrLen < 13 || std::memcmp(data + 12, "IHDR", 4) != 0) {
        err = "missing or invalid PNG IHDR chunk";
        return false;
    }
    const uint32_t w = readBe32(data + 16);
    const uint32_t h = readBe32(data + 20);
    if (w == 0 || h == 0 || w > kMaxDisplayImageDim || h > kMaxDisplayImageDim) {
        err = "PNG dimensions out of allowed range (1..2048)";
        return false;
    }
    const uint64_t bytes = uint64_t(w) * uint64_t(h) * 4ull;
    if (bytes > kMaxDisplayImageBytes) {
        err = "PNG decoded size exceeds 16 MB cap";
        return false;
    }
    outW = w;
    outH = h;
    return true;
}

std::mutex g_decoderLock;
DisplayImageDecodeFn g_customDecoder = nullptr;

bool decodePngBytes(const std::vector<uint8_t>& bytes, DisplayImage& out, std::string& err)
{
    uint32_t hdrW = 0, hdrH = 0;
    if (!checkPngHeader(bytes.data(), bytes.size(), hdrW, hdrH, err))
        return false;

    DisplayImageDecodeFn fn = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_decoderLock);
        fn = g_customDecoder;
    }
    if (fn) {
        uint32_t w = 0, h = 0;
        std::vector<uint8_t> rgba;
        if (!fn(bytes.data(), bytes.size(), w, h, rgba, err))
            return false;
        if (w == 0 || h == 0 || w > kMaxDisplayImageDim || h > kMaxDisplayImageDim ||
            uint64_t(w) * uint64_t(h) * 4ull > kMaxDisplayImageBytes ||
            rgba.size() != size_t(w) * size_t(h) * 4u) {
            err = "decoded PNG dimensions or buffer invalid";
            return false;
        }
        out.w = w;
        out.h = h;
        out.rgba = std::move(rgba);
        return true;
    }

#if defined(QT_GUI_LIB)
    if (bytes.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        err = "PNG data too large";
        return false;
    }
    QImage img = QImage::fromData(bytes.data(), static_cast<int>(bytes.size()), "PNG");
    if (img.isNull()) {
        err = "corrupt or unreadable PNG image";
        return false;
    }
    const int iw = img.width();
    const int ih = img.height();
    if (iw <= 0 || ih <= 0 || uint32_t(iw) > kMaxDisplayImageDim || uint32_t(ih) > kMaxDisplayImageDim) {
        err = "PNG dimensions out of allowed range (1..2048)";
        return false;
    }
    const uint64_t need = uint64_t(iw) * uint64_t(ih) * 4ull;
    if (need > kMaxDisplayImageBytes) {
        err = "PNG decoded size exceeds 16 MB cap";
        return false;
    }
    QImage rgba = img.convertToFormat(QImage::Format_RGBA8888);
    if (rgba.isNull()) {
        err = "failed to convert PNG to RGBA8888";
        return false;
    }
    out.w = uint32_t(iw);
    out.h = uint32_t(ih);
    out.rgba.resize(static_cast<size_t>(need));
    const size_t rowBytes = size_t(iw) * 4u;
    for (int y = 0; y < ih; ++y) {
        std::memcpy(out.rgba.data() + size_t(y) * rowBytes, rgba.constScanLine(y), rowBytes);
    }
    return true;
#else
    (void)hdrW;
    (void)hdrH;
    err = "no PNG decoder configured in non-Qt build";
    return false;
#endif
}

bool reqString(const JsonValue& obj, const char* key, size_t minCp, size_t maxCp, const std::string& where, std::string& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v || v->kind != JsonValue::Kind::String) {
        err = where + "." + key + " must be a string";
        return false;
    }
    const size_t cp = utf8CodePoints(v->s);
    if (cp < minCp || cp > maxCp) {
        err = where + "." + key + " length out of range";
        return false;
    }
    out = v->s;
    return true;
}

bool optString(const JsonValue& obj, const char* key, size_t minCp, size_t maxCp, const std::string& where, std::string& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v)
        return true;
    if (v->kind != JsonValue::Kind::String) {
        err = where + "." + key + " must be a string";
        return false;
    }
    const size_t cp = utf8CodePoints(v->s);
    if (cp < minCp || cp > maxCp) {
        err = where + "." + key + " length out of range";
        return false;
    }
    out = v->s;
    return true;
}

bool reqNumber(const JsonValue& obj, const char* key, double lo, double hi, const std::string& where, double& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v || v->kind != JsonValue::Kind::Number || !std::isfinite(v->n) || v->n < lo || v->n > hi) {
        err = where + "." + key + " must be a number in range";
        return false;
    }
    out = v->n;
    return true;
}

bool optNumber(const JsonValue& obj, const char* key, double lo, double hi, const std::string& where, float& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v)
        return true;
    if (v->kind != JsonValue::Kind::Number || !std::isfinite(v->n) || v->n < lo || v->n > hi) {
        err = where + "." + key + " must be a number in range";
        return false;
    }
    out = static_cast<float>(v->n);
    return true;
}

bool reqInt(const JsonValue& obj, const char* key, int lo, int hi, const std::string& where, int& out, std::string& err)
{
    double d = 0.0;
    if (!reqNumber(obj, key, lo, hi, where, d, err) || d != std::floor(d)) {
        err = where + "." + key + " must be an integer in range";
        return false;
    }
    out = int(d);
    return true;
}

bool optInt(const JsonValue& obj, const char* key, int lo, int hi, const std::string& where, int& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v)
        return true;
    if (v->kind != JsonValue::Kind::Number || !std::isfinite(v->n) || v->n != std::floor(v->n) || v->n < lo || v->n > hi) {
        err = where + "." + key + " must be an integer in range";
        return false;
    }
    out = int(v->n);
    return true;
}

bool reqBool(const JsonValue& obj, const char* key, const std::string& where, bool& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v || v->kind != JsonValue::Kind::Bool) {
        err = where + "." + key + " must be a boolean";
        return false;
    }
    out = v->b;
    return true;
}

bool optBool(const JsonValue& obj, const char* key, const std::string& where, bool& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v)
        return true;
    if (v->kind != JsonValue::Kind::Bool) {
        err = where + "." + key + " must be a boolean";
        return false;
    }
    out = v->b;
    return true;
}

bool reqHex(const JsonValue& obj, const char* key, const std::string& where, DisplayRgb& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v || v->kind != JsonValue::Kind::String || !parseHex6(v->s, out)) {
        err = where + "." + key + " must be a 6-digit hex color";
        return false;
    }
    return true;
}

bool optColorRef(const JsonValue& obj, const char* key, const std::string& where, DisplayColorRef& out, std::string& err)
{
    const JsonValue* v = obj.find(key);
    if (!v)
        return true;
    if (!parseColorRef(*v, out)) {
        err = where + "." + key + " must be a palette color name or 6-digit hex";
        return false;
    }
    return true;
}

bool parsePalette(const JsonValue& obj, const std::string& where, DisplayPalette& out, std::string& err)
{
    static const std::set<std::string> kKeys = {"bg", "primary", "accent", "warn", "crit", "text"};
    std::string bad;
    if (!obj.hasOnlyKeys(kKeys, bad)) {
        err = where + " has unknown field: " + bad;
        return false;
    }
    return reqHex(obj, "bg", where, out.bg, err) &&
           reqHex(obj, "primary", where, out.primary, err) &&
           reqHex(obj, "accent", where, out.accent, err) &&
           reqHex(obj, "warn", where, out.warn, err) &&
           reqHex(obj, "crit", where, out.crit, err) &&
           reqHex(obj, "text", where, out.text, err);
}

bool parseLook(const JsonValue& obj, const std::string& where, DisplayLook& out, std::string& err)
{
    static const std::set<std::string> kKeys = {"id", "name", "bg", "primary", "accent", "warn", "crit", "text", "h"};
    std::string bad;
    if (!obj.hasOnlyKeys(kKeys, bad)) {
        err = where + " has unknown field: " + bad;
        return false;
    }
    if (!reqInt(obj, "id", 0, 99, where, out.id, err))
        return false;
    if (!reqString(obj, "name", 1, 40, where, out.name, err))
        return false;
    if (!reqHex(obj, "bg", where, out.normal.bg, err) ||
        !reqHex(obj, "primary", where, out.normal.primary, err) ||
        !reqHex(obj, "accent", where, out.normal.accent, err) ||
        !reqHex(obj, "warn", where, out.normal.warn, err) ||
        !reqHex(obj, "crit", where, out.normal.crit, err) ||
        !reqHex(obj, "text", where, out.normal.text, err))
        return false;
    const JsonValue* hc = obj.find("h");
    if (hc) {
        if (!parsePalette(*hc, where + ".h", out.h, err))
            return false;
        out.hasHighContrast = true;
    }
    return true;
}

bool parseWidget(const JsonValue& obj, const std::string& folder, const std::string& where, DisplayWidget& out, std::string& err)
{
    std::string type;
    if (!reqString(obj, "type", 1, 32, where, type, err))
        return false;

    double dx = 0, dy = 0, dw = 0, dh = 0;
    if (!reqNumber(obj, "x", 0.0, 1.0, where, dx, err) ||
        !reqNumber(obj, "y", 0.0, 1.0, where, dy, err) ||
        !reqNumber(obj, "w", 0.0, 1.0, where, dw, err) ||
        !reqNumber(obj, "h", 0.0, 1.0, where, dh, err))
        return false;
    out.x = float(dx);
    out.y = float(dy);
    out.w = float(dw);
    out.h = float(dh);

    std::string bad;
    if (type == "rect") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "fill", "border", "radius"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::Rect;
        return optColorRef(obj, "fill", where, out.fill, err) &&
               optColorRef(obj, "border", where, out.border, err) &&
               optNumber(obj, "radius", 0.0, 0.5, where, out.radius, err);
    }
    if (type == "label") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "text", "color", "size", "align", "bold"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::Label;
        if (!reqString(obj, "text", 1, 120, where, out.text, err))
            return false;
        if (!optColorRef(obj, "color", where, out.color, err))
            return false;
        if (!optNumber(obj, "size", 0.01, 1.0, where, out.size, err))
            return false;
        std::string align;
        if (!optString(obj, "align", 1, 16, where, align, err))
            return false;
        if (!align.empty()) {
            if (align == "left") out.align = DisplayWidget::Align::Left;
            else if (align == "center") out.align = DisplayWidget::Align::Center;
            else if (align == "right") out.align = DisplayWidget::Align::Right;
            else { err = where + ".align is invalid"; return false; }
        }
        return optBool(obj, "bold", where, out.bold, err);
    }
    if (type == "bar") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "metric", "label", "orientation", "color"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::Bar;
        std::string metric;
        if (!reqString(obj, "metric", 1, 32, where, metric, err))
            return false;
        if (metric == "hull") out.metric = DisplayWidget::Metric::Hull;
        else if (metric == "shield") out.metric = DisplayWidget::Metric::Shield;
        else if (metric == "fuel") out.metric = DisplayWidget::Metric::Fuel;
        else if (metric == "capacitor") out.metric = DisplayWidget::Metric::Capacitor;
        else if (metric == "power") out.metric = DisplayWidget::Metric::Power;
        else if (metric == "ftl") out.metric = DisplayWidget::Metric::Ftl;
        else if (metric == "worst_system") out.metric = DisplayWidget::Metric::WorstSystem;
        else { err = where + ".metric is invalid"; return false; }
        if (!optString(obj, "label", 1, 40, where, out.label, err))
            return false;
        std::string orient;
        if (!optString(obj, "orientation", 1, 16, where, orient, err))
            return false;
        if (!orient.empty()) {
            if (orient == "horizontal") out.orientation = DisplayWidget::Orientation::Horizontal;
            else if (orient == "vertical") out.orientation = DisplayWidget::Orientation::Vertical;
            else { err = where + ".orientation is invalid"; return false; }
        }
        return optColorRef(obj, "color", where, out.color, err);
    }
    if (type == "alert_banner") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "text_green", "text_yellow", "text_red"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::AlertBanner;
        return optString(obj, "text_green", 1, 60, where, out.textGreen, err) &&
               optString(obj, "text_yellow", 1, 60, where, out.textYellow, err) &&
               optString(obj, "text_red", 1, 60, where, out.textRed, err);
    }
    if (type == "system_list") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "max_rows", "compact"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::SystemList;
        return optInt(obj, "max_rows", 1, 16, where, out.maxRows, err) &&
               optBool(obj, "compact", where, out.compact, err);
    }
    if (type == "shield_ring") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "show_labels", "color"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::ShieldRing;
        return optBool(obj, "show_labels", where, out.showLabels, err) &&
               optColorRef(obj, "color", where, out.color, err);
    }
    if (type == "image") {
        static const std::set<std::string> kKeys = {"type", "x", "y", "w", "h", "file", "opacity", "fit"};
        if (!obj.hasOnlyKeys(kKeys, bad)) { err = where + " has unknown field: " + bad; return false; }
        out.type = DisplayWidget::Type::Image;
        if (!reqString(obj, "file", 5, 104, where, out.file, err))
            return false;
        if (!isValidPngFileName(out.file)) {
            err = where + ".file must be a safe .png filename";
            return false;
        }
        if (!optNumber(obj, "opacity", 0.0, 1.0, where, out.opacity, err))
            return false;
        std::string fit;
        if (!optString(obj, "fit", 1, 16, where, fit, err))
            return false;
        if (!fit.empty()) {
            if (fit == "contain") out.fit = DisplayWidget::Fit::Contain;
            else if (fit == "cover") out.fit = DisplayWidget::Fit::Cover;
            else if (fit == "stretch") out.fit = DisplayWidget::Fit::Stretch;
            else { err = where + ".fit is invalid"; return false; }
        }
        std::vector<uint8_t> pngBytes;
        if (!readFileBytes(joinPath(folder, out.file), kMaxDisplayImageBytes, pngBytes, err))
            return false;
        if (!decodePngBytes(pngBytes, out.decoded, err))
            return false;
        return true;
    }

    err = where + ".type is unknown: " + type;
    return false;
}

// -----------------------------------------------------------------------------
// Global registry
// -----------------------------------------------------------------------------

std::mutex g_registryLock;
std::map<std::string, DisplayPack> g_registry;

// -----------------------------------------------------------------------------
// Pure C++17 software RGBA8888 rendering helpers
// -----------------------------------------------------------------------------

struct Rgba
{
    uint8_t r = 0;
    uint8_t g = 0;
    uint8_t b = 0;
    uint8_t a = 255;
};

inline uint32_t packRgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
}

inline Rgba fromRgb(DisplayRgb c, uint8_t a = 255) { return {c.r, c.g, c.b, a}; }

inline DisplayRgb resolveColor(const DisplayColorRef& ref, const DisplayPalette& pal, DisplayRgb fallback)
{
    switch (ref.slot) {
    case DisplayColorRef::Slot::Bg: return pal.bg;
    case DisplayColorRef::Slot::Primary: return pal.primary;
    case DisplayColorRef::Slot::Accent: return pal.accent;
    case DisplayColorRef::Slot::Warn: return pal.warn;
    case DisplayColorRef::Slot::Crit: return pal.crit;
    case DisplayColorRef::Slot::Text: return pal.text;
    case DisplayColorRef::Slot::Literal: return ref.literal;
    case DisplayColorRef::Slot::None: break;
    }
    return fallback;
}

inline void blendPixel(uint32_t* buf, int w, int h, int x, int y, Rgba src, float alphaScale = 1.0f)
{
    if (x < 0 || y < 0 || x >= w || y >= h)
        return;
    const float sa = std::clamp((src.a / 255.0f) * alphaScale, 0.0f, 1.0f);
    if (sa <= 0.0f)
        return;
    uint32_t& dstPx = buf[size_t(y) * size_t(w) + size_t(x)];
    if (sa >= 0.999f) {
        dstPx = packRgba(src.r, src.g, src.b, 255);
        return;
    }
    const float dr = float(dstPx & 0xFFu);
    const float dg = float((dstPx >> 8) & 0xFFu);
    const float db = float((dstPx >> 16) & 0xFFu);
    const float da = float((dstPx >> 24) & 0xFFu) / 255.0f;
    const float outA = sa + da * (1.0f - sa);
    if (outA <= 0.0f) {
        dstPx = 0;
        return;
    }
    const float inv = 1.0f / outA;
    const uint8_t r = uint8_t(std::clamp((src.r * sa + dr * da * (1.0f - sa)) * inv, 0.0f, 255.0f));
    const uint8_t g = uint8_t(std::clamp((src.g * sa + dg * da * (1.0f - sa)) * inv, 0.0f, 255.0f));
    const uint8_t b = uint8_t(std::clamp((src.b * sa + db * da * (1.0f - sa)) * inv, 0.0f, 255.0f));
    const uint8_t a = uint8_t(std::clamp(outA * 255.0f, 0.0f, 255.0f));
    dstPx = packRgba(r, g, b, a);
}

void drawFilledRoundedRect(uint32_t* buf, int cw, int ch, float x, float y, float w, float h, float radius, Rgba color)
{
    if (w <= 0.0f || h <= 0.0f || color.a == 0)
        return;
    const float r = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
    const int x0 = std::max(0, int(std::floor(x)));
    const int y0 = std::max(0, int(std::floor(y)));
    const int x1 = std::min(cw, int(std::ceil(x + w)));
    const int y1 = std::min(ch, int(std::ceil(y + h)));
    for (int py = y0; py < y1; ++py) {
        const float fy = py + 0.5f;
        for (int px = x0; px < x1; ++px) {
            const float fx = px + 0.5f;
            if (r > 0.0f) {
                const float cx = std::clamp(fx, x + r, x + w - r);
                const float cy = std::clamp(fy, y + r, y + h - r);
                const float dx = fx - cx;
                const float dy = fy - cy;
                const float dist = std::sqrt(dx * dx + dy * dy);
                if (dist > r + 0.5f)
                    continue;
                const float cov = std::clamp(r + 0.5f - dist, 0.0f, 1.0f);
                blendPixel(buf, cw, ch, px, py, color, cov);
            } else {
                blendPixel(buf, cw, ch, px, py, color, 1.0f);
            }
        }
    }
}

void drawRoundedRectBorder(uint32_t* buf, int cw, int ch, float x, float y, float w, float h, float radius, float thickness, Rgba color)
{
    if (w <= 0.0f || h <= 0.0f || thickness <= 0.0f || color.a == 0)
        return;
    const float r = std::clamp(radius, 0.0f, std::min(w, h) * 0.5f);
    const int x0 = std::max(0, int(std::floor(x)));
    const int y0 = std::max(0, int(std::floor(y)));
    const int x1 = std::min(cw, int(std::ceil(x + w)));
    const int y1 = std::min(ch, int(std::ceil(y + h)));
    const float halfW = w * 0.5f;
    const float halfH = h * 0.5f;
    const float mx = x + halfW;
    const float my = y + halfH;
    for (int py = y0; py < y1; ++py) {
        const float fy = py + 0.5f;
        for (int px = x0; px < x1; ++px) {
            const float fx = px + 0.5f;
            const float qx = std::fabs(fx - mx) - (halfW - r);
            const float qy = std::fabs(fy - my) - (halfH - r);
            const float ox = std::max(qx, 0.0f);
            const float oy = std::max(qy, 0.0f);
            const float sdf = std::sqrt(ox * ox + oy * oy) + std::min(std::max(qx, qy), 0.0f) - r;
            if (sdf <= 0.5f && sdf >= -thickness - 0.5f) {
                const float cov = std::clamp(std::min(0.5f - sdf, sdf + thickness + 0.5f), 0.0f, 1.0f);
                blendPixel(buf, cw, ch, px, py, color, cov);
            }
        }
    }
}

// Compact 5x7 ASCII bitmap font (ASCII 32..95; lowercase folds to uppercase cleanly with crisp readability).
// Each glyph has 7 rows, low 5 bits represent columns (bit 4 = leftmost).
const uint8_t* glyph5x7(char c)
{
    if (c >= 'a' && c <= 'z')
        c = char(c - 'a' + 'A');
    static constexpr uint8_t kSpace[7] = {0, 0, 0, 0, 0, 0, 0};
    static constexpr uint8_t kGlyphs[64][7] = {
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}, // ' ' 32
        {0x04, 0x04, 0x04, 0x04, 0x04, 0x00, 0x04}, // '!' 33
        {0x0A, 0x0A, 0x00, 0x00, 0x00, 0x00, 0x00}, // '"' 34
        {0x0A, 0x0A, 0x1F, 0x0A, 0x1F, 0x0A, 0x0A}, // '#' 35
        {0x04, 0x0F, 0x14, 0x0E, 0x05, 0x1E, 0x04}, // '$' 36
        {0x18, 0x19, 0x02, 0x04, 0x08, 0x13, 0x03}, // '%' 37
        {0x0C, 0x12, 0x14, 0x08, 0x15, 0x12, 0x0D}, // '&' 38
        {0x04, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00}, // '\'' 39
        {0x02, 0x04, 0x08, 0x08, 0x08, 0x04, 0x02}, // '(' 40
        {0x08, 0x04, 0x02, 0x02, 0x02, 0x04, 0x08}, // ')' 41
        {0x00, 0x04, 0x15, 0x0E, 0x15, 0x04, 0x00}, // '*' 42
        {0x00, 0x04, 0x04, 0x1F, 0x04, 0x04, 0x00}, // '+' 43
        {0x00, 0x00, 0x00, 0x00, 0x04, 0x04, 0x08}, // ',' 44
        {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}, // '-' 45
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x0C}, // '.' 46
        {0x01, 0x02, 0x02, 0x04, 0x08, 0x08, 0x10}, // '/' 47
        {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}, // '0' 48
        {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}, // '1' 49
        {0x0E, 0x11, 0x01, 0x06, 0x08, 0x10, 0x1F}, // '2' 50
        {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}, // '3' 51
        {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}, // '4' 52
        {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}, // '5' 53
        {0x06, 0x08, 0x10, 0x1E, 0x11, 0x11, 0x0E}, // '6' 54
        {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}, // '7' 55
        {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}, // '8' 56
        {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x02, 0x0C}, // '9' 57
        {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x0C, 0x00}, // ':' 58
        {0x00, 0x0C, 0x0C, 0x00, 0x0C, 0x04, 0x08}, // ';' 59
        {0x02, 0x04, 0x08, 0x10, 0x08, 0x04, 0x02}, // '<' 60
        {0x00, 0x00, 0x1F, 0x00, 0x1F, 0x00, 0x00}, // '=' 61
        {0x08, 0x04, 0x02, 0x01, 0x02, 0x04, 0x08}, // '>' 62
        {0x0E, 0x11, 0x01, 0x02, 0x04, 0x00, 0x04}, // '?' 63
        {0x0E, 0x11, 0x17, 0x15, 0x17, 0x10, 0x0E}, // '@' 64
        {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // 'A' 65
        {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}, // 'B' 66
        {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}, // 'C' 67
        {0x1C, 0x12, 0x11, 0x11, 0x11, 0x12, 0x1C}, // 'D' 68
        {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}, // 'E' 69
        {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}, // 'F' 70
        {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0E}, // 'G' 71
        {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}, // 'H' 72
        {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}, // 'I' 73
        {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}, // 'J' 74
        {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}, // 'K' 75
        {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}, // 'L' 76
        {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}, // 'M' 77
        {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}, // 'N' 78
        {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, // 'O' 79
        {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}, // 'P' 80
        {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}, // 'Q' 81
        {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}, // 'R' 82
        {0x0E, 0x11, 0x10, 0x0E, 0x01, 0x11, 0x0E}, // 'S' 83
        {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}, // 'T' 84
        {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}, // 'U' 85
        {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}, // 'V' 86
        {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}, // 'W' 87
        {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}, // 'X' 88
        {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}, // 'Y' 89
        {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}, // 'Z' 90
        {0x0E, 0x08, 0x08, 0x08, 0x08, 0x08, 0x0E}, // '[' 91
        {0x10, 0x08, 0x08, 0x04, 0x02, 0x02, 0x01}, // '\\' 92
        {0x0E, 0x02, 0x02, 0x02, 0x02, 0x02, 0x0E}, // ']' 93
        {0x04, 0x0A, 0x11, 0x00, 0x00, 0x00, 0x00}, // '^' 94
        {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}, // '_' 95
    };
    if (c < 32 || c > 95)
        return kSpace;
    return kGlyphs[int(c) - 32];
}

void drawText(uint32_t* buf,
              int cw,
              int ch,
              const std::string& text,
              float rx,
              float ry,
              float rw,
              float rh,
              float pxHeight,
              DisplayWidget::Align align,
              bool bold,
              Rgba color)
{
    if (text.empty() || rw <= 0.0f || rh <= 0.0f)
        return;
    const int scale = std::max(1, int(std::lround(pxHeight / 7.0f)));
    const int glyphW = 5 * scale;
    const int stepX = 6 * scale + (bold ? 1 : 0);
    const int totalW = int(text.size()) * stepX - scale;
    const int totalH = 7 * scale;

    int startX = int(std::lround(rx));
    if (align == DisplayWidget::Align::Center)
        startX = int(std::lround(rx + (rw - float(totalW)) * 0.5f));
    else if (align == DisplayWidget::Align::Right)
        startX = int(std::lround(rx + rw - float(totalW)));
    const int startY = int(std::lround(ry + (rh - float(totalH)) * 0.5f));

    const int clipX0 = std::max(0, int(std::floor(rx)));
    const int clipY0 = std::max(0, int(std::floor(ry)));
    const int clipX1 = std::min(cw, int(std::ceil(rx + rw)));
    const int clipY1 = std::min(ch, int(std::ceil(ry + rh)));

    for (size_t i = 0; i < text.size(); ++i) {
        const uint8_t* rows = glyph5x7(text[i]);
        const int gx = startX + int(i) * stepX;
        if (gx + glyphW + (bold ? 1 : 0) <= clipX0 || gx >= clipX1)
            continue;
        for (int row = 0; row < 7; ++row) {
            const uint8_t bits = rows[row];
            if (!bits)
                continue;
            for (int col = 0; col < 5; ++col) {
                if (!(bits & (1u << (4 - col))))
                    continue;
                for (int sy = 0; sy < scale; ++sy) {
                    const int py = startY + row * scale + sy;
                    if (py < clipY0 || py >= clipY1)
                        continue;
                    const int extra = bold ? 1 : 0;
                    for (int sx = 0; sx < scale + extra; ++sx) {
                        const int px = gx + col * scale + sx;
                        if (px >= clipX0 && px < clipX1)
                            blendPixel(buf, cw, ch, px, py, color, 1.0f);
                    }
                }
            }
        }
    }
}

void replaceAll(std::string& s, const std::string& from, const std::string& to)
{
    if (from.empty())
        return;
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
}

float shieldAverage(const OsmShipState& ship)
{
    float sum = 0.0f;
    for (int i = 0; i < 6; ++i)
        sum += std::clamp(ship.shields[i], 0.0f, 1.0f);
    return sum / 6.0f;
}

bool hasApi11ShipFields(const OsmShipState& ship)
{
    return ship.size >= offsetof(OsmShipState, target_id);
}

std::string pctText(bool valid, float share)
{
    if (!valid)
        return "--%";
    const int p = int(std::lround(std::clamp(share, 0.0f, 1.0f) * 100.0f));
    return std::to_string(p) + "%";
}

std::string formatTelemetry(std::string text, const OsmShipState& ship)
{
    const bool hasHull = (ship.has & OSM_HAS_STRUCTURE) != 0;
    const bool hasShield = (ship.has & OSM_HAS_SHIELDS) != 0;
    const bool hasFuel = (ship.has & OSM_HAS_FUEL) != 0;
    const bool hasCap = (ship.has & OSM_HAS_CAPACITOR) != 0;
    const bool hasOn = (ship.has & OSM_HAS_ON) != 0;
    const bool hasAlert = (ship.has & OSM_HAS_ALERT) != 0;
    const bool hasFtl = hasApi11ShipFields(ship) && (ship.has & OSM_HAS_FTL) != 0;

    std::string alertStr = "GREEN";
    if (hasAlert) {
        if (ship.alert == OSM_RED) alertStr = "RED";
        else if (ship.alert == OSM_YELLOW) alertStr = "YELLOW";
    }

    std::string ftlStr = "OFF";
    if (hasFtl) {
        switch (ship.ftl_state) {
        case OSM_FTL_CHARGING: ftlStr = "CHARGING " + pctText(true, ship.ftl_charge); break;
        case OSM_FTL_READY: ftlStr = "READY"; break;
        case OSM_FTL_ENGAGED: ftlStr = "ENGAGED"; break;
        case OSM_FTL_COOLING: ftlStr = "COOLING"; break;
        default: ftlStr = "OFF"; break;
        }
    }

    std::string powerStr = "N/A";
    if (hasOn) {
        if (ship.on & OSM_POWER_PLANT) powerStr = "ON";
        else if (ship.fitted & OSM_POWER_PLANT) powerStr = "OFF";
    }

    replaceAll(text, "{hull_pct}", pctText(hasHull, ship.structure));
    replaceAll(text, "{shield_pct}", pctText(hasShield, shieldAverage(ship)));
    replaceAll(text, "{alert}", alertStr);
    replaceAll(text, "{ftl}", ftlStr);
    replaceAll(text, "{power}", powerStr);
    replaceAll(text, "{fuel}", pctText(hasFuel, ship.fuel));
    replaceAll(text, "{capacitor}", pctText(hasCap, ship.capacitor));
    return text;
}

float metricValue(DisplayWidget::Metric m, const OsmShipState& ship)
{
    switch (m) {
    case DisplayWidget::Metric::Hull:
        return (ship.has & OSM_HAS_STRUCTURE) ? std::clamp(ship.structure, 0.0f, 1.0f) : 0.0f;
    case DisplayWidget::Metric::Shield:
        return (ship.has & OSM_HAS_SHIELDS) ? shieldAverage(ship) : 0.0f;
    case DisplayWidget::Metric::Fuel:
        return (ship.has & OSM_HAS_FUEL) ? std::clamp(ship.fuel, 0.0f, 1.0f) : 0.0f;
    case DisplayWidget::Metric::Capacitor:
        return (ship.has & OSM_HAS_CAPACITOR) ? std::clamp(ship.capacitor, 0.0f, 1.0f) : 0.0f;
    case DisplayWidget::Metric::Power:
        return ((ship.has & OSM_HAS_ON) && (ship.on & OSM_POWER_PLANT)) ? 1.0f : 0.0f;
    case DisplayWidget::Metric::Ftl:
        return (hasApi11ShipFields(ship) && (ship.has & OSM_HAS_FTL)) ? std::clamp(ship.ftl_charge, 0.0f, 1.0f) : 0.0f;
    case DisplayWidget::Metric::WorstSystem:
        return (ship.has & OSM_HAS_WORST_SYSTEM) ? std::clamp(ship.worst_system, 0.0f, 1.0f) : 0.0f;
    }
    return 0.0f;
}

DisplayRgb thresholdColor(float v, const DisplayPalette& pal, DisplayRgb okColor)
{
    if (v < 0.25f)
        return pal.crit;
    if (v < 0.50f)
        return pal.warn;
    return okColor;
}

const char* systemKindName(uint32_t kind)
{
    switch (kind) {
    case OSM_SYSTEM_CONSOLE: return "CONSOLE";
    case OSM_SYSTEM_FUEL: return "FUEL";
    case OSM_SYSTEM_DRIVE: return "DRIVE";
    case OSM_SYSTEM_HOLD: return "HOLD";
    case OSM_SYSTEM_HULL: return "HULL";
    case OSM_SYSTEM_VEHICLE_LAUNCH: return "LAUNCH";
    case OSM_SYSTEM_LIFE_SUPPORT: return "LIFESUP";
    case OSM_SYSTEM_POWER_PLANT: return "POWER";
    case OSM_SYSTEM_SENSORS: return "SENSORS";
    case OSM_SYSTEM_SHIELDS: return "SHIELDS";
    case OSM_SYSTEM_SURGERY: return "SURGERY";
    case OSM_SYSTEM_TRANSPORTER: return "TRANSP";
    case OSM_SYSTEM_TURRET: return "TURRET";
    case OSM_SYSTEM_WEAPON: return "WEAPON";
    case OSM_SYSTEM_FTL: return "FTL";
    case OSM_SYSTEM_CAPACITOR: return "CAPAC";
    case OSM_SYSTEM_VEHICLE_LANDING: return "LANDING";
    default: return "SYSTEM";
    }
}

void drawImageWidget(uint32_t* buf, int cw, int ch, const DisplayWidget& wd, float rx, float ry, float rw, float rh)
{
    const DisplayImage& img = wd.decoded;
    if (img.w == 0 || img.h == 0 || img.w > kMaxDisplayImageDim || img.h > kMaxDisplayImageDim)
        return;
    if (img.rgba.size() != size_t(img.w) * size_t(img.h) * 4u)
        return;
    if (rw <= 0.0f || rh <= 0.0f || wd.opacity <= 0.0f)
        return;

    float dstX = rx, dstY = ry, dstW = rw, dstH = rh;
    float srcX0 = 0.0f, srcY0 = 0.0f, srcW = float(img.w), srcH = float(img.h);
    const float srcAspect = srcW / srcH;
    const float dstAspect = rw / rh;

    if (wd.fit == DisplayWidget::Fit::Contain) {
        if (srcAspect > dstAspect) {
            dstH = rw / srcAspect;
            dstY = ry + (rh - dstH) * 0.5f;
        } else {
            dstW = rh * srcAspect;
            dstX = rx + (rw - dstW) * 0.5f;
        }
    } else if (wd.fit == DisplayWidget::Fit::Cover) {
        if (srcAspect > dstAspect) {
            srcW = srcH * dstAspect;
            srcX0 = (float(img.w) - srcW) * 0.5f;
        } else {
            srcH = srcW / dstAspect;
            srcY0 = (float(img.h) - srcH) * 0.5f;
        }
    }

    const int x0 = std::max(0, int(std::floor(dstX)));
    const int y0 = std::max(0, int(std::floor(dstY)));
    const int x1 = std::min(cw, int(std::ceil(dstX + dstW)));
    const int y1 = std::min(ch, int(std::ceil(dstY + dstH)));
    const float op = std::clamp(wd.opacity, 0.0f, 1.0f);

    for (int py = y0; py < y1; ++py) {
        const float v = std::clamp((py + 0.5f - dstY) / dstH, 0.0f, 1.0f);
        const int sy = std::clamp(int(srcY0 + v * srcH), 0, int(img.h) - 1);
        for (int px = x0; px < x1; ++px) {
            const float u = std::clamp((px + 0.5f - dstX) / dstW, 0.0f, 1.0f);
            const int sx = std::clamp(int(srcX0 + u * srcW), 0, int(img.w) - 1);
            const size_t off = (size_t(sy) * size_t(img.w) + size_t(sx)) * 4u;
            const Rgba c{img.rgba[off], img.rgba[off + 1], img.rgba[off + 2], img.rgba[off + 3]};
            blendPixel(buf, cw, ch, px, py, c, op);
        }
    }
}

void drawShieldRingWidget(uint32_t* buf,
                          int cw,
                          int ch,
                          const DisplayWidget& wd,
                          const DisplayPalette& pal,
                          const OsmShipState& ship,
                          float rx,
                          float ry,
                          float rw,
                          float rh)
{
    const float cx = rx + rw * 0.5f;
    const float cy = ry + rh * 0.5f;
    const float minSide = std::min(rw, rh);
    if (minSide < 8.0f)
        return;

    const float outerR = minSide * 0.44f;
    const float innerR = minSide * 0.28f;
    const DisplayRgb okColor = resolveColor(wd.color, pal, pal.primary);
    const bool hasShields = (ship.has & OSM_HAS_SHIELDS) != 0;

    // 0: FRONT (top), 1: BACK (bottom), 2: LEFT, 3: RIGHT
    const float charges[4] = {
        hasShields ? std::clamp(ship.shields[OSM_FRONT - 1], 0.0f, 1.0f) : 0.0f,
        hasShields ? std::clamp(ship.shields[OSM_BACK - 1], 0.0f, 1.0f) : 0.0f,
        hasShields ? std::clamp(ship.shields[OSM_LEFT - 1], 0.0f, 1.0f) : 0.0f,
        hasShields ? std::clamp(ship.shields[OSM_RIGHT - 1], 0.0f, 1.0f) : 0.0f,
    };

    const int x0 = std::max(0, int(std::floor(cx - outerR - 1.0f)));
    const int y0 = std::max(0, int(std::floor(cy - outerR - 1.0f)));
    const int x1 = std::min(cw, int(std::ceil(cx + outerR + 1.0f)));
    const int y1 = std::min(ch, int(std::ceil(cy + outerR + 1.0f)));

    constexpr float kGapRad = 0.10f;
    constexpr float kPi4 = 0.7853981633974483f;
    constexpr float kPi34 = 2.356194490192345f;

    for (int py = y0; py < y1; ++py) {
        const float dy = py + 0.5f - cy;
        for (int px = x0; px < x1; ++px) {
            const float dx = px + 0.5f - cx;
            const float dist = std::sqrt(dx * dx + dy * dy);
            if (dist < innerR || dist > outerR)
                continue;
            const float ang = std::atan2(dy, dx); // -pi..pi, -pi/2 is up (FRONT)
            int quad = -1;
            if (ang >= -kPi34 + kGapRad && ang <= -kPi4 - kGapRad) quad = 0;       // front/top
            else if (ang >= kPi4 + kGapRad && ang <= kPi34 - kGapRad) quad = 1;    // back/bottom
            else if (ang <= -kPi34 - kGapRad || ang >= kPi34 + kGapRad) quad = 2;  // left
            else if (ang >= -kPi4 + kGapRad && ang <= kPi4 - kGapRad) quad = 3;    // right
            if (quad < 0)
                continue;

            const float qv = charges[quad];
            const DisplayRgb baseRgb = qv <= 0.01f ? pal.accent : thresholdColor(qv, pal, okColor);
            const uint8_t alpha = qv <= 0.01f ? 55 : uint8_t(110 + qv * 145.0f);
            blendPixel(buf, cw, ch, px, py, fromRgb(baseRgb, alpha), 1.0f);
        }
    }

    // Small center ship diamond marker.
    const float markerR = std::max(2.0f, minSide * 0.08f);
    drawFilledRoundedRect(buf, cw, ch, cx - markerR, cy - markerR, markerR * 2.0f, markerR * 2.0f, markerR * 0.5f, fromRgb(pal.accent, 210));

    if (wd.showLabels) {
        const float lp = std::max(7.0f, minSide * 0.11f);
        drawText(buf, cw, ch, "F", cx - lp, ry + 1.0f, lp * 2.0f, lp, lp, DisplayWidget::Align::Center, true, fromRgb(pal.text));
        drawText(buf, cw, ch, "B", cx - lp, ry + rh - lp - 1.0f, lp * 2.0f, lp, lp, DisplayWidget::Align::Center, true, fromRgb(pal.text));
        drawText(buf, cw, ch, "L", rx + 1.0f, cy - lp * 0.5f, lp * 1.5f, lp, lp, DisplayWidget::Align::Left, true, fromRgb(pal.text));
        drawText(buf, cw, ch, "R", rx + rw - lp * 1.5f - 1.0f, cy - lp * 0.5f, lp * 1.5f, lp, lp, DisplayWidget::Align::Right, true, fromRgb(pal.text));
    }
}

} // namespace

void setDisplayPackImageDecoder(DisplayImageDecodeFn fn)
{
    std::lock_guard<std::mutex> lock(g_decoderLock);
    g_customDecoder = fn;
}

bool loadDisplayPack(const std::string& folder, const std::string& packId, DisplayPack& out, std::string& err)
{
    err.clear();
    if (!isValidPackId(packId) || isReservedDisplayPackId(packId)) {
        err = "invalid or reserved display pack id: " + packId;
        return false;
    }

    std::vector<uint8_t> raw;
    if (!readFileBytes(joinPath(folder, "displays.json"), kMaxDisplaysJsonBytes, raw, err))
        return false;

    const std::string json(raw.begin(), raw.end());
    JsonValue root;
    JsonParser parser(json);
    if (!parser.parse(root, err))
        return false;

    static const std::set<std::string> kRootKeys = {"displays"};
    std::string bad;
    if (root.kind != JsonValue::Kind::Object || !root.hasOnlyKeys(kRootKeys, bad)) {
        err = bad.empty() ? "displays.json root must be an object" : ("displays.json has unknown field: " + bad);
        return false;
    }

    const JsonValue* displaysVal = root.find("displays");
    if (!displaysVal || displaysVal->kind != JsonValue::Kind::Array ||
        displaysVal->arr.empty() || displaysVal->arr.size() > 32) {
        err = "displays must be an array of 1..32 items";
        return false;
    }

    DisplayPack parsed;
    parsed.id = packId;
    parsed.displays.reserve(displaysVal->arr.size());
    std::set<std::string> seenKinds;

    for (size_t i = 0; i < displaysVal->arr.size(); ++i) {
        const std::string where = "displays[" + std::to_string(i) + "]";
        const JsonValue& dobj = displaysVal->arr[i];
        static const std::set<std::string> kDispKeys = {"kind", "name", "hologram", "background", "looks", "widgets", "projection"};
        if (dobj.kind != JsonValue::Kind::Object || !dobj.hasOnlyKeys(kDispKeys, bad)) {
            err = bad.empty() ? (where + " must be an object") : (where + " has unknown field: " + bad);
            return false;
        }

        DisplayDef def;
        if (!reqString(dobj, "kind", 1, 32, where, def.kind, err))
            return false;
        if (!isValidDisplayKind(def.kind)) {
            err = where + ".kind must match ^[a-z][a-z0-9_]{0,31}$";
            return false;
        }
        if (!seenKinds.insert(def.kind).second) {
            err = where + ".kind is duplicated: " + def.kind;
            return false;
        }
        if (!reqString(dobj, "name", 1, 60, where, def.name, err))
            return false;
        if (!reqBool(dobj, "hologram", where, def.hologram, err))
            return false;
        if (!reqHex(dobj, "background", where, def.background, err))
            return false;

        const JsonValue* looksVal = dobj.find("looks");
        if (!looksVal || looksVal->kind != JsonValue::Kind::Array ||
            looksVal->arr.empty() || looksVal->arr.size() > 16) {
            err = where + ".looks must be an array of 1..16 items";
            return false;
        }
        def.looks.reserve(looksVal->arr.size());
        for (size_t li = 0; li < looksVal->arr.size(); ++li) {
            DisplayLook look;
            if (!parseLook(looksVal->arr[li], where + ".looks[" + std::to_string(li) + "]", look, err))
                return false;
            def.looks.push_back(std::move(look));
        }

        const JsonValue* widgetsVal = dobj.find("widgets");
        if (!widgetsVal || widgetsVal->kind != JsonValue::Kind::Array ||
            widgetsVal->arr.empty() || widgetsVal->arr.size() > 64) {
            err = where + ".widgets must be an array of 1..64 items";
            return false;
        }
        def.widgets.reserve(widgetsVal->arr.size());
        for (size_t wi = 0; wi < widgetsVal->arr.size(); ++wi) {
            DisplayWidget wd;
            if (!parseWidget(widgetsVal->arr[wi], folder, where + ".widgets[" + std::to_string(wi) + "]", wd, err))
                return false;
            def.widgets.push_back(std::move(wd));
        }

        const JsonValue* projVal = dobj.find("projection");
        if (projVal) {
            static const std::set<std::string> kProjKeys = {"height_ft", "spin_dps", "opacity", "tilt_deg"};
            if (projVal->kind != JsonValue::Kind::Object || !projVal->hasOnlyKeys(kProjKeys, bad)) {
                err = bad.empty() ? (where + ".projection must be an object") : (where + ".projection has unknown field: " + bad);
                return false;
            }
            if (!optNumber(*projVal, "height_ft", 0.1, 50.0, where + ".projection", def.projection.heightFt, err) ||
                !optNumber(*projVal, "spin_dps", -360.0, 360.0, where + ".projection", def.projection.spinDps, err) ||
                !optNumber(*projVal, "opacity", 0.05, 1.0, where + ".projection", def.projection.opacity, err) ||
                !optNumber(*projVal, "tilt_deg", -89.0, 89.0, where + ".projection", def.projection.tiltDeg, err))
                return false;
            def.hasProjection = true;
        }

        parsed.displays.push_back(std::move(def));
    }

    out = std::move(parsed);
    return true;
}

void registerDisplayPack(DisplayPack pack)
{
    if (pack.id.empty())
        return;
    std::lock_guard<std::mutex> lock(g_registryLock);
    g_registry[pack.id] = std::move(pack);
}

void clearDisplayPacks()
{
    std::lock_guard<std::mutex> lock(g_registryLock);
    g_registry.clear();
}

bool resolveDisplayPackKind(const std::string& packId, const std::string& kind, const DisplayDef*& out)
{
    out = nullptr;
    std::lock_guard<std::mutex> lock(g_registryLock);
    auto it = g_registry.find(packId);
    if (it == g_registry.end())
        return false;
    for (const DisplayDef& def : it->second.displays) {
        if (def.kind == kind) {
            out = &def;
            return true;
        }
    }
    return false;
}

bool isDisplayPackHologram(const DisplayDef& def)
{
    return def.hologram;
}

void renderDisplayPackFrame(const DisplayDef& def,
                            int lookIndex,
                            bool highContrast,
                            const OsmShipState& ship,
                            const OsmSystem* systems,
                            int sysCount,
                            uint32_t* rgbaOut,
                            int w,
                            int h)
{
    if (!rgbaOut || w <= 0 || h <= 0)
        return;

    const DisplayLook* chosen = nullptr;
    for (const DisplayLook& l : def.looks) {
        if (l.id == lookIndex) {
            chosen = &l;
            break;
        }
    }
    if (!chosen && !def.looks.empty()) {
        if (lookIndex >= 0 && size_t(lookIndex) < def.looks.size())
            chosen = &def.looks[size_t(lookIndex)];
        else
            chosen = &def.looks[0];
    }

    DisplayPalette pal{};
    pal.bg = def.background;
    pal.primary = {64, 200, 255};
    pal.accent = {120, 160, 200};
    pal.warn = {255, 200, 50};
    pal.crit = {255, 70, 70};
    pal.text = {235, 245, 255};
    if (chosen) {
        pal = (highContrast && chosen->hasHighContrast) ? chosen->h : chosen->normal;
    }

    const uint8_t bgAlpha = def.hologram
        ? uint8_t(std::clamp(def.hasProjection ? def.projection.opacity : 0.85f, 0.05f, 1.0f) * 255.0f)
        : uint8_t(255);
    const uint32_t bgPx = packRgba(pal.bg.r, pal.bg.g, pal.bg.b, bgAlpha);
    const size_t totalPx = size_t(w) * size_t(h);
    std::fill_n(rgbaOut, totalPx, bgPx);

    for (const DisplayWidget& wd : def.widgets) {
        const float rx = wd.x * float(w);
        const float ry = wd.y * float(h);
        const float rw = wd.w * float(w);
        const float rh = wd.h * float(h);

        switch (wd.type) {
        case DisplayWidget::Type::Rect: {
            const float rad = wd.radius * std::min(rw, rh);
            if (wd.fill.slot != DisplayColorRef::Slot::None) {
                const DisplayRgb c = resolveColor(wd.fill, pal, pal.bg);
                drawFilledRoundedRect(rgbaOut, w, h, rx, ry, rw, rh, rad, fromRgb(c));
            }
            if (wd.border.slot != DisplayColorRef::Slot::None) {
                const DisplayRgb c = resolveColor(wd.border, pal, pal.primary);
                drawRoundedRectBorder(rgbaOut, w, h, rx, ry, rw, rh, rad, std::max(1.0f, float(std::min(w, h)) * 0.01f), fromRgb(c));
            }
            break;
        }
        case DisplayWidget::Type::Label: {
            const std::string line = formatTelemetry(wd.text, ship);
            const DisplayRgb c = resolveColor(wd.color, pal, pal.text);
            const float pxSize = wd.size > 0.0f ? (wd.size * float(h)) : std::max(7.0f, rh * 0.65f);
            drawText(rgbaOut, w, h, line, rx, ry, rw, rh, pxSize, wd.align, wd.bold, fromRgb(c));
            break;
        }
        case DisplayWidget::Type::Bar: {
            const float val = metricValue(wd.metric, ship);
            const DisplayRgb okColor = resolveColor(wd.color, pal, pal.primary);
            const DisplayRgb fillColor = wd.color.slot != DisplayColorRef::Slot::None ? okColor : thresholdColor(val, pal, okColor);
            drawFilledRoundedRect(rgbaOut, w, h, rx, ry, rw, rh, 2.0f, fromRgb(pal.bg));
            drawRoundedRectBorder(rgbaOut, w, h, rx, ry, rw, rh, 2.0f, 1.0f, fromRgb(pal.accent, 180));
            const float pad = 2.0f;
            const float innerW = std::max(0.0f, rw - pad * 2.0f);
            const float innerH = std::max(0.0f, rh - pad * 2.0f);
            if (wd.orientation == DisplayWidget::Orientation::Vertical) {
                const float fillH = innerH * val;
                drawFilledRoundedRect(rgbaOut, w, h, rx + pad, ry + pad + (innerH - fillH), innerW, fillH, 1.0f, fromRgb(fillColor));
            } else {
                const float fillW = innerW * val;
                drawFilledRoundedRect(rgbaOut, w, h, rx + pad, ry + pad, fillW, innerH, 1.0f, fromRgb(fillColor));
            }
            if (!wd.label.empty()) {
                drawText(rgbaOut, w, h, wd.label, rx + 3.0f, ry, std::max(0.0f, rw - 6.0f), rh, std::max(7.0f, rh * 0.5f),
                         DisplayWidget::Align::Left, true, fromRgb(pal.text));
            }
            break;
        }
        case DisplayWidget::Type::AlertBanner: {
            DisplayRgb bannerRgb = pal.primary;
            std::string msg = wd.textGreen.empty() ? "CONDITION GREEN" : wd.textGreen;
            if (ship.has & OSM_HAS_ALERT) {
                if (ship.alert == OSM_RED) {
                    bannerRgb = pal.crit;
                    msg = wd.textRed.empty() ? "RED ALERT" : wd.textRed;
                } else if (ship.alert == OSM_YELLOW) {
                    bannerRgb = pal.warn;
                    msg = wd.textYellow.empty() ? "YELLOW ALERT" : wd.textYellow;
                }
            }
            drawFilledRoundedRect(rgbaOut, w, h, rx, ry, rw, rh, std::min(rw, rh) * 0.12f, fromRgb(bannerRgb));
            drawText(rgbaOut, w, h, msg, rx + 2.0f, ry, std::max(0.0f, rw - 4.0f), rh, std::max(7.0f, rh * 0.55f),
                     DisplayWidget::Align::Center, true, fromRgb(pal.bg));
            break;
        }
        case DisplayWidget::Type::SystemList: {
            if (!systems || sysCount <= 0)
                break;
            const int rows = std::min(sysCount, std::max(1, wd.maxRows));
            const float rowH = rh / float(rows);
            for (int i = 0; i < rows; ++i) {
                const float y = ry + float(i) * rowH;
                const float left = std::clamp(systems[i].left, 0.0f, 1.0f);
                const DisplayRgb c = thresholdColor(left, pal, pal.primary);
                const char* name = systemKindName(systems[i].kind);
                const float nameW = rw * (wd.compact ? 0.48f : 0.36f);
                const float pctW = wd.compact ? 0.0f : (rw * 0.18f);
                const float barX = rx + nameW + 2.0f;
                const float barW = std::max(0.0f, rw - nameW - pctW - 4.0f);
                const float barH = std::max(2.0f, rowH * 0.55f);
                const float barY = y + (rowH - barH) * 0.5f;

                drawText(rgbaOut, w, h, name, rx, y, nameW, rowH, std::max(7.0f, rowH * 0.6f),
                         DisplayWidget::Align::Left, false, fromRgb(pal.text));
                drawRoundedRectBorder(rgbaOut, w, h, barX, barY, barW, barH, 1.0f, 1.0f, fromRgb(pal.accent, 140));
                drawFilledRoundedRect(rgbaOut, w, h, barX + 1.0f, barY + 1.0f, std::max(0.0f, (barW - 2.0f) * left),
                                      std::max(0.0f, barH - 2.0f), 1.0f, fromRgb(c));
                if (!wd.compact) {
                    drawText(rgbaOut, w, h, pctText(true, left), rx + rw - pctW, y, pctW, rowH, std::max(7.0f, rowH * 0.6f),
                             DisplayWidget::Align::Right, false, fromRgb(c));
                }
            }
            break;
        }
        case DisplayWidget::Type::ShieldRing: {
            drawShieldRingWidget(rgbaOut, w, h, wd, pal, ship, rx, ry, rw, rh);
            break;
        }
        case DisplayWidget::Type::Image: {
            drawImageWidget(rgbaOut, w, h, wd, rx, ry, rw, rh);
            break;
        }
        }
    }
}

} // namespace mods
