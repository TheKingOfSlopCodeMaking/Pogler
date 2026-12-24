#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>

#include "Platform/AudioFile.h"

using namespace nova;

TEST_CASE("The menu's song decodes from start to end and again", "[platform][menu][audio]") {
    const auto path = std::filesystem::path(NOVA_PROJECT_DIR) / "UI" / "backround_song.mp3";
    if (!std::filesystem::exists(path)) {
        SKIP("the menu's song is not part of the repository");
    }
    auto file = AudioFile::Open(path);
    REQUIRE(file.has_value());
    AudioFile& song = **file;
    CHECK(song.Channels() == 2);
    CHECK(song.SampleRate() == 48000);

    const auto readAll = [&] {
        size_t samples = 0;
        int loudest = 0;
        for (;;) {
            const auto piece = song.Read();
            REQUIRE(piece.has_value());
            if (piece->empty()) {
                break;
            }
            samples += piece->size();
            loudest = std::max(loudest, std::abs(static_cast<int>(*std::ranges::max_element(*piece))));
        }
        return std::pair{samples, loudest};
    };
    const auto first = readAll();
    CHECK(first.first > size_t{2} * 48000 * 60); // more than a minute
    CHECK(first.second > 3000);                  // and not silence
    CHECK(song.Read()->empty());                 // stays at the end
    REQUIRE(song.Rewind().has_value());
    const auto second = readAll();
    CHECK(second.first > first.first * 99 / 100);
}

TEST_CASE("A missing or broken sound file is an error, not a crash", "[platform][menu][audio]") {
    CHECK_FALSE(AudioFile::Open("no_such_song.mp3").has_value());
    const auto path = std::filesystem::temp_directory_path() / "nova_not_a_song.mp3";
    std::ofstream(path) << "this is not music";
    CHECK_FALSE(AudioFile::Open(path).has_value());
    std::filesystem::remove(path);
}
