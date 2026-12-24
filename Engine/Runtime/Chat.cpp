#include "Runtime/Chat.h"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>
#include <numeric>

#include "Core/Log.h"

namespace nova {
namespace {

std::string Small(std::string_view text) {
    std::string small(text);
    for (char& c : small) {
        c = c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
    }
    return small;
}

bool IsLetter(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }

// Letters to add, remove or exchange to get from one word to the other.
size_t Distance(std::string_view a, std::string_view b) {
    std::vector<size_t> row(b.size() + 1);
    std::iota(row.begin(), row.end(), size_t{0});
    for (size_t i = 1; i <= a.size(); ++i) {
        size_t before = row[0];
        row[0] = i;
        for (size_t j = 1; j <= b.size(); ++j) {
            const size_t keep = before + (a[i - 1] == b[j - 1] ? 0 : 1);
            before = row[j];
            row[j] = std::min({keep, row[j] + 1, row[j - 1] + 1});
        }
    }
    return row.back();
}

// Length of the UTF-8 letter that starts here; 0 = not a valid one.
size_t LetterBytes(std::string_view text) {
    const auto byte = [&](size_t i) { return static_cast<u8>(text[i]); };
    const u8 first = byte(0);
    const size_t length = first < 0x80 ? 1 : first >= 0xC2 && first < 0xE0 ? 2 : (first & 0xF0) == 0xE0 ? 3 : first >= 0xF0 && first < 0xF5 ? 4 : 0;
    if (length == 0 || length > text.size()) {
        return 0;
    }
    for (size_t i = 1; i < length; ++i) {
        if ((byte(i) & 0xC0) != 0x80) {
            return 0;
        }
    }
    return length;
}

} // namespace

std::string CleanMessage(std::string_view text, size_t maxBytes) {
    std::string clean;
    while (!text.empty()) {
        const size_t bytes = LetterBytes(text);
        if (bytes == 0) {
            text.remove_prefix(1);
            continue;
        }
        const u8 first = static_cast<u8>(text[0]);
        if (first >= 0x20 && first != 0x7F) {
            if (clean.size() + bytes > maxBytes) {
                break;
            }
            clean.append(text.substr(0, bytes));
        }
        text.remove_prefix(bytes);
    }
    const size_t begin = clean.find_first_not_of(' ');
    return begin == std::string::npos ? std::string{} : clean.substr(begin, clean.find_last_not_of(' ') - begin + 1);
}

ChatArguments::ChatArguments(std::string_view text) : m_text(text) {
    while (true) {
        const size_t begin = text.find_first_not_of(' ');
        if (begin == std::string_view::npos) {
            return;
        }
        text.remove_prefix(begin);
        const size_t end = std::min(text.find(' '), text.size());
        m_words.emplace_back(text.substr(0, end));
        text.remove_prefix(end);
    }
}

std::optional<f32> ChatArguments::Number(size_t i) const {
    if (i >= m_words.size()) {
        return std::nullopt;
    }
    std::string word = m_words[i];
    std::ranges::replace(word, ',', '.');
    f32 value = 0.0f;
    const auto [end, error] = std::from_chars(word.data(), word.data() + word.size(), value);
    return error == std::errc{} && end == word.data() + word.size() && std::isfinite(value) ? std::optional(value) : std::nullopt;
}

Chat::Chat() {
    AddCommand("help", "[COMMAND]", "lists the commands", [this](const ChatArguments& a) { return Help(a); });
}

void Chat::AddCommand(std::string name, std::string usage, std::string help, Command command) {
    m_commands.push_back({std::move(name), std::move(usage), std::move(help), std::move(command)});
}

const Chat::Entry* Chat::Find(std::string_view name) const {
    const auto found = std::ranges::find(m_commands, name, &Entry::name);
    return found != m_commands.end() ? &*found : nullptr;
}

std::string Chat::Nearest(std::string_view name) const {
    const Entry* best = nullptr;
    size_t least = name.size() <= 3 ? 2 : 3; // more differences than this is another word
    for (const Entry& e : m_commands) {
        const size_t d = e.name.starts_with(name) ? 0 : Distance(name, e.name);
        if (d < least) {
            least = d;
            best = &e;
        }
    }
    return best ? best->name : std::string{};
}

Chat::Answer Chat::Help(const ChatArguments& arguments) {
    if (arguments.Count() > 0) {
        std::string name = Small(arguments.Word(0));
        name.erase(0, name.find_first_not_of("-/"));
        const Entry* e = Find(name);
        return e ? Answer{std::format("-{}{}{}: {}", e->name, e->usage.empty() ? "" : " ", e->usage, e->help)}
                 : Bad(std::format("There is no command -{}", name));
    }
    for (const Entry& e : m_commands) {
        Say(std::format("-{}{}{}: {}", e.name, e.usage.empty() ? "" : " ", e.usage, e.help));
    }
    return {};
}

void Chat::Say(std::string text, Tone tone) {
    NOVA_LOG_INFO("Chat: {}", text);
    m_lines.push_back({std::move(text), tone, m_seconds});
    if (m_lines.size() > kMaxLines) {
        m_lines.erase(m_lines.begin());
    }
}

void Chat::Enter(std::string_view typed) {
    const std::string message = CleanMessage(typed);
    if (message.empty()) {
        return;
    }
    if (m_history.empty() || m_history.back() != message) {
        m_history.push_back(message);
        if (m_history.size() > 50) {
            m_history.erase(m_history.begin());
        }
    }
    // "-5 degrees" is talk, "-editor" is not.
    if (message.size() < 2 || (message[0] != '-' && message[0] != '/') || !IsLetter(message[1])) {
        if (m_talk) {
            m_talk(message);
        } else {
            Say(message, Tone::Talk);
        }
        return;
    }
    const size_t space = std::min(message.find(' '), message.size());
    const std::string name = Small(std::string_view(message).substr(1, space - 1));
    const Entry* e = Find(name);
    if (!e) {
        const std::string nearest = Nearest(name);
        Say(nearest.empty() ? std::format("There is no command -{} (-help lists them)", name)
                            : std::format("There is no command -{}. Did you mean -{}?", name, nearest),
            Tone::Error);
        return;
    }
    const Command run = e->run; // it may add commands
    Answer answer = run(ChatArguments(std::string_view(message).substr(space)));
    if (!answer.text.empty()) {
        Say(std::move(answer.text), answer.tone);
    }
}

std::vector<std::string> Chat::CommandNames() const {
    std::vector<std::string> names;
    for (const Entry& e : m_commands) {
        names.push_back("-" + e.name);
    }
    std::ranges::sort(names);
    return names;
}

} // namespace nova
