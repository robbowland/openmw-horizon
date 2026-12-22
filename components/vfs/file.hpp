#ifndef OPENMW_COMPONENTS_VFS_FILE_H
#define OPENMW_COMPONENTS_VFS_FILE_H

#include <filesystem>
#include <optional>
#include <string>

#include <components/files/istreamptr.hpp>

namespace VFS
{
    class File
    {
    public:
        virtual ~File() = default;

        virtual Files::IStreamPtr open() = 0;

        virtual std::filesystem::file_time_type getLastModified() const = 0;

        virtual std::string getStem() const = 0;

        /// The file on disk whose whole content this is, or nothing if it is a part of an archive.
        virtual std::optional<std::filesystem::path> getPath() const { return std::nullopt; }
    };
}

#endif
