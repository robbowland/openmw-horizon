#include "mappedfile.hpp"

#include <utility>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace Files
{
#ifdef _WIN32
    MappedFile::MappedFile(const std::filesystem::path& /*path*/) {}

    MappedFile::~MappedFile() = default;
#else
    MappedFile::MappedFile(const std::filesystem::path& path)
    {
        const int file = open(path.c_str(), O_RDONLY | O_CLOEXEC);
        if (file == -1)
            return;
        struct stat info;
        if (fstat(file, &info) == 0 && info.st_size > 0)
        {
            const std::size_t size = static_cast<std::size_t>(info.st_size);
            void* const data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE, file, 0);
            if (data != MAP_FAILED)
                mData = { static_cast<unsigned char*>(data), size };
        }
        // The mapping outlives it: thousands of textures would run out of open files otherwise.
        close(file);
    }

    MappedFile::~MappedFile()
    {
        if (!mData.empty())
            munmap(mData.data(), mData.size());
    }
#endif

    MappedFile::MappedFile(MappedFile&& other) noexcept
        : mData(std::exchange(other.mData, {}))
    {
    }
}
