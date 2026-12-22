#ifndef OPENMW_COMPONENTS_RESOURCE_FILESYSTEMARCHIVE_H
#define OPENMW_COMPONENTS_RESOURCE_FILESYSTEMARCHIVE_H

#include "archive.hpp"
#include "file.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace Loading
{
    class Listener;
}

namespace VFS
{

    class FileSystemArchiveFile : public File
    {
    public:
        /// @param directory The archive's directory, which must outlive this.
        FileSystemArchiveFile(const std::filesystem::path& directory, std::filesystem::path&& relativePath);

        Files::IStreamPtr open() override;

        std::filesystem::file_time_type getLastModified() const override;

        std::string getStem() const override;

        std::optional<std::filesystem::path> getPath() const override { return *mDirectory / mRelativePath; }

    private:
        const std::filesystem::path* mDirectory;
        std::filesystem::path mRelativePath;
    };

    class FileSystemArchive : public Archive
    {
    public:
        /// @param listener Gets the progress for every file found.
        FileSystemArchive(const std::filesystem::path& path, const std::vector<std::string>& ignoredNames,
            Loading::Listener* listener = nullptr);
        FileSystemArchive(const FileSystemArchive&) = delete;
        FileSystemArchive& operator=(const FileSystemArchive&) = delete;

        void listResources(FileMap& out) override;

        bool contains(Path::NormalizedView file) const override;

        std::string getDescription() const override;

    private:
        std::map<VFS::Path::Normalized, FileSystemArchiveFile, std::less<>> mIndex;
        std::filesystem::path mPath;
    };

}

#endif
