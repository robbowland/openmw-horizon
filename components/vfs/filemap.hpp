#ifndef OPENMW_COMPONENTS_VFS_FILEMAP_H
#define OPENMW_COMPONENTS_VFS_FILEMAP_H

#include <functional>
#include <map>

namespace VFS
{
    class File;

    namespace Path
    {
        class NormalizedView;
    }

    /// The names belong to the archives: a large mod list has over a million files.
    using FileMap = std::map<Path::NormalizedView, File*, std::less<>>;
}

#endif
