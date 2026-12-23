#ifndef OPENMW_COMPONENTS_SCENEUTIL_FREESPACE_H
#define OPENMW_COMPONENTS_SCENEUTIL_FREESPACE_H

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <map>
#include <optional>

namespace SceneUtil
{
    /// The free stretches of a buffer.
    class FreeSpace
    {
    public:
        explicit FreeSpace(std::size_t size)
            : mSize(size)
            , mEnds{ { 0, size } }
        {
        }

        std::optional<std::size_t> take(std::size_t size)
        {
            const auto found = std::ranges::find_if(
                mEnds, [&](const auto& stretch) { return stretch.second - stretch.first >= size; });
            if (found == mEnds.end())
                return std::nullopt;
            const auto [begin, end] = *found;
            mEnds.erase(found);
            if (begin + size != end)
                mEnds.emplace(begin + size, end);
            return begin;
        }

        void give(std::size_t begin, std::size_t size)
        {
            if (size == 0)
                return;
            std::size_t end = begin + size;
            auto next = mEnds.lower_bound(begin);
            if (next != mEnds.end() && next->first == end)
            {
                end = next->second;
                next = mEnds.erase(next);
            }
            if (next != mEnds.begin() && std::prev(next)->second == begin)
                std::prev(next)->second = end;
            else
                mEnds.emplace(begin, end);
        }

        std::size_t getSize() const { return mSize; }
        bool isWhole() const { return mEnds.size() == 1 && mEnds.begin()->second - mEnds.begin()->first == mSize; }

    private:
        std::size_t mSize;
        std::map<std::size_t, std::size_t> mEnds;
    };
}

#endif
