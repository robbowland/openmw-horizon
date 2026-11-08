#ifndef COMPONENTS_LOADINGLISTENER_REPORTER_H
#define COMPONENTS_LOADINGLISTENER_REPORTER_H

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <mutex>

namespace Loading
{
    class Listener;

    class Reporter
    {
    public:
        void addTotal(std::size_t value);

        void addProgress(std::size_t value);

        void complete();

        void wait(Listener& listener) const;

        /// Whether someone waits for the work (a loading screen): background work may then take more threads
        bool isWaited() const { return mWaited; }

    private:
        std::size_t mProgress = 0;
        std::size_t mTotal = 0;
        bool mDone = false;
        mutable std::atomic<bool> mWaited{ false };
        mutable std::mutex mMutex;
        mutable std::condition_variable mUpdated;
    };
}

#endif
