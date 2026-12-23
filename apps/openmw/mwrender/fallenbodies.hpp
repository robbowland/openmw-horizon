#ifndef OPENMW_MWRENDER_FALLENBODIES_H
#define OPENMW_MWRENDER_FALLENBODIES_H

#include <algorithm>
#include <cmath>
#include <optional>
#include <vector>

#include <osg/Vec2f>
#include <osg/Vec3f>

namespace MWWorld
{
    class Ptr;
}

namespace MWRender
{
    /// The dead lying near a place, as rods with a thickness laid along their bones. Bodies have no collision once
    /// they lie still, so a foot finds them here instead of sinking through.
    class FallenBodies
    {
    public:
        struct Rod
        {
            osg::Vec3f mFrom;
            osg::Vec3f mTo;
            float mRadius;
        };

        /// Look again for the dead within reach of a step, four times a second.
        void update(const osg::Vec3f& position, float duration);

        /// The height of the highest rod under a sole at a place, in the world; none where nobody lies.
        std::optional<float> top(const osg::Vec2f& at) const { return top(mRods, at); }

        static std::optional<float> top(const std::vector<Rod>& rods, const osg::Vec2f& at)
        {
            constexpr float sole = 3.f; // half its width
            std::optional<float> highest;
            for (const Rod& rod : rods)
            {
                const osg::Vec2f along(rod.mTo.x() - rod.mFrom.x(), rod.mTo.y() - rod.mFrom.y());
                const osg::Vec2f off = at - osg::Vec2f(rod.mFrom.x(), rod.mFrom.y());
                const float share = std::clamp(off * along / std::max(along.length2(), 1e-3f), 0.f, 1.f);
                const float away = (off - along * share).length();
                const float reach = rod.mRadius + sole;
                if (away >= reach)
                    continue;
                const float height = rod.mFrom.z() + (rod.mTo.z() - rod.mFrom.z()) * share
                    + std::sqrt(reach * reach - away * away) - sole;
                highest = std::max(highest.value_or(height), height);
            }
            return highest;
        }

    private:
        std::vector<Rod> mRods;
        float mWait = 0.f;
    };
}

#endif
