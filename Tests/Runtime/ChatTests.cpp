#include <catch2/catch_test_macros.hpp>

#include "Runtime/Chat.h"

using namespace nova;

TEST_CASE("Chat runs commands whatever the case and the sign before them", "[chat]") {
    Chat chat;
    int opened = 0;
    chat.AddCommand("editor", "", "opens the editor", [&](const ChatArguments&) {
        ++opened;
        return Chat::Good("Editor");
    });
    chat.Enter("-Editor");
    chat.Enter("/EDITOR");
    chat.Enter("  -editor  ");
    CHECK(opened == 3);
    REQUIRE(chat.Lines().size() == 3);
    CHECK(chat.Lines()[0].text == "Editor");
    CHECK(chat.Lines()[0].tone == Chat::Tone::Good);
}

TEST_CASE("Chat hands commands their arguments", "[chat]") {
    Chat chat;
    std::optional<f32> x, z, none;
    std::string text;
    chat.AddCommand("tp", "X Z", "goes there", [&](const ChatArguments& a) {
        x = a.Number(0);
        z = a.Number(1);
        none = a.Number(2);
        text = a.Word(3);
        return Chat::Answer{};
    });
    chat.Enter("-tp 2,5  -10.25 six seven");
    CHECK(x == 2.5f);
    CHECK(z == -10.25f);
    CHECK_FALSE(none);
    CHECK(text == "seven");
    CHECK(chat.Lines().empty()); // an empty answer says nothing
}

TEST_CASE("Chat tells talk from commands and helps with mistyped ones", "[chat]") {
    Chat chat;
    std::string said;
    chat.SetTalk([&](const std::string& t) { said = t; });
    chat.AddCommand("editor", "", "opens the editor", [](const ChatArguments&) { return Chat::Answer{}; });
    chat.Enter("Héllo, wörld – ça va?");
    CHECK(said == "Héllo, wörld – ça va?");
    chat.Enter("-5 degrees today");
    CHECK(said == "-5 degrees today");
    chat.Enter("-edtor");
    REQUIRE(chat.Lines().size() == 1);
    CHECK(chat.Lines()[0].text.find("-editor") != std::string::npos);
    CHECK(chat.Lines()[0].tone == Chat::Tone::Error);
    chat.Enter("-zzzzzzzz");
    CHECK(chat.Lines()[1].text.find("-help") != std::string::npos);
    chat.Enter("-help");
    CHECK(chat.Lines().size() == 4); // help and editor
    CHECK(chat.History().size() == 5);
    chat.Enter("   ");
    CHECK(chat.History().size() == 5);
}

TEST_CASE("Messages are cleaned before anyone sees them", "[chat]") {
    CHECK(CleanMessage("a\x01\n\tb\x7F") == "ab");
    CHECK(CleanMessage("ab\xFF\xC3") == "ab"); // broken UTF-8
    CHECK(CleanMessage("\xC5\x91\xC5\x91\xC5\x91", 5) == "\xC5\x91\xC5\x91"); // cut between letters
    Chat chat;
    for (int i = 0; i < 500; ++i) {
        chat.Say("line");
    }
    CHECK(chat.Lines().size() == Chat::kMaxLines);
}
