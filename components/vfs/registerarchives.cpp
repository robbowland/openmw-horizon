#include "registerarchives.hpp"

#include <algorithm>
#include <atomic>
#include <exception>
#include <filesystem>
#include <memory>
#include <set>
#include <stdexcept>
#include <thread>
#include <vector>

#include <components/debug/debuglog.hpp>

#include <components/vfs/bsaarchive.hpp>
#include <components/vfs/filesystemarchive.hpp>
#include <components/vfs/manager.hpp>

namespace VFS
{

    void registerArchives(VFS::Manager* vfs, const Files::Collections& collections,
        const std::vector<std::string>& archives, bool useLooseFiles, const ToUTF8::StatelessUtf8Encoder* encoder)
    {
        const Files::PathContainer& dataDirs = collections.getPaths();

        for (std::vector<std::string>::const_iterator archive = archives.begin(); archive != archives.end(); ++archive)
        {
            if (collections.doesExist(*archive))
            {
                // Last BSA has the highest priority
                const auto archivePath = collections.getPath(*archive);
                Log(Debug::Info) << "Adding BSA archive " << archivePath;
                vfs->addArchive(makeBsaArchive(archivePath, encoder));
            }
            else
            {
                throw std::runtime_error("Archive '" + *archive + "' not found");
            }
        }

        if (useLooseFiles)
        {
            std::set<std::filesystem::path> seen;
            std::vector<std::filesystem::path> dirs;
            for (const auto& dataDir : dataDirs)
            {
                if (seen.insert(dataDir).second)
                    dirs.push_back(dataDir);
                else
                    Log(Debug::Info) << "Ignoring duplicate data directory " << dataDir;
            }
            // Scanning the folders is most of the time with many data directories (local: 1,747 took 8 s on one
            // thread): scan them on several threads, then add them in their order. The first folder that fails in that
            // order throws, as before.
            std::vector<std::unique_ptr<FileSystemArchive>> scanned(dirs.size());
            std::vector<std::exception_ptr> errors(dirs.size());
            std::atomic<std::size_t> next{ 0 };
            const auto scan = [&] {
                for (std::size_t i = next++; i < dirs.size(); i = next++)
                {
                    try
                    {
                        scanned[i] = std::make_unique<FileSystemArchive>(dirs[i]);
                    }
                    catch (...)
                    {
                        errors[i] = std::current_exception();
                    }
                }
            };
            const std::size_t threads
                = std::min<std::size_t>(std::clamp(std::thread::hardware_concurrency(), 1u, 8u), dirs.size());
            std::vector<std::thread> helpers;
            for (std::size_t t = 1; t < threads; ++t)
                helpers.emplace_back(scan);
            scan();
            for (std::thread& helper : helpers)
                helper.join();
            for (std::size_t i = 0; i < dirs.size(); ++i)
            {
                if (errors[i])
                    std::rethrow_exception(errors[i]);
                Log(Debug::Info) << "Adding data directory " << dirs[i];
                // Last data dir has the highest priority
                vfs->addArchive(std::move(scanned[i]));
            }
        }

        vfs->buildIndex();
    }

}
