#include <components/testing/util.hpp>
#include <components/vfs/filemap.hpp>
#include <components/vfs/filesystemarchive.hpp>
#include <components/vfs/manager.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <vector>

namespace VFS
{
    namespace
    {
        using namespace testing;

        void createFile(const std::filesystem::path& path)
        {
            std::filesystem::create_directories(path.parent_path());
            std::ofstream file(path);
        }

        std::vector<std::string> listResources(FileSystemArchive& archive)
        {
            FileMap files;
            archive.listResources(files);
            std::vector<std::string> result;
            for (const auto& [path, file] : files)
                result.emplace_back(path.value());
            return result;
        }

        struct VFSFileSystemArchiveTest : Test
        {
            const std::filesystem::path mDir = TestingOpenMW::currentTestDirPath();

            VFSFileSystemArchiveTest()
            {
                createFile(mDir / ".DS_Store");
                createFile(mDir / ".git" / "HEAD");
                createFile(mDir / "music" / ".git");
                createFile(mDir / "music" / "track.mp3");
            }
        };

        TEST_F(VFSFileSystemArchiveTest, shouldListAllFilesWhenNothingIsIgnored)
        {
            FileSystemArchive archive(mDir, {});
            EXPECT_THAT(listResources(archive), ElementsAre(".ds_store", ".git/head", "music/.git", "music/track.mp3"));
        }

        TEST_F(VFSFileSystemArchiveTest, shouldSkipOnlyFilesForIgnoredNameWithoutTrailingSlash)
        {
            FileSystemArchive archive(mDir, { ".git" });
            EXPECT_THAT(listResources(archive), ElementsAre(".ds_store", ".git/head", "music/track.mp3"));
        }

        TEST_F(VFSFileSystemArchiveTest, shouldSkipOnlyDirectoriesForIgnoredNameWithTrailingSlash)
        {
            FileSystemArchive archive(mDir, { ".git/" });
            EXPECT_THAT(listResources(archive), ElementsAre(".ds_store", "music/.git", "music/track.mp3"));
        }

        TEST_F(VFSFileSystemArchiveTest, shouldOpenFileUnderItsNameOnDisk)
        {
            const std::filesystem::path path = mDir / "Music" / "Battle" / u8"Ald\u2019ruhn Theme.MP3";
            std::filesystem::create_directories(path.parent_path());
            std::ofstream(path) << "tune";
            Manager vfs;
            vfs.addArchive(std::make_unique<FileSystemArchive>(mDir, std::vector<std::string>{}));
            vfs.buildIndex();
            constexpr Path::NormalizedView name("music/battle/ald\u2019ruhn theme.mp3");
            EXPECT_EQ(std::string(std::istreambuf_iterator<char>(*vfs.get(name)), {}), "tune");
            ASSERT_TRUE(vfs.getPath(name).has_value());
            EXPECT_TRUE(std::filesystem::equivalent(*vfs.getPath(name), path));
            EXPECT_EQ(vfs.getStem(name), "Ald\u2019ruhn Theme");
        }

        TEST_F(VFSFileSystemArchiveTest, shouldMatchIgnoredNamesCaseInsensitively)
        {
            FileSystemArchive archive(mDir, { ".ds_store" });
            EXPECT_THAT(listResources(archive), ElementsAre(".git/head", "music/.git", "music/track.mp3"));
        }
    }
}
