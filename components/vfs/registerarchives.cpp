#include "registerarchives.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <exception>
#include <filesystem>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>
#include <vector>

#include <components/debug/debuglog.hpp>
#include <components/loadinglistener/loadinglistener.hpp>

#include <components/vfs/bsaarchive.hpp>
#include <components/vfs/filesystemarchive.hpp>
#include <components/vfs/manager.hpp>

namespace VFS
{
    namespace
    {
        void logInvalidIgnoredNames(const std::vector<std::string>& ignoredNames)
        {
            for (std::string_view name : ignoredNames)
            {
                std::string_view base = name;
                if (base.ends_with('/'))
                    base.remove_suffix(1);

                if (base.empty() || base.find('/') != std::string_view::npos)
                    Log(Debug::Warning) << "Ignored data name \"" << name
                                        << "\" can't match anything: a single file or directory name is expected";
            }
        }
    }

    void registerArchives(VFS::Manager* vfs, const Files::Collections& collections,
        const std::vector<std::string>& archives, bool useLooseFiles, const std::vector<std::string>& ignoredNames,
        const ToUTF8::StatelessUtf8Encoder* encoder, Loading::Listener* listener)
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
                if (listener != nullptr)
                    listener->increaseProgress();
            }
            else
            {
                throw std::runtime_error("Archive '" + *archive + "' not found");
            }
        }

        if (useLooseFiles)
        {
            logInvalidIgnoredNames(ignoredNames);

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
            // order throws, as before. The listener pumps the window's events and draws the loading logo, so it stays
            // on this thread: the scanners only count the files they find, and this thread passes the count on.
            struct FoundCounter final : Loading::Listener
            {
                std::atomic<std::size_t>& mFound;
                explicit FoundCounter(std::atomic<std::size_t>& found)
                    : mFound(found)
                {
                }
                void increaseProgress(std::size_t increase = 1) override { mFound += increase; }
            };
            std::atomic<std::size_t> found{ 0 };
            FoundCounter counter(found);
            std::vector<std::unique_ptr<FileSystemArchive>> scanned(dirs.size());
            std::vector<std::exception_ptr> errors(dirs.size());
            std::atomic<std::size_t> next{ 0 };
            std::atomic<std::size_t> running{ 0 };
            const auto scan = [&] {
                for (std::size_t i = next++; i < dirs.size(); i = next++)
                {
                    try
                    {
                        scanned[i] = std::make_unique<FileSystemArchive>(dirs[i], ignoredNames, &counter);
                    }
                    catch (...)
                    {
                        errors[i] = std::current_exception();
                    }
                }
                --running;
            };
            const std::size_t threads
                = std::min<std::size_t>(std::clamp(std::thread::hardware_concurrency(), 1u, 8u), dirs.size());
            std::vector<std::thread> helpers;
            running = threads;
            for (std::size_t t = 0; t < threads; ++t)
                helpers.emplace_back(scan);
            std::size_t reported = 0;
            while (listener != nullptr && running > 0)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
                const std::size_t now = found;
                if (now > reported)
                {
                    listener->increaseProgress(now - reported);
                    reported = now;
                }
            }
            for (std::thread& helper : helpers)
                helper.join();
            if (listener != nullptr && found > reported)
                listener->increaseProgress(found - reported);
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
