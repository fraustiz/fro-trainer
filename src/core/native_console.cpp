#include "native_console.h"

#include "engine_call.h"
#include "joaat.h"

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace shvi::console {
namespace {

bool IsSeparator(char c) { return c == ' ' || c == '\t' || c == ',' || c == '(' || c == ')'; }

char LowerChar(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

int CompareNoCase(std::string_view a, std::string_view b) {
    std::size_t n = a.size() < b.size() ? a.size() : b.size();
    for (std::size_t i = 0; i < n; ++i) {
        char x = LowerChar(a[i]), y = LowerChar(b[i]);
        if (x != y) return x < y ? -1 : 1;
    }
    return a.size() == b.size() ? 0 : a.size() < b.size() ? -1 : 1;
}

bool StartsWithNoCase(std::string_view s, std::string_view prefix) {
    return s.size() >= prefix.size() && CompareNoCase(s.substr(0, prefix.size()), prefix) == 0;
}

bool ContainsNoCase(std::string_view s, std::string_view part) {
    if (part.empty()) return true;
    for (std::size_t i = 0; i + part.size() <= s.size(); ++i)
        if (CompareNoCase(s.substr(i, part.size()), part) == 0) return true;
    return false;
}

std::string_view Trim(std::string_view s) {
    while (!s.empty() && (s.front() == ' ' || s.front() == '\t' || s.front() == '\r' || s.front() == '\n')) s.remove_prefix(1);
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n')) s.remove_suffix(1);
    return s;
}

bool Quoted(std::string_view t) { return !t.empty() && t.front() == '"'; }
std::string_view Unquote(std::string_view t) {
    if (!Quoted(t)) return t;
    t.remove_prefix(1);
    if (!t.empty() && t.back() == '"') t.remove_suffix(1);
    return t;
}

std::uint32_t Low32(std::uint64_t v) { return static_cast<std::uint32_t>(v & 0xFFFFFFFFull); }
float BitsToFloat(std::uint32_t b) {
    float f;
    std::memcpy(&f, &b, 4);
    return f;
}
std::uint32_t FloatToBits(float f) {
    std::uint32_t b;
    std::memcpy(&b, &f, 4);
    return b;
}

std::string Printf(const char* fmt, ...) {
    char b[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    return b;
}

const char* const kCommands[] = {"clear", "find", "help", "info", "reload", "trace", "untrace"};

// A float that reads like a real value (not a pointer or a flag word that happens to decode).
bool PlausibleFloat(std::uint32_t bits) {
    float f = BitsToFloat(bits);
    if (!std::isfinite(f)) return false;
    float a = std::fabs(f);
    return a >= 1e-4f && a <= 1e7f;
}

bool SehCopy(void* dst, const void* src, std::size_t n) {
    __try {
        std::memcpy(dst, src, n);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Resolves $n or a lookup word to a value.
bool Resolve(std::string_view tok, const ArgEnv& env, Value* v, std::string* why) {
    if (!tok.empty() && tok[0] == '$') {
        std::uint64_t n = 0;
        if (!ParseInteger(tok.substr(1), &n) || !env.results || n < 1 || n > env.results->size()) {
            *why = "no result " + std::string(tok);
            return false;
        }
        *v = (*env.results)[static_cast<std::size_t>(n - 1)];
        return true;
    }
    if (!env.lookup) {
        *why = std::string(tok) + " is not available here";
        return false;
    }
    return env.lookup(Lower(tok), v, why);
}

bool LooksFloat(std::string_view t) {
    if (t.size() > 1 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) return false;
    if (t.size() > 2 && (t[0] == '-' || t[0] == '+') && t[1] == '0' && (t[2] == 'x' || t[2] == 'X')) return false;
    return t.find('.') != std::string_view::npos || (!t.empty() && (t.back() == 'f' || t.back() == 'F')) ||
           t.find('e') != std::string_view::npos;
}

// An integer argument the way the VM holds it: a negative or 32-bit decimal for an `int` is sign-extended
// from 32 bits, hex and wider values are passed as typed.
std::uint64_t IntCell(std::uint64_t bits, bool hex, bool negative, Type t) {
    if (hex || t != Type::Int) return bits;
    if (negative) return bits;  // already the 64-bit two's complement
    if (bits <= 0xFFFFFFFFull)
        return static_cast<std::uint64_t>(static_cast<std::int64_t>(static_cast<std::int32_t>(Low32(bits))));
    return bits;
}

}  // namespace

// ------------------------------------------------------------------ types and signatures
Type ParseType(std::string_view w, int* cells) {
    Type t = Type::Any;
    int n = 1;
    std::string s = Lower(Trim(w));
    if (s.empty() || s == "none" || s == "void") t = Type::None, n = 0;
    else if (s == "int") t = Type::Int;
    else if (s == "uint" || s == "hash") t = Type::Uint;
    else if (s == "float") t = Type::Float;
    else if (s == "bool") t = Type::Bool;
    else if (s == "any") t = Type::Any;
    else if (s == "entity") t = Type::Entity, n = 2;
    else if (s == "vector3" || s == "vector") t = Type::Vector, n = 2;
    else if (s == "string") t = Type::String;
    else if (s.rfind("cells", 0) == 0) {
        std::uint64_t c = 0;
        if (ParseInteger(std::string_view(s).substr(5), &c) && c > 0 && c < 64) t = Type::Cells, n = static_cast<int>(c);
    }
    if (cells) *cells = n;
    return t;
}

const char* TypeName(Type t) {
    switch (t) {
        case Type::None: return "none";
        case Type::Int: return "int";
        case Type::Uint: return "uint";
        case Type::Float: return "float";
        case Type::Bool: return "bool";
        case Type::Any: return "any";
        case Type::Entity: return "entity";
        case Type::Vector: return "vector3";
        case Type::String: return "string";
        case Type::Cells: return "cells";
    }
    return "?";
}

int CellsOf(Type t) {
    switch (t) {
        case Type::None: return 0;
        case Type::Entity:
        case Type::Vector: return 2;
        default: return 1;
    }
}

Sig SigFromEntry(const NativeEntry& e) {
    Sig s;
    s.name = e.name;
    s.id = e.id;
    s.rva = e.rva;
    s.argCells = e.args;
    s.confidence = e.confidence;
    s.deny = e.deny;
    int cells = 0;
    for (const auto& p : e.params) {
        Type t = ParseType(p);
        s.params.push_back(t);
        cells += CellsOf(t);
    }
    // Known when listed and consistent with the cell count, or when the native takes nothing.
    s.paramsKnown = (!e.params.empty() && (e.args < 0 || cells == e.args)) || (e.params.empty() && e.args == 0);
    if (!s.paramsKnown) s.params.clear();
    int rc = 0;
    s.ret = ParseType(e.ret, &rc);
    s.retCells = s.ret == Type::None ? 0 : rc;
    return s;
}

std::vector<Sig> SigsFromTable(const NativeTable& t) {
    std::vector<Sig> v;
    v.reserve(t.natives.size());
    for (const auto& e : t.natives) v.push_back(SigFromEntry(e));
    std::sort(v.begin(), v.end(), [](const Sig& a, const Sig& b) { return CompareNoCase(a.name, b.name) < 0; });
    return v;
}

const Sig* FindSig(const std::vector<Sig>& sorted, std::string_view name) {
    auto it = std::lower_bound(sorted.begin(), sorted.end(), name,
                               [](const Sig& s, std::string_view n) { return CompareNoCase(s.name, n) < 0; });
    return it != sorted.end() && CompareNoCase(it->name, name) == 0 ? &*it : nullptr;
}

const Sig* FindSigById(const std::vector<Sig>& sigs, std::uint64_t id) {
    for (const auto& s : sigs)
        if (s.id == id) return &s;
    return nullptr;
}

std::string SignatureText(const Sig& s, int current) {
    std::string out = s.name + "(";
    if (!s.paramsKnown) {
        out += s.argCells >= 0 ? Printf("%d cells, types unknown", s.argCells) : std::string("?");
    } else {
        for (std::size_t i = 0; i < s.params.size(); ++i) {
            if (i) out += ", ";
            bool cur = static_cast<int>(i) == current;
            if (cur) out += "[";
            out += TypeName(s.params[i]);
            if (cur) out += "]";
        }
    }
    out += ")";
    if (s.ret == Type::Cells) out += Printf(" -> %d cells", s.retCells);
    else if (s.ret != Type::None) out += std::string(" -> ") + TypeName(s.ret);
    if (!s.confidence.empty()) out += "  [" + s.confidence + "]";
    if (s.deny) out += "  DENIED";
    return out;
}

std::string Upper(std::string_view s) {
    std::string o(s);
    for (char& c : o)
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return o;
}

std::string Lower(std::string_view s) {
    std::string o(s);
    for (char& c : o) c = LowerChar(c);
    return o;
}

// ------------------------------------------------------------------ tokens and values
std::vector<std::string> Tokenize(std::string_view line) {
    std::vector<std::string> out;
    std::size_t i = 0;
    while (i < line.size()) {
        if (IsSeparator(line[i])) {
            ++i;
            continue;
        }
        std::size_t start = i;
        if (line[i] == '"') {
            std::size_t close = line.find('"', i + 1);
            i = close == std::string_view::npos ? line.size() : close + 1;
        } else {
            while (i < line.size() && !IsSeparator(line[i]) && line[i] != '"') ++i;
        }
        out.emplace_back(line.substr(start, i - start));
    }
    return out;
}

bool ParseInteger(std::string_view t, std::uint64_t* bits, bool* hex, bool* negative) {
    t = Trim(t);
    bool neg = false;
    if (!t.empty() && (t[0] == '-' || t[0] == '+')) {
        neg = t[0] == '-';
        t.remove_prefix(1);
    }
    if (t.empty()) return false;
    std::uint64_t v = 0;
    bool isHex = t.size() > 2 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X');
    if (isHex) {
        t.remove_prefix(2);
        if (t.size() > 16) return false;
        for (char c : t) {
            int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = (v << 4) | static_cast<std::uint64_t>(d);
        }
    } else {
        for (char c : t) {
            if (c < '0' || c > '9') return false;
            std::uint64_t d = static_cast<std::uint64_t>(c - '0');
            if (v > (~0ull - d) / 10) return false;  // overflow
            v = v * 10 + d;
        }
    }
    if (neg) v = 0 - v;
    *bits = v;
    if (hex) *hex = isHex;
    if (negative) *negative = neg && v != 0;
    return true;
}

bool ParseFloat(std::string_view t, float* out) {
    t = Trim(t);
    if (t.empty() || t.size() > 48) return false;
    if (t.back() == 'f' || t.back() == 'F') t.remove_suffix(1);
    if (t.empty()) return false;
    char c0 = t[0];
    if (!((c0 >= '0' && c0 <= '9') || c0 == '.' || c0 == '-' || c0 == '+')) return false;
    if (t.size() > 1 && t[0] == '0' && (t[1] == 'x' || t[1] == 'X')) return false;
    char buf[64];
    std::memcpy(buf, t.data(), t.size());
    buf[t.size()] = 0;
    char* end = nullptr;
    float f = std::strtof(buf, &end);
    if (end != buf + t.size() || !std::isfinite(f)) return false;
    *out = f;
    return true;
}

bool ParseBool(std::string_view t, bool* out) {
    std::string s = Lower(Trim(t));
    if (s == "true" || s == "on" || s == "yes") return *out = true, true;
    if (s == "false" || s == "off" || s == "no") return *out = false, true;
    return false;
}

bool IsLookupWord(std::string_view token) {
    if (token.size() > 1 && token[0] == '$') {
        std::uint64_t n;
        return ParseInteger(token.substr(1), &n);
    }
    std::string w = Lower(token);
    return w == "me" || w == "player" || w == "veh" || w == "vehicle" || w == "here" || w == "pos";
}

bool ParseArgs(const Sig* sig, const std::vector<std::string>& tokens, std::size_t first, const ArgEnv& env,
               ParsedArgs* out) {
    out->cells.clear();
    out->buffers.clear();
    out->error.clear();
    const bool known = sig && sig->paramsKnown;
    const std::string name = sig ? sig->name : std::string("this native");
    auto fail = [&](std::size_t index, Type t, const std::string& why) {
        out->error = Printf("argument %zu (%s): %s", index + 1, TypeName(t), why.c_str());
        return false;
    };
    auto cantRead = [&](std::size_t index, Type t, const std::string& tok) { return fail(index, t, "can't read '" + tok + "'"); };
    auto useBuffer = [&](const std::string& tok, std::uint64_t* cell) {
        if (tok.size() != 2 || tok[0] != '&' || tok[1] < '0' || tok[1] >= '0' + Console::kBuffers || !env.buffer) return false;
        int i = tok[1] - '0';
        *cell = env.buffer(i);
        out->buffers.push_back(i);
        return true;
    };

    // A scalar parameter (one cell).
    auto scalar = [&](std::size_t index, Type t, const std::string& tok, std::uint64_t* cell) {
        std::uint64_t bits = 0;
        bool hex = false, neg = false, b = false;
        float f = 0;
        std::string why;
        Value v;
        switch (t) {
            case Type::Float:
                if (ParseFloat(tok, &f)) return *cell = FloatToBits(f), true;
                if (IsLookupWord(tok)) {
                    if (!Resolve(tok, env, &v, &why)) return fail(index, t, why);
                    return *cell = Low32(v.cells[0]), true;
                }
                return cantRead(index, t, tok);
            case Type::Bool:
                if (ParseBool(tok, &b)) return *cell = b ? 1u : 0u, true;
                if (ParseInteger(tok, &bits)) return *cell = bits ? 1u : 0u, true;
                if (IsLookupWord(tok)) {
                    if (!Resolve(tok, env, &v, &why)) return fail(index, t, why);
                    return *cell = (v.cells[0] & 0xFF) ? 1u : 0u, true;
                }
                return cantRead(index, t, tok);
            case Type::String:
                if (Quoted(tok)) return *cell = env.text ? env.text(Unquote(tok)) : 0, true;
                if (useBuffer(tok, cell)) return true;
                if (Lower(tok) == "null") return *cell = 0, true;
                if (ParseInteger(tok, &bits)) return *cell = bits, true;
                if (IsLookupWord(tok)) {
                    if (!Resolve(tok, env, &v, &why)) return fail(index, t, why);
                    return *cell = v.cells[0], true;
                }
                return *cell = env.text ? env.text(tok) : 0, true;
            default:  // Int, Uint, Any, Cells
                if (Quoted(tok)) return *cell = Joaat(tok), true;  // the 32-bit name hash
                if (t == Type::Any || t == Type::Cells) {
                    if (LooksFloat(tok) && ParseFloat(tok, &f)) return *cell = FloatToBits(f), true;
                }
                if (ParseInteger(tok, &bits, &hex, &neg)) return *cell = IntCell(bits, hex, neg, t), true;
                if (ParseBool(tok, &b)) return *cell = b ? 1u : 0u, true;
                if (useBuffer(tok, cell)) return true;
                if (IsLookupWord(tok)) {
                    if (!Resolve(tok, env, &v, &why)) return fail(index, t, why);
                    return *cell = v.cells[0], true;
                }
                return cantRead(index, t, tok);
        }
    };

    std::size_t k = first;
    if (!known) {  // every token is `any`; me / veh / here / $n of an entity or vector give their two cells
        for (std::size_t i = 0; k < tokens.size(); ++i, ++k) {
            const std::string& tok = tokens[k];
            if (IsLookupWord(tok)) {
                Value v;
                std::string why;
                if (!Resolve(tok, env, &v, &why)) return fail(i, Type::Any, why);
                int n = v.type == Type::Entity || v.type == Type::Vector ? 2 : 1;
                for (int c = 0; c < n; ++c) out->cells.push_back(v.cells[c]);
                continue;
            }
            std::uint64_t cell = 0;
            if (!scalar(i, Type::Any, tok, &cell)) return false;
            out->cells.push_back(cell);
        }
        return true;
    }

    const std::size_t count = sig->params.size();
    for (std::size_t i = 0; i < count; ++i) {
        Type t = sig->params[i];
        if (k >= tokens.size()) {
            out->error = Printf("missing argument %zu (%s); %s takes %zu", i + 1, TypeName(t), name.c_str(), count);
            return false;
        }
        const std::string& tok = tokens[k];
        std::string why;
        Value v;
        if (t == Type::Entity) {
            std::string w = Lower(tok);
            std::size_t colon = tok.find(':');
            std::uint64_t lo = 0, hi = 0;
            if (w == "0" || w == "null" || w == "none") {
                out->cells.push_back(0);
                out->cells.push_back(0);
            } else if (colon != std::string::npos && ParseInteger(tok.substr(0, colon), &lo) &&
                       ParseInteger(tok.substr(colon + 1), &hi)) {
                out->cells.push_back(lo);
                out->cells.push_back(hi);
            } else if (IsLookupWord(tok)) {
                if (!Resolve(tok, env, &v, &why)) return fail(i, t, why);
                if (v.type == Type::Vector) return fail(i, t, tok + " is a vector3");
                out->cells.push_back(v.cells[0]);
                out->cells.push_back(v.count >= 2 ? v.cells[1] : 0);
            } else {
                return cantRead(i, t, tok);
            }
            ++k;
        } else if (t == Type::Vector) {
            if (IsLookupWord(tok)) {
                if (!Resolve(tok, env, &v, &why)) return fail(i, t, why);
                if (v.type == Type::Entity) return fail(i, t, tok + " is an entity, not a position (here is)");
                out->cells.push_back(v.cells[0]);
                out->cells.push_back(v.count >= 2 ? v.cells[1] : 0);
                ++k;
            } else {
                float xyz[3];
                for (int c = 0; c < 3; ++c) {
                    if (k + c >= tokens.size())
                        return fail(i, t, Printf("needs x y z, got %d number%s", c, c == 1 ? "" : "s"));
                    if (!ParseFloat(tokens[k + c], &xyz[c])) return cantRead(i, t, tokens[k + c]);
                }
                out->cells.push_back(FloatToBits(xyz[0]) | (static_cast<std::uint64_t>(FloatToBits(xyz[1])) << 32));
                out->cells.push_back(FloatToBits(xyz[2]));
                k += 3;
            }
        } else {
            std::uint64_t cell = 0;
            if (!scalar(i, t, tok, &cell)) return false;
            out->cells.push_back(cell);
            ++k;
        }
    }
    if (k < tokens.size()) {
        out->error = Printf("too many arguments; %s takes %zu", name.c_str(), count);
        return false;
    }
    return true;
}

int CurrentParam(const Sig& sig, std::string_view line) {
    std::vector<std::string> toks = Tokenize(line);
    if (toks.empty() || !sig.paramsKnown) return -1;
    bool fresh = !line.empty() && IsSeparator(line.back());
    if (toks.size() == 1 && !fresh) return -1;  // still on the name
    std::size_t args = toks.size() - 1;
    std::size_t at = fresh ? args : args - 1;  // the argument token being typed
    std::size_t k = 0;
    for (std::size_t i = 0; i < sig.params.size(); ++i) {
        std::size_t width = 1;
        if (sig.params[i] == Type::Vector && !(k < args && IsLookupWord(toks[1 + k]))) width = 3;
        if (at < k + width) return static_cast<int>(i);
        k += width;
    }
    return -1;
}

// ------------------------------------------------------------------ formatting
bool PeekCString(std::uint64_t address, std::string* out) {
    if (address < 0x10000 || address > 0x7FFFFFFFFFFFull) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    const DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                           PAGE_EXECUTE_WRITECOPY;
    if (!(mbi.Protect & readable) || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) return false;
    const std::uint64_t end = reinterpret_cast<std::uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
    std::size_t n = static_cast<std::size_t>(end - address < 97 ? end - address : 97);
    char buf[97] = {};
    if (!SehCopy(buf, reinterpret_cast<const void*>(address), n)) return false;
    std::size_t len = 0;
    while (len < n && buf[len] != 0) {
        unsigned char c = static_cast<unsigned char>(buf[len]);
        if (c < 0x20 || c > 0x7E) return false;
        ++len;
    }
    if (len == n || len < 2) return false;  // no terminator in reach, or too short to tell from data
    out->assign(buf, len);
    return true;
}

std::string FormatRawCells(const std::uint64_t* cells, int count) {
    std::string s;
    for (int i = 0; i < count; ++i) {
        if (i) s += " ";
        s += Printf("0x%llX", static_cast<unsigned long long>(cells[i]));
    }
    return s;
}

std::string FormatValue(Type t, const std::uint64_t* cells, int available, const PeekString& peek) {
    if (available < CellsOf(t) || (t == Type::Cells && available < 1)) return FormatRawCells(cells, available);
    const std::uint64_t v = cells[0];
    std::string text;
    switch (t) {
        case Type::None: return "";
        case Type::Int: return Printf("%d", static_cast<int>(static_cast<std::int32_t>(Low32(v))));
        case Type::Uint:
            return (v >> 32) ? Printf("0x%016llX", static_cast<unsigned long long>(v)) : Printf("0x%08X", Low32(v));
        case Type::Float: return Printf("%g", static_cast<double>(BitsToFloat(Low32(v))));
        case Type::Bool: return (v & 0xFF) ? "true" : "false";
        case Type::Entity:
            if (!cells[0] && !cells[1]) return "none";
            return Printf("entity 0x%llX:0x%llX", static_cast<unsigned long long>(cells[0]),
                          static_cast<unsigned long long>(cells[1]));
        case Type::Vector:
            return Printf("(%.2f, %.2f, %.2f)", static_cast<double>(BitsToFloat(Low32(cells[0]))),
                          static_cast<double>(BitsToFloat(static_cast<std::uint32_t>(cells[0] >> 32))),
                          static_cast<double>(BitsToFloat(Low32(cells[1]))));
        case Type::String:
            if (!v) return "null";
            if (peek && peek(v, &text)) return "\"" + text + "\"";
            return Printf("0x%llX", static_cast<unsigned long long>(v));
        case Type::Cells: return FormatRawCells(cells, available);
        case Type::Any: break;
    }
    std::string s = v <= 0xFFFF ? Printf("%llu", static_cast<unsigned long long>(v)) : Printf("0x%llX", static_cast<unsigned long long>(v));
    if (v > 0xFFFF && peek && peek(v, &text)) s += " \"" + text + "\"";
    else if (v > 0xFFFF && !(v >> 32) && PlausibleFloat(Low32(v)))
        s += Printf(" (%gf?)", static_cast<double>(BitsToFloat(Low32(v))));
    return s;
}

std::string FormatResult(const Value& v, const PeekString& peek) {
    int avail = v.type == Type::Cells ? v.count : (v.count < 4 ? v.count : 4);
    return FormatValue(v.type, v.cells, avail, peek);
}

std::string FormatArgs(const Sig* sig, const std::uint64_t* cells, int count, const PeekString& peek) {
    if (!sig || !sig->paramsKnown) return FormatRawCells(cells, count);
    int need = 0;
    for (Type t : sig->params) need += CellsOf(t);
    if (need != count) return FormatRawCells(cells, count);
    std::string s;
    int k = 0;
    for (std::size_t i = 0; i < sig->params.size(); ++i) {
        if (i) s += ", ";
        Type t = sig->params[i];
        s += FormatValue(t, cells + k, CellsOf(t), peek);
        k += CellsOf(t);
    }
    return s;
}

// ------------------------------------------------------------------ completion
std::vector<std::string> Suggest(const std::vector<Sig>& sigs, std::string_view word, std::size_t max,
                                 std::size_t minLength, bool commands) {
    std::vector<std::string> out;
    if (word.size() < minLength || max == 0) return out;
    auto add = [&](const std::string& s) {
        if (out.size() < max && std::find(out.begin(), out.end(), s) == out.end()) out.push_back(s);
    };
    if (commands)
        for (const char* c : kCommands)
            if (StartsWithNoCase(c, word)) add(c);
    auto it = std::lower_bound(sigs.begin(), sigs.end(), word,
                               [](const Sig& s, std::string_view w) { return CompareNoCase(s.name, w) < 0; });
    for (; it != sigs.end() && out.size() < max && StartsWithNoCase(it->name, word); ++it) add(it->name);
    for (const auto& s : sigs) {
        if (out.size() >= max) break;
        if (ContainsNoCase(s.name, word)) add(s.name);
    }
    return out;
}

bool CompleteLine(const std::vector<Sig>& sigs, std::string* line, std::size_t* cursor) {
    std::size_t cur = *cursor > line->size() ? line->size() : *cursor;
    std::size_t start = cur;
    while (start > 0 && !IsSeparator((*line)[start - 1])) --start;
    std::string_view word(line->data() + start, cur - start);
    std::vector<std::string> before = Tokenize(std::string_view(line->data(), start));
    std::vector<std::string> cands;
    if (before.empty()) {
        cands = Suggest(sigs, word, 1, 1, true);
    } else if (before.size() == 1 && (Lower(before[0]) == "info" || Lower(before[0]) == "trace")) {
        cands = Suggest(sigs, word, 1, 1, false);
    }
    if (cands.empty()) return false;
    const bool space = before.empty() && (cur >= line->size() || (*line)[cur] != ' ');
    const std::string ins = cands[0] + (space ? " " : "");
    line->replace(start, cur - start, ins);
    *cursor = start + ins.size();
    return true;
}

// ------------------------------------------------------------------ history, line editing
void History::Add(const std::string& line) {
    pos_ = -1;
    if (line.empty() || (!items_.empty() && items_.back() == line)) return;
    items_.push_back(line);
    while (items_.size() > max_) items_.pop_front();
}

bool History::Up(std::string* line) {
    if (items_.empty()) return false;
    if (pos_ < 0) {
        draft_ = *line;
        pos_ = static_cast<long>(items_.size()) - 1;
    } else if (pos_ > 0) {
        --pos_;
    } else {
        return false;
    }
    *line = items_[static_cast<std::size_t>(pos_)];
    return true;
}

bool History::Down(std::string* line) {
    if (pos_ < 0) return false;
    if (pos_ + 1 < static_cast<long>(items_.size())) {
        ++pos_;
        *line = items_[static_cast<std::size_t>(pos_)];
    } else {
        pos_ = -1;
        *line = draft_;
    }
    return true;
}

void LineEdit::Insert(std::string_view utf8) {
    if (cursor > text.size()) cursor = text.size();
    text.insert(cursor, utf8);
    cursor += utf8.size();
}

void LineEdit::Left() {
    if (cursor == 0) return;
    if (cursor > text.size()) cursor = text.size();
    --cursor;
    while (cursor > 0 && (static_cast<unsigned char>(text[cursor]) & 0xC0) == 0x80) --cursor;
}

void LineEdit::Right() {
    if (cursor >= text.size()) return;
    ++cursor;
    while (cursor < text.size() && (static_cast<unsigned char>(text[cursor]) & 0xC0) == 0x80) ++cursor;
}

void LineEdit::Backspace() {
    if (cursor == 0) return;
    std::size_t end = cursor > text.size() ? text.size() : cursor;
    Left();
    text.erase(cursor, end - cursor);
}

void LineEdit::Delete() {
    if (cursor >= text.size()) return;
    std::size_t start = cursor;
    Right();
    text.erase(start, cursor - start);
    cursor = start;
}

// ------------------------------------------------------------------ scripts, trace filter
std::vector<std::string> ScriptLines(std::string_view text) {
    if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF && static_cast<unsigned char>(text[1]) == 0xBB &&
        static_cast<unsigned char>(text[2]) == 0xBF)
        text.remove_prefix(3);
    std::vector<std::string> out;
    while (!text.empty()) {
        std::size_t nl = text.find('\n');
        std::string_view line = Trim(text.substr(0, nl));
        text = nl == std::string_view::npos ? std::string_view() : text.substr(nl + 1);
        if (line.empty() || line[0] == '#') continue;
        out.emplace_back(line);
    }
    return out;
}

bool ParseWait(std::string_view line, std::uint32_t* ms) {
    std::vector<std::string> t = Tokenize(line);
    std::uint64_t v = 0;
    bool neg = false;
    if (t.size() != 2 || Lower(t[0]) != "wait" || !ParseInteger(t[1], &v, nullptr, &neg) || neg) return false;
    *ms = static_cast<std::uint32_t>(v > 600000 ? 600000 : v);
    return true;
}

TraceRequest ParseTraceRequest(std::string_view args) {
    TraceRequest r;
    std::vector<std::string> t = Tokenize(args);
    if (t.empty()) return r;  // status
    std::string first = Lower(t[0]);
    if (first == "count") {
        r.kind = TraceRequest::Kind::Count;
        if (t.size() > 2) {
            r.kind = TraceRequest::Kind::Error;
            r.error = "usage: trace count [seconds]";
        } else if (t.size() == 2) {
            std::uint64_t s = 0;
            bool neg = false;
            if (!ParseInteger(t[1], &s, nullptr, &neg) || neg) {
                r.kind = TraceRequest::Kind::Error;
                r.error = "trace count: seconds must be a number (1 to 300)";
            } else {
                r.seconds = static_cast<int>(s < 1 ? 1 : s > 300 ? 300 : s);
            }
        }
        return r;
    }
    if ((first == "stop" || first == "off") && t.size() == 1) {
        r.kind = TraceRequest::Kind::Stop;
        return r;
    }
    r.kind = TraceRequest::Kind::Names;
    r.patterns = t;
    return r;
}

bool TraceMatches(const Sig& s, std::string_view p) {
    if (p.empty()) return false;
    std::uint64_t id = 0;
    bool hex = false;
    if (p.size() > 2 && p[0] == '0' && (p[1] == 'x' || p[1] == 'X') && ParseInteger(p, &id, &hex) && hex) return s.id == id;
    if (p.back() == '*') return StartsWithNoCase(s.name, p.substr(0, p.size() - 1));
    return CompareNoCase(s.name, p) == 0;
}

std::vector<std::size_t> MatchTrace(const std::vector<Sig>& sigs, const std::vector<std::string>& patterns) {
    std::vector<std::size_t> out;
    for (std::size_t i = 0; i < sigs.size(); ++i)
        for (const auto& p : patterns)
            if (TraceMatches(sigs[i], p)) {
                out.push_back(i);
                break;
            }
    return out;
}

std::uint64_t Fnv1a64(const std::uint64_t* cells, std::size_t n, std::uint64_t h) {
    const auto* b = reinterpret_cast<const std::uint8_t*>(cells);
    for (std::size_t i = 0; i < n * sizeof(std::uint64_t); ++i) {
        h ^= b[i];
        h *= 0x100000001B3ull;
    }
    return h;
}

// ------------------------------------------------------------------ the console
Console::Console(Env env) : env_(std::move(env)) {}

bool Console::IsOpen() const {
    std::lock_guard lock(mu_);
    return open_;
}

void Console::SetOpen(bool open) {
    std::lock_guard lock(mu_);
    open_ = open;
    if (open) scroll_ = 0;
}

void Console::Toggle() {
    std::lock_guard lock(mu_);
    open_ = !open_;
    if (open_) scroll_ = 0;
}

void Console::Press(Key k) {
    std::lock_guard lock(mu_);
    std::string s;
    switch (k) {
        case Key::Enter:
            s = edit_.text;
            edit_.Set("");
            history_.Add(s);
            scroll_ = 0;
            if (!Trim(s).empty()) typed_.push_back(s);
            break;
        case Key::Escape: open_ = false; break;
        case Key::Backspace: edit_.Backspace(); history_.Reset(); break;
        case Key::Delete: edit_.Delete(); history_.Reset(); break;
        case Key::Left: edit_.Left(); break;
        case Key::Right: edit_.Right(); break;
        case Key::Home: edit_.Home(); break;
        case Key::End: edit_.End(); break;
        case Key::Up:
            s = edit_.text;
            if (history_.Up(&s)) edit_.Set(s);
            break;
        case Key::Down:
            s = edit_.text;
            if (history_.Down(&s)) edit_.Set(s);
            break;
        case Key::PageUp: {
            std::size_t most = lines_.empty() ? 0 : lines_.size() - 1;
            scroll_ = scroll_ + kPageLines > most ? most : scroll_ + kPageLines;
            break;
        }
        case Key::PageDown: scroll_ = scroll_ > kPageLines ? scroll_ - kPageLines : 0; break;
        case Key::Tab: CompleteLine(env_.natives, &edit_.text, &edit_.cursor); break;
    }
}

void Console::Type(std::string_view utf8) {
    std::string clean;
    for (char c : utf8)
        if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F) clean += c;
    if (clean.empty()) return;
    std::lock_guard lock(mu_);
    edit_.Insert(clean);
    history_.Reset();
}

void Console::Paste(std::string_view text) {
    std::string s;
    for (char c : text) s += (c == '\r' || c == '\n' || c == '\t') ? ' ' : c;
    Type(s);
}

void Console::Out(const std::string& text, LineKind kind) {
    lines_.push_back({text, kind});
    if (scroll_) ++scroll_;  // a scrolled view stays where it is
    if (lines_.size() > kMaxLines) {
        lines_.erase(lines_.begin(), lines_.begin() + static_cast<std::ptrdiff_t>(kDropLines));
        if (scroll_ > lines_.size()) scroll_ = lines_.size() ? lines_.size() - 1 : 0;
    }
}

void Console::Emit(const std::string& text, LineKind kind) {
    if (text.empty()) return;
    std::size_t pos = 0;
    do {
        std::size_t nl = text.find('\n', pos);
        std::string line = text.substr(pos, nl == std::string::npos ? std::string::npos : nl - pos);
        pos = nl == std::string::npos ? std::string::npos : nl + 1;
        {
            std::lock_guard lock(mu_);
            Out(line, kind);
        }
        if (env_.log) env_.log(line);
    } while (pos != std::string::npos && pos < text.size());
}

void Console::Print(const std::string& text, LineKind kind) { Emit(text, kind); }

void Console::Notify(const std::string& text) {
    Emit(text, LineKind::Info);
    std::lock_guard lock(mu_);
    notice_ = text;
    noticeAt_ = Now();
}

Console::View Console::Snapshot(std::size_t rows) const {
    View v;
    std::lock_guard lock(mu_);
    v.open = open_;
    v.input = edit_.text;
    v.cursor = edit_.cursor;
    if (!notice_.empty() && Now() - noticeAt_ < kNoticeMs) v.notice = notice_;
    if (!open_) return v;
    const std::size_t total = lines_.size();
    const std::size_t end = total - (scroll_ < total ? scroll_ : total);
    const std::size_t begin = end > rows ? end - rows : 0;
    v.lines.assign(lines_.begin() + static_cast<std::ptrdiff_t>(begin), lines_.begin() + static_cast<std::ptrdiff_t>(end));
    v.above = begin;
    v.below = total - end;

    // What is being typed: suggestions for the word at the cursor, the signature of the native named first.
    const std::string_view upto(v.input.data(), v.cursor <= v.input.size() ? v.cursor : v.input.size());
    std::size_t start = upto.size();
    while (start > 0 && !IsSeparator(upto[start - 1])) --start;
    const std::vector<std::string> before = Tokenize(upto.substr(0, start));
    const std::string word(upto.substr(start));
    std::string key;
    if (before.empty()) key = "1" + word;
    else if (before.size() == 1 && (Lower(before[0]) == "info" || Lower(before[0]) == "trace")) key = "2" + word;
    if (key.size() > 2) {  // two characters or more
        if (key != suggestKey_) {
            suggestKey_ = key;
            suggestCache_ = Suggest(env_.natives, word, 8, 2, key[0] == '1');
        }
        v.suggestions = suggestCache_;
        if (v.suggestions.size() == 1 && CompareNoCase(v.suggestions[0], word) == 0) v.suggestions.clear();
    }
    const std::vector<std::string> toks = Tokenize(v.input);
    if (!toks.empty()) {
        const std::string first = Lower(toks[0]);
        if (const Sig* s = FindSig(env_.natives, toks[0])) v.hint = SignatureText(*s, CurrentParam(*s, upto));
        else if (first == "find") v.hint = "find TEXT: natives whose name contains TEXT";
        else if (first == "info") v.hint = "info NAME | 0xID: signature, handler id and address";
        else if (first == "trace") v.hint = "trace NAME | PREFIX* | 0xID  -  trace count [seconds]  -  trace: status";
        else if (first == "untrace") v.hint = "untrace: stop tracing, totals to shvi\\trace.log";
        else if (first == "reload") v.hint = "reload: unload and load the plugins again (hot reload)";
    }
    return v;
}

std::vector<std::string> Console::Output() const {
    std::lock_guard lock(mu_);
    std::vector<std::string> o;
    for (const auto& l : lines_) o.push_back(l.text);
    return o;
}

bool Console::ScriptPending() const {
    std::lock_guard lock(mu_);
    return !script_.empty();
}

void Console::Submit(const std::string& line) {
    std::lock_guard lock(mu_);
    typed_.push_back(line);
}

void Console::RunScript(const std::vector<std::string>& lines) {
    std::lock_guard lock(mu_);
    script_.assign(lines.begin(), lines.end());
    resumeAt_ = 0;
}

void Console::Step() {
    for (;;) {
        std::string line;
        {
            std::lock_guard lock(mu_);
            if (typed_.empty()) break;
            line = std::move(typed_.front());
            typed_.pop_front();
        }
        Execute(line, "> ");
    }
    for (int n = 0; n < kScriptLinesPerStep; ++n) {
        std::string line;
        {
            std::lock_guard lock(mu_);
            if (script_.empty() || Now() < resumeAt_) break;
            line = std::move(script_.front());
            script_.pop_front();
        }
        std::uint32_t ms = 0;
        if (ParseWait(line, &ms)) {
            std::lock_guard lock(mu_);
            resumeAt_ = Now() + ms;
            continue;
        }
        Execute(line, "run> ");
    }
}

void Console::Help() {
    Emit("NAME args...        call a native on the script thread. Arguments: 12  -3  0x1F  1.5  true/false",
         LineKind::Info);
    Emit("                    \"text\" (its hash)  me  veh  here  x y z (a vector3)  $n (an earlier result)", LineKind::Info);
    Emit("                    &0 .. &7 (a zeroed 64-byte buffer, printed after the call)", LineKind::Info);
    Emit("find TEXT           natives whose name contains TEXT", LineKind::Info);
    Emit("info NAME | 0xID    signature, handler id, address and confidence of a native", LineKind::Info);
    Emit("trace NAME | PREFIX* | 0xID   log distinct calls the game makes to shvi\\trace.log", LineKind::Info);
    Emit("trace count [s]     count every native's calls for s seconds (default 10)", LineKind::Info);
    Emit("trace / untrace     tracer status / stop it and write the totals", LineKind::Info);
    Emit("reload              reload the plugins (hot reload, docs/CONSOLE.md)", LineKind::Info);
    Emit("clear               clear this screen", LineKind::Info);
    Emit("Keys: Tab completes, Up/Down history, PgUp/PgDn scroll, Esc or the key left of 1 closes.", LineKind::Info);
    Emit("shvi\\console.run runs its lines when the file changes (wait MS pauses); output also in shvi\\console.log",
         LineKind::Info);
}

void Console::Find(const std::string& text) {
    std::size_t matches = 0, shown = 0;
    for (const auto& s : env_.natives) {
        if (!ContainsNoCase(s.name, text)) continue;
        ++matches;
        if (shown < 40) {
            Emit(SignatureText(s), LineKind::Result);
            ++shown;
        }
    }
    if (!matches) Emit("no native name contains '" + text + "'", LineKind::Info);
    else if (matches > shown) Emit(Printf("%zu natives match, %zu shown", matches, shown), LineKind::Info);
    else Emit(Printf("%zu native%s", matches, matches == 1 ? "" : "s"), LineKind::Info);
}

void Console::Info(const std::string& what) {
    const Sig* s = FindSig(env_.natives, what);
    std::uint64_t id = 0;
    bool hex = false;
    if (!s && ParseInteger(what, &id, &hex) && hex) s = FindSigById(env_.natives, id);
    if (!s) {
        if (env_.bound && env_.bound(EngineHash(Upper(what))))
            Emit(Upper(what) + " is bound but not in the native table (an engine function): its arguments are read as any",
                 LineKind::Info);
        else Emit("unknown native " + what, LineKind::Error);
        return;
    }
    Emit(SignatureText(*s), LineKind::Result);
    const bool bound = env_.bound && env_.bound(EngineHash(s->name));
    Emit(Printf("handler id 0x%016llX, rva 0x%X, %d argument cells, confidence %s, %s",
                static_cast<unsigned long long>(s->id), s->rva, s->argCells, s->confidence.empty() ? "?" : s->confidence.c_str(),
                s->deny ? "denied (never bound)" : bound ? "bound" : "not bound in this build"),
         LineKind::Info);
}

bool Console::CallSimple(const char* name, const std::uint64_t* cells, std::size_t n, std::uint64_t* ret, std::string* why) {
    const std::uint64_t h = EngineHash(name);
    if (!env_.call || !env_.bound || !env_.bound(h)) {
        *why = std::string(name) + " is not bound";
        return false;
    }
    if (env_.call(h, cells, n, ret) != CallStatus::Ok) {
        *why = std::string(name) + " failed";
        return false;
    }
    return true;
}

bool Console::Lookup(std::string_view word, Value* out, std::string* why) {
    std::uint64_t me[4] = {};
    if (!CallSimple("PLAYER_PED_ID", nullptr, 0, me, why)) return false;
    if (!me[0] && !me[1]) {
        *why = "no player ped";
        return false;
    }
    std::uint64_t args[3] = {me[0], me[1], 0};
    std::uint64_t r[4] = {};
    *out = Value{};
    if (word == "me" || word == "player") {
        out->type = Type::Entity;
        out->cells[0] = me[0];
        out->cells[1] = me[1];
    } else if (word == "veh" || word == "vehicle") {
        if (!CallSimple("GET_VEHICLE_PED_IS_USING", args, 3, r, why)) return false;
        if (!r[0] && !r[1]) {
            *why = "the player is in no vehicle";
            return false;
        }
        out->type = Type::Entity;
        out->cells[0] = r[0];
        out->cells[1] = r[1];
    } else if (word == "here" || word == "pos") {
        if (!CallSimple("GET_ENTITY_COORDS", args, 3, r, why)) return false;
        out->type = Type::Vector;
        out->cells[0] = r[0];
        out->cells[1] = r[1];
    } else {
        *why = "unknown word " + std::string(word);
        return false;
    }
    out->count = 2;
    return true;
}

void Console::CallNative(const std::vector<std::string>& tokens) {
    const Sig* sig = FindSig(env_.natives, tokens[0]);
    const std::string name = sig ? sig->name : Upper(tokens[0]);
    const std::uint64_t hash = EngineHash(name);
    const bool bound = env_.bound && env_.bound(hash);
    if (!sig && !bound) return Emit("unknown native " + tokens[0] + " (find TEXT lists names)", LineKind::Error);
    if (sig && sig->deny) return Emit(name + " is on the deny list: never called", LineKind::Error);
    if (!bound || !env_.call)
        return Emit(name + " is not bound in this build (native table missing, or the handler id differs)", LineKind::Error);
    if (sig && sig->ret == Type::Cells && sig->retCells > 4)
        return Emit(Printf("%s returns %d cells; the console reads 4 at most", name.c_str(), sig->retCells), LineKind::Error);

    texts_.clear();
    ArgEnv env;
    env.lookup = [this](std::string_view w, Value* v, std::string* why) { return Lookup(w, v, why); };
    env.results = &results_;
    env.buffer = [this](int i) {
        std::memset(buffers_[i], 0, sizeof buffers_[i]);
        return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(buffers_[i]));
    };
    env.text = [this](std::string_view t) {
        texts_.emplace_back(t);
        return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(texts_.back().c_str()));
    };
    ParsedArgs pa;
    if (!ParseArgs(sig, tokens, 1, env, &pa)) return Emit(pa.error, LineKind::Error);
    if (pa.cells.size() > 32) return Emit("too many argument cells (32 at most)", LineKind::Error);

    std::uint64_t ret[4] = {};
    switch (env_.call(hash, pa.cells.data(), pa.cells.size(), ret)) {
        case CallStatus::NotBound: return Emit(name + " is not bound in this build", LineKind::Error);
        case CallStatus::Refused: return Emit(name + ": refused (online guard or deny list)", LineKind::Error);
        case CallStatus::Fault: return Emit(name + " faulted (wrong arguments?)", LineKind::Error);
        case CallStatus::Ok: break;
    }
    if (sig && sig->ret == Type::None) {
        Emit(name + ": done", LineKind::Result);
    } else {
        Value v;
        v.type = sig ? sig->ret : Type::Any;
        int cells = !sig ? 4 : sig->ret == Type::Cells ? sig->retCells : CellsOf(sig->ret);
        v.count = cells > 4 ? 4 : cells;
        std::memcpy(v.cells, ret, sizeof v.cells);
        results_.push_back(v);
        std::string text = FormatResult(v, env_.peek);
        if (!sig && (ret[1] || ret[2] || ret[3])) text += "   cells " + FormatRawCells(ret, 4);
        Emit(Printf("$%zu = ", results_.size()) + text + "   " + name, LineKind::Result);
    }
    std::vector<int> seen;
    for (int b : pa.buffers) {
        if (std::find(seen.begin(), seen.end(), b) != seen.end()) continue;
        seen.push_back(b);
        Emit(Printf("&%d = ", b) + FormatRawCells(buffers_[b], 4), LineKind::Result);
    }
}

void Console::Execute(const std::string& line, const char* echo) {
    const std::vector<std::string> toks = Tokenize(line);
    if (toks.empty() || toks[0][0] == '#') return;
    Emit(std::string(echo ? echo : "") + line, LineKind::Echo);
    const std::string cmd = Lower(toks[0]);
    std::string_view rest = Trim(line);
    std::size_t sp = rest.find_first_of(" \t");
    rest = sp == std::string_view::npos ? std::string_view() : Trim(rest.substr(sp));
    if (cmd == "help" || cmd == "?") return Help();
    if (cmd == "clear") {
        std::lock_guard lock(mu_);
        lines_.clear();
        scroll_ = 0;
        return;
    }
    if (cmd == "find") {
        if (rest.empty()) return Emit("usage: find TEXT", LineKind::Error);
        return Find(std::string(rest));
    }
    if (cmd == "info") {
        if (toks.size() != 2) return Emit("usage: info NAME | 0xID", LineKind::Error);
        return Info(toks[1]);
    }
    if (cmd == "trace" || cmd == "untrace") {
        if (!env_.trace) return Emit("the native tracer is not available in this build", LineKind::Error);
        return Emit(env_.trace(cmd == "untrace" ? std::string("stop") : std::string(rest)), LineKind::Info);
    }
    if (cmd == "reload") {
        if (!env_.reload) return Emit("hot reload is not available", LineKind::Error);
        return Emit(env_.reload(), LineKind::Info);
    }
    if (cmd == "wait") return Emit("wait only pauses shvi\\console.run", LineKind::Info);
    CallNative(toks);
}

}  // namespace shvi::console
