#pragma once

#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "Core/Types.h"

namespace nova {

// The words of a command after its name, read one after the other.
class ChatArguments {
public:
    explicit ChatArguments(std::string_view text);

    [[nodiscard]] size_t Count() const { return m_words.size(); }
    [[nodiscard]] std::string_view Word(size_t i) const { return i < m_words.size() ? std::string_view(m_words[i]) : std::string_view{}; }
    [[nodiscard]] std::optional<f32> Number(size_t i) const; // "2.5" or, with a decimal comma, "2,5"
    [[nodiscard]] const std::string& Text() const { return m_text; } // all of it as it was typed

private:
    std::string m_text;
    std::vector<std::string> m_words;
};

// What is said and done in the game (T): lines, and commands that start with '-' or '/'. Knows nothing
// about how it looks (Editor/ChatPanel.h) or what the commands do: whoever owns something adds them.
class Chat {
public:
    static constexpr size_t kMaxLetters = 240; // bytes of one message
    static constexpr size_t kMaxLines = 200;

    enum class Tone : u8 { Talk, Info, Good, Error };
    struct Line {
        std::string text;
        Tone tone = Tone::Talk;
        f64 at = 0.0; // seconds
    };
    // Does the work and says how it went; an empty answer says nothing.
    struct Answer {
        std::string text;
        Tone tone = Tone::Info;
    };
    static Answer Good(std::string text) { return {std::move(text), Tone::Good}; }
    static Answer Bad(std::string text) { return {std::move(text), Tone::Error}; }
    using Command = std::function<Answer(const ChatArguments&)>;

    Chat();

    // `usage` = the arguments ("X Z"), `help` = one line. The name is written without '-', in small letters.
    void AddCommand(std::string name, std::string usage, std::string help, Command command);
    // Where what is not a command goes. Unset: nowhere but into the lines.
    void SetTalk(std::function<void(const std::string&)> talk) { m_talk = std::move(talk); }

    void Update(f64 deltaSeconds) { m_seconds += deltaSeconds; }
    void Say(std::string text, Tone tone = Tone::Info);
    // What was typed, as Enter sends it.
    void Enter(std::string_view typed);

    [[nodiscard]] bool IsOpen() const { return m_open; }
    void Open() { m_open = true; }
    void Close() { m_open = false; }

    void Clear() { m_lines.clear(); }
    [[nodiscard]] std::span<const Line> Lines() const { return m_lines; }
    [[nodiscard]] f64 Seconds() const { return m_seconds; }
    [[nodiscard]] const std::vector<std::string>& History() const { return m_history; } // newest last
    [[nodiscard]] std::vector<std::string> CommandNames() const;                       // with the '-'

private:
    struct Entry {
        std::string name, usage, help;
        Command run;
    };
    [[nodiscard]] const Entry* Find(std::string_view name) const;
    [[nodiscard]] std::string Nearest(std::string_view name) const; // to what was mistyped; empty = nothing like it
    Answer Help(const ChatArguments& arguments) ;

    std::vector<Line> m_lines;
    std::vector<Entry> m_commands;
    std::vector<std::string> m_history;
    std::function<void(const std::string&)> m_talk;
    f64 m_seconds = 0.0;
    bool m_open = false;
};

// A message as others may see it: no control characters, whole UTF-8 letters, not longer than allowed.
[[nodiscard]] std::string CleanMessage(std::string_view text, size_t maxBytes = Chat::kMaxLetters);

} // namespace nova
