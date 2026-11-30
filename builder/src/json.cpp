#include "json.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace cnxt {
namespace {

const JsonValue kNull;

struct Parser {
    const char* p;
    const char* end;
    const char* startp;
    std::string err;
    int depth = 0;

    void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) p++; }
    bool fail(const char* msg) {
        if (err.empty()) err = std::string(msg) + " at byte " + std::to_string((long long)(p - startp));
        return false;
    }

    bool value(JsonValue& out) {
        if (++depth > 512) return fail("nesting too deep");
        ws();
        if (p >= end) return fail("unexpected end");
        bool ok;
        switch (*p) {
            case '{': ok = object(out); break;
            case '[': ok = array(out); break;
            case '"': out.type = JsonValue::Type::String; ok = string(out.str); break;
            case 't': out.type = JsonValue::Type::Bool; out.b = true; ok = literal("true"); break;
            case 'f': out.type = JsonValue::Type::Bool; out.b = false; ok = literal("false"); break;
            case 'n': out.type = JsonValue::Type::Null; ok = literal("null"); break;
            default: out.type = JsonValue::Type::Number; ok = number(out.num); break;
        }
        depth--;
        return ok;
    }
    bool literal(const char* lit) {
        size_t n = strlen(lit);
        if ((size_t)(end - p) < n || memcmp(p, lit, n) != 0) return fail("invalid literal");
        p += n;
        return true;
    }
    bool object(JsonValue& out) {
        out.type = JsonValue::Type::Object;
        p++;
        ws();
        if (p < end && *p == '}') { p++; return true; }
        for (;;) {
            ws();
            if (p >= end || *p != '"') return fail("expected string key");
            std::string key;
            if (!string(key)) return false;
            ws();
            if (p >= end || *p != ':') return fail("expected ':'");
            p++;
            out.obj.emplace_back(std::move(key), JsonValue());
            if (!value(out.obj.back().second)) return false;
            ws();
            if (p < end && *p == ',') { p++; continue; }
            if (p < end && *p == '}') { p++; return true; }
            return fail("expected ',' or '}'");
        }
    }
    bool array(JsonValue& out) {
        out.type = JsonValue::Type::Array;
        p++;
        ws();
        if (p < end && *p == ']') { p++; return true; }
        for (;;) {
            out.arr.emplace_back();
            if (!value(out.arr.back())) return false;
            ws();
            if (p < end && *p == ',') { p++; continue; }
            if (p < end && *p == ']') { p++; return true; }
            return fail("expected ',' or ']'");
        }
    }
    static bool hex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'); }
    static int hexVal(char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; }
    void appendUtf8(std::string& s, unsigned cp) {
        if (cp < 0x80) s += (char)cp;
        else if (cp < 0x800) { s += (char)(0xC0 | (cp >> 6)); s += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { s += (char)(0xE0 | (cp >> 12)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
        else { s += (char)(0xF0 | (cp >> 18)); s += (char)(0x80 | ((cp >> 12) & 0x3F)); s += (char)(0x80 | ((cp >> 6) & 0x3F)); s += (char)(0x80 | (cp & 0x3F)); }
    }
    bool string(std::string& out) {
        p++;
        while (p < end) {
            unsigned char c = (unsigned char)*p;
            if (c == '"') { p++; return true; }
            if (c < 0x20) return fail("control character in string");
            if (c == '\\') {
                p++;
                if (p >= end) return fail("unterminated escape");
                char e = *p;
                if (e == 'u') {
                    if (end - p < 5) return fail("bad \\u escape");
                    unsigned cp = 0;
                    for (int i = 1; i <= 4; i++) { if (!hex(p[i])) return fail("bad \\u escape"); cp = cp * 16 + hexVal(p[i]); }
                    p += 5;
                    if (cp >= 0xD800 && cp < 0xDC00 && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                        unsigned lo = 0;
                        bool ok = true;
                        for (int i = 2; i <= 5; i++) { if (!hex(p[i])) { ok = false; break; } lo = lo * 16 + hexVal(p[i]); }
                        if (ok && lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                    }
                    appendUtf8(out, cp);
                    continue;
                }
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    default: return fail("bad escape");
                }
                p++;
                continue;
            }
            out += (char)c;
            p++;
        }
        return fail("unterminated string");
    }
    bool number(double& out) {
        const char* s = p;
        if (p < end && *p == '-') p++;
        if (p >= end) return fail("bad number");
        if (*p == '0') p++;
        else if (*p >= '1' && *p <= '9') { while (p < end && *p >= '0' && *p <= '9') p++; }
        else return fail("bad number");
        if (p < end && *p == '.') {
            p++;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("bad fraction");
            while (p < end && *p >= '0' && *p <= '9') p++;
        }
        if (p < end && (*p == 'e' || *p == 'E')) {
            p++;
            if (p < end && (*p == '+' || *p == '-')) p++;
            if (p >= end || !(*p >= '0' && *p <= '9')) return fail("bad exponent");
            while (p < end && *p >= '0' && *p <= '9') p++;
        }
        out = strtod(std::string(s, p).c_str(), nullptr);
        return true;
    }
};

void writeValue(const JsonValue& v, std::string& out) {
    switch (v.type) {
        case JsonValue::Type::Null: out += "null"; break;
        case JsonValue::Type::Bool: out += v.b ? "true" : "false"; break;
        case JsonValue::Type::Number: {
            char buf[32];
            snprintf(buf, sizeof(buf), "%.17g", v.num);
            out += buf;
            break;
        }
        case JsonValue::Type::String: {
            out += '"';
            for (unsigned char c : v.str) {
                if (c == '"' || c == '\\') { out += '\\'; out += (char)c; }
                else if (c < 0x20) { char buf[8]; snprintf(buf, sizeof(buf), "\\u%04x", c); out += buf; }
                else out += (char)c;
            }
            out += '"';
            break;
        }
        case JsonValue::Type::Array: {
            out += '[';
            for (size_t i = 0; i < v.arr.size(); i++) { if (i) out += ','; writeValue(v.arr[i], out); }
            out += ']';
            break;
        }
        case JsonValue::Type::Object: {
            out += '{';
            for (size_t i = 0; i < v.obj.size(); i++) {
                if (i) out += ',';
                JsonValue key;
                key.type = JsonValue::Type::String;
                key.str = v.obj[i].first;
                writeValue(key, out);
                out += ':';
                writeValue(v.obj[i].second, out);
            }
            out += '}';
            break;
        }
    }
}

} // namespace

const JsonValue& JsonValue::get(const std::string& key) const {
    if (type == Type::Object)
        for (const auto& kv : obj)
            if (kv.first == key) return kv.second;
    return kNull;
}

const JsonValue& JsonValue::at(size_t i) const {
    if (type == Type::Array && i < arr.size()) return arr[i];
    return kNull;
}

bool parseJson(const std::string& text, JsonValue& out, std::string* err) {
    Parser ps;
    ps.p = text.data();
    ps.startp = ps.p;
    ps.end = text.data() + text.size();
    out = JsonValue();
    bool ok = ps.value(out);
    if (ok) {
        ps.ws();
        if (ps.p != ps.end) { ok = false; ps.fail("trailing characters"); }
    }
    if (!ok && err) *err = ps.err;
    return ok;
}

bool validateJson(const std::string& text, std::string* err) {
    JsonValue v;
    return parseJson(text, v, err);
}

std::string writeJson(const JsonValue& v) {
    std::string out;
    writeValue(v, out);
    return out;
}

} // namespace cnxt
