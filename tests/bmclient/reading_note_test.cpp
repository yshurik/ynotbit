// The note of which object is being read (bmc/reading_note.h), as one run leaves it for the next.
#include <bmc/path.h>
#include <bmc/reading_note.h>
#include <bmc/test.h>
#include <filesystem>
#include <string>

using bmc::ReadingNote;

TEST(reading_note) {
    const auto dir = bmc::test::tempDir();
    const std::string name = dir + "/reading";
    const auto file = bmc::path(name);
    const std::string a(64, 'a'), b = std::string(32, '0') + std::string(32, 'f');
    // No file: nothing was being read.
    CHECK_EQ(ReadingNote(file).left(), std::string());
    {
        ReadingNote run(file);
        CHECK_EQ(run.left(), std::string());
        run.begin(a);
        // A program that ends here has left its note: the file has it while `run` still holds it.
        CHECK_EQ(ReadingNote(file).left(), a);
        CHECK_EQ(bmc::test::readFile(name), bmc::bytesOf(a));
        run.end();
        CHECK_EQ(ReadingNote(file).left(), std::string());
        CHECK_EQ(bmc::test::readFile(name), bmc::bytesOf(std::string(64, ' ')));
        run.begin(a);
        run.end();
        run.begin(b);
        CHECK_EQ(ReadingNote(file).left(), b);
    }
    // What the next run finds is still there after it asked, until it reads something itself.
    ReadingNote next(file);
    CHECK_EQ(next.left(), b);
    CHECK_EQ(ReadingNote(file).left(), b);
    // Text that is no hash was never written here.
    bmc::test::writeFile(name, bmc::bytesOf("abc"));
    CHECK_EQ(ReadingNote(file).left(), std::string());
    bmc::test::writeFile(name, bmc::bytesOf(std::string(64, 'g')));
    CHECK_EQ(ReadingNote(file).left(), std::string());
    // A folder where the file should be: reading goes on without the note.
    const auto folder = bmc::path(dir + "/folder");
    std::filesystem::create_directory(folder);
    ReadingNote blocked(folder);
    CHECK_EQ(blocked.left(), std::string());
    blocked.begin(a);
    blocked.end();
    CHECK(std::filesystem::is_directory(folder));
}
