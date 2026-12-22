#include <components/files/mappedfile.hpp>
#include <components/testing/util.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string_view>

namespace
{
    using Files::MappedFile;

    std::string_view toView(const MappedFile& file)
    {
        return { reinterpret_cast<const char*>(file.getData().data()), file.getData().size() };
    }

#ifndef _WIN32
    TEST(FilesMappedFileTest, dataIsTheFileAndWritesStayInTheCopy)
    {
        const std::filesystem::path path = TestingOpenMW::outputFilePath("mapped_file");
        std::ofstream(path, std::ios::binary) << "content";

        const MappedFile file(path);
        EXPECT_EQ(toView(file), "content");
        file.getData()[0] = 'C';
        EXPECT_EQ(toView(file), "Content");
        EXPECT_EQ(toView(MappedFile(path)), "content");
    }
#endif

    TEST(FilesMappedFileTest, dataIsEmptyForAMissingFile)
    {
        EXPECT_TRUE(MappedFile(TestingOpenMW::outputFilePath("missing_mapped_file")).getData().empty());
    }
}
