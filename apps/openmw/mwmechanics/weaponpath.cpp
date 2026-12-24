#include "weaponpath.hpp"

#include <algorithm>
#include <cmath>

#include "../mwphysics/raycasting.hpp"
#include "../mwworld/class.hpp"

namespace MWMechanics
{
    namespace
    {
        // A weapon turns up to 30 degrees in a slow frame. Looking along it this often finds what it passed on the way.
        constexpr float sStep = 0.15f; // radians

        constexpr int sSolid = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap
            | MWPhysics::CollisionType_Door | MWPhysics::CollisionType_Actor;

        osg::Vec3f between(const osg::Vec3f& from, const osg::Vec3f& to, float share)
        {
            return from + (to - from) * share;
        }
    }

    std::optional<WeaponContact> WeaponPath::follow(
        const WeaponLine& line, const MWWorld::ConstPtr& actor, const MWPhysics::RayCastingInterface& rayCasting)
    {
        const WeaponLine last = mLines.empty() ? line : mLines.back();
        mLines.push_back(line);
        osg::Vec3f was = last.mTip - last.mGrip;
        osg::Vec3f is = line.mTip - line.mGrip;
        was.normalize();
        is.normalize();
        const int steps = 1 + static_cast<int>(std::acos(std::clamp(was * is, -1.f, 1.f)) / sStep);
        for (int step = 1; step <= steps; ++step)
        {
            const float share = static_cast<float>(step) / steps;
            const osg::Vec3f grip = between(last.mGrip, line.mGrip, share);
            const osg::Vec3f tip = between(last.mTip, line.mTip, share);
            const MWPhysics::RayCastingResult hit = rayCasting.castRay(grip, tip, { actor }, {}, sSolid);
            if (!hit.mHit)
                continue;
            if (!hit.mHitObject.isEmpty() && hit.mHitObject.getClass().isActor())
                return std::nullopt;
            const float along = (hit.mHitPos - grip).length() / (tip - grip).length();
            osg::Vec3f motion = between(line.mGrip, line.mTip, along) - between(last.mGrip, last.mTip, along);
            motion.normalize();
            return WeaponContact{ hit.mHitObject, hit.mHitPos, hit.mHitNormal, along, motion };
        }
        return std::nullopt;
    }
}
