// GENERIC. The in-game native console (docs/CONSOLE.md): line parsing, argument decoding, result formatting,
// completion, history, the console.run script runner and the trace filter.
//
// Nothing here calls the game: the core (core_main.cpp) hands in callbacks for native calls, the clock and the
// log, and the native tracer (games/gta6/vi_native_trace.h) uses the same signatures and formatters. All of it
// runs in tests/tests.cpp against fake natives.
//
// The behaviour follows ViceHook's console (MIT, Copyright (c) 2026 Ethan Aldrich, see NOTICE): its argument
// rules, result formatting and commands, written again for this core.
#pragma once
#include "core/native_table.h"

#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace shvi::console {

// What a native takes or returns, from the native table's "params" / "ret" words.
enum class Type : std::uint8_t { None, Int, Uint, Float, Bool, Any, Entity, Vector, String, Cells };

// "int", "uint", "float", "bool", "any", "entity", "vector3", "string", "cellsN", "" (none). An unknown word
// reads as Any. *cells gets the cell count (cellsN: N).
Type ParseType(std::string_view word, int* cells = nullptr);
const char* TypeName(Type t);
int CellsOf(Type t);  // Entity and Vector take two 8-byte cells, None none, the others one (Cells: see Sig::retCells)

// One native as the console sees it.
struct Sig {
    std::string name;
    std::uint64_t id = 0;   // the handler's own id (native table "id")
    std::uint32_t rva = 0;  // handler address in the image
    std::vector<Type> params;
    bool paramsKnown = false;  // the table listed the parameters (or there are none)
    Type ret = Type::None;
    int retCells = 0;
    int argCells = -1;  // table "args", -1 = not given
    std::string confidence;
    bool deny = false;
};
Sig SigFromEntry(const NativeEntry& e);
std::vector<Sig> SigsFromTable(const NativeTable& t);  // sorted by name
const Sig* FindSig(const std::vector<Sig>& sorted, std::string_view name);  // case-insensitive
const Sig* FindSigById(const std::vector<Sig>& sigs, std::uint64_t id);
// "NAME(int, entity, vector3) -> bool  [corroborated]"; `current` puts that parameter in brackets.
std::string SignatureText(const Sig& s, int current = -1);
std::string Upper(std::string_view s);
std::string Lower(std::string_view s);

// Splits on spaces, tabs, commas and parentheses; "double-quoted text" stays one token, quotes kept.
std::vector<std::string> Tokenize(std::string_view line);

// Integers: decimal (leading - or +) or 0x hex, up to 64 bits.
bool ParseInteger(std::string_view t, std::uint64_t* bits, bool* hex = nullptr, bool* negative = nullptr);
// Floats: 1.5, -2, .5, 1e3, 1.5f.
bool ParseFloat(std::string_view t, float* out);
// true/false, on/off, yes/no.
bool ParseBool(std::string_view t, bool* out);

// A value the console holds: a call's result ($n) or a lookup word (me, veh, here).
struct Value {
    Type type = Type::None;
    std::uint64_t cells[4] = {};
    int count = 0;
};

struct ArgEnv {
    // me / player, veh / vehicle, here / pos. False (with why) when the word is one of those but has no value now.
    // Not called for any other word.
    std::function<bool(std::string_view word, Value* out, std::string* why)> lookup;
    const std::vector<Value>* results = nullptr;     // $1 is (*results)[0]
    std::function<std::uint64_t(int index)> buffer;  // &n: zeroes buffer n and returns its address
    std::function<std::uint64_t(std::string_view text)> text;  // a C string kept alive for the call
};
bool IsLookupWord(std::string_view token);  // me, player, veh, vehicle, here, pos, $n

struct ParsedArgs {
    std::vector<std::uint64_t> cells;
    std::vector<int> buffers;  // the &n used, in order
    std::string error;
};
// Turns tokens[first..] into argument cells by the signature's parameters. Without a signature (or without
// known parameters) every token is read as `any`. False with out->error on a bad or missing argument.
bool ParseArgs(const Sig* sig, const std::vector<std::string>& tokens, std::size_t first, const ArgEnv& env,
               ParsedArgs* out);
// Which parameter (0-based) the text typed so far is on, -1 before the name is complete.
int CurrentParam(const Sig& sig, std::string_view lineToCursor);

// Reads a printable NUL-terminated ASCII string (at most 96 characters) at an address, or false.
using PeekString = std::function<bool(std::uint64_t address, std::string* out)>;
bool PeekCString(std::uint64_t address, std::string* out);  // committed, readable memory only (VirtualQuery + SEH)

std::string FormatValue(Type t, const std::uint64_t* cells, int available, const PeekString& peek = {});
std::string FormatResult(const Value& v, const PeekString& peek = {});
// The argument cells decoded by the parameters, "a, b, c"; raw hex cells when they don't fit the signature.
std::string FormatArgs(const Sig* sig, const std::uint64_t* cells, int count, const PeekString& peek = {});
std::string FormatRawCells(const std::uint64_t* cells, int count);

// Up to max native names (and console commands) for a word: prefix matches first, then substring matches.
std::vector<std::string> Suggest(const std::vector<Sig>& sigs, std::string_view word, std::size_t max = 8,
                                 std::size_t minLength = 2, bool commands = true);
// Tab: completes the word before the cursor (the first word, or the name after "info" / "trace") to the first
// suggestion, plus a space after a first word. False when nothing matched.
bool CompleteLine(const std::vector<Sig>& sigs, std::string* line, std::size_t* cursor);

class History {
public:
    explicit History(std::size_t max = 100) : max_(max) {}
    void Add(const std::string& line);   // empty lines and a repeat of the last entry are not added
    bool Up(std::string* line);          // older entry; the line being edited is kept as the draft
    bool Down(std::string* line);        // newer entry, then the draft again
    void Reset() { pos_ = -1; }          // after an edit or a submit
    const std::deque<std::string>& Items() const { return items_; }

private:
    std::size_t max_;
    std::deque<std::string> items_;  // oldest first
    long pos_ = -1;                  // index into items_ while browsing, -1 = editing the draft
    std::string draft_;
};

// One editable line, UTF-8; the cursor is a byte offset on a character boundary.
struct LineEdit {
    std::string text;
    std::size_t cursor = 0;
    void Insert(std::string_view utf8);
    void Backspace();
    void Delete();
    void Left();
    void Right();
    void Home() { cursor = 0; }
    void End() { cursor = text.size(); }
    void Set(std::string s) { text = std::move(s); cursor = text.size(); }
};

// console.run: one command per line; blank lines and lines starting with '#' are skipped.
std::vector<std::string> ScriptLines(std::string_view fileText);
bool ParseWait(std::string_view line, std::uint32_t* ms);  // "wait MS"

// trace NAME | PREFIX* | 0xID (several allowed), trace count [seconds], trace (status), untrace / trace stop.
struct TraceRequest {
    enum class Kind { Status, Names, Count, Stop, Error } kind = Kind::Status;
    std::vector<std::string> patterns;
    int seconds = 10;  // count: 1..300
    std::string error;
};
TraceRequest ParseTraceRequest(std::string_view args);  // the text after "trace"
bool TraceMatches(const Sig& s, std::string_view pattern);
std::vector<std::size_t> MatchTrace(const std::vector<Sig>& sigs, const std::vector<std::string>& patterns);

inline constexpr std::uint64_t kFnvBasis = 0xCBF29CE484222325ull;
std::uint64_t Fnv1a64(const std::uint64_t* cells, std::size_t n, std::uint64_t h = kFnvBasis);

// The key left of "1": `~ on US QWERTY (VK_OEM_3), ² on French AZERTY (VK_OEM_7), ` on UK (VK_OEM_8). Same scan
// code (0x29) on all of them, so the scan code decides, not the virtual key.
inline constexpr std::uint32_t kToggleScanCode = 0x29;
inline bool IsToggleScanCode(std::uint32_t scan, bool extended) { return scan == kToggleScanCode && !extended; }

class Console {
public:
    enum class CallStatus { Ok, NotBound, Fault, Refused };
    enum class Key { Enter, Escape, Backspace, Delete, Left, Right, Home, End, Up, Down, PageUp, PageDown, Tab };
    enum class LineKind : std::uint8_t { Echo, Info, Result, Error };
    struct Line {
        std::string text;
        LineKind kind = LineKind::Info;
    };
    struct Env {
        std::vector<Sig> natives;  // sorted by name (SigsFromTable)
        // Calls a native by its invoke hash (EngineHash(name)); ret has 4 cells.
        std::function<CallStatus(std::uint64_t hash, const std::uint64_t* cells, std::size_t n, std::uint64_t* ret)> call;
        std::function<bool(std::uint64_t hash)> bound;
        PeekString peek;
        std::function<void(const std::string& line)> log;              // console.log
        std::function<std::string(const std::string& args)> trace;      // "trace ..." -> reply, lines split by '\n'
        std::function<std::string()> reload;                            // "reload" -> reply
        std::function<std::uint64_t()> clock;                           // ms
    };
    struct View {
        bool open = false;
        std::vector<Line> lines;          // the visible window, oldest first
        std::size_t above = 0, below = 0; // lines hidden above / below it
        std::string input;
        std::size_t cursor = 0;
        std::vector<std::string> suggestions;
        std::string hint;                 // signature of the native being typed
        std::string notice;               // a recent notice, shown while the console is closed
    };
    static constexpr std::size_t kMaxLines = 400, kDropLines = 100, kPageLines = 8;
    static constexpr int kBuffers = 8, kBufferQwords = 8;
    static constexpr std::uint64_t kNoticeMs = 4000;
    static constexpr int kScriptLinesPerStep = 32;

    explicit Console(Env env);

    // Any thread (the window thread types, the game thread draws).
    bool IsOpen() const;
    void SetOpen(bool open);
    void Toggle();
    void Press(Key k);
    void Type(std::string_view utf8);   // characters below 0x20 are dropped
    void Paste(std::string_view text);  // CR, LF and TAB become spaces
    void Print(const std::string& text, LineKind kind = LineKind::Info);
    void Notify(const std::string& text);  // printed, and shown for a few seconds while the console is closed
    View Snapshot(std::size_t rows) const;

    // Game thread (a tick callback: natives allowed).
    void Submit(const std::string& line);                    // queued as if typed
    void RunScript(const std::vector<std::string>& lines);   // console.run: replaces what is left of the last one
    void Step();                                             // runs what is queued; script lines until a wait
    void Execute(const std::string& line, const char* echo = "> ");  // one line now

    // Tests and the core.
    const std::vector<Value>& Results() const { return results_; }
    std::vector<std::string> Output() const;
    const std::uint64_t* Buffer(int i) const { return buffers_[i]; }
    bool ScriptPending() const;
    const std::vector<Sig>& Natives() const { return env_.natives; }

private:
    void Out(const std::string& text, LineKind kind);  // mu_ held
    void Emit(const std::string& text, LineKind kind = LineKind::Info);
    void Help();
    void Find(const std::string& text);
    void Info(const std::string& what);
    void CallNative(const std::vector<std::string>& tokens);
    bool Lookup(std::string_view word, Value* out, std::string* why);
    bool CallSimple(const char* name, const std::uint64_t* cells, std::size_t n, std::uint64_t* ret, std::string* why);
    std::uint64_t Now() const { return env_.clock ? env_.clock() : 0; }

    Env env_;
    mutable std::mutex mu_;  // everything below up to results_
    bool open_ = false;
    std::deque<Line> lines_;
    std::size_t scroll_ = 0;  // lines scrolled up from the bottom
    LineEdit edit_;
    History history_;
    std::deque<std::string> typed_;  // submitted, not run yet
    std::deque<std::string> script_;
    std::uint64_t resumeAt_ = 0;
    std::string notice_;
    std::uint64_t noticeAt_ = 0;
    mutable std::string suggestKey_;  // Snapshot's last suggestion word and its result
    mutable std::vector<std::string> suggestCache_;

    // game thread only
    std::vector<Value> results_;
    alignas(16) std::uint64_t buffers_[kBuffers][kBufferQwords] = {};
    std::deque<std::string> texts_;  // "text" arguments of the current call
};

}  // namespace shvi::console
