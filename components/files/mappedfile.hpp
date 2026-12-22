#ifndef OPENMW_COMPONENTS_FILES_MAPPEDFILE_H
#define OPENMW_COMPONENTS_FILES_MAPPEDFILE_H

#include <filesystem>
#include <span>

namespace Files
{
    /// A file's bytes as memory. The system reads them from the file when they are used and may drop them again, so
    /// they take no memory something else needs. Writing to them changes only this copy, never the file.
    /// The file may be replaced while it is mapped but must not be shortened in place: reading past its new end
    /// crashes.
    class MappedFile
    {
    public:
        /// Leaves the data empty if the file is empty or can't be mapped. Always so on Windows, where a mapped file
        /// could not be replaced while the game runs.
        explicit MappedFile(const std::filesystem::path& path);
        MappedFile(MappedFile&& other) noexcept;
        MappedFile(const MappedFile&) = delete;
        MappedFile& operator=(const MappedFile&) = delete;
        ~MappedFile();

        std::span<unsigned char> getData() const { return mData; }

    private:
        std::span<unsigned char> mData;
    };
}

#endif
