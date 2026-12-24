#ifndef OPENMW_MECHANICS_WEAPONPATH_H
#define OPENMW_MECHANICS_WEAPONPATH_H

#include <optional>
#include <vector>

#include <osg/Vec3f>

#include "../mwworld/ptr.hpp"

namespace MWPhysics
{
    class RayCastingInterface;
}

namespace MWMechanics
{
    /// A weapon as it is held: from the hand to its far end.
    struct WeaponLine
    {
        osg::Vec3f mGrip;
        osg::Vec3f mTip;
    };

    /// Something solid that a swinging weapon has run into.
    struct WeaponContact
    {
        MWWorld::Ptr mObject; // empty for terrain
        osg::Vec3f mPosition;
        osg::Vec3f mNormal;
        float mAlong; // where on the weapon: 0 at the grip, 1 at the tip
        osg::Vec3f mMotion; // the way that spot of the weapon goes, unit length, or zero if it rests
    };

    /// Follows a weapon through a swing.
    class WeaponPath
    {
    public:
        /// Goes on to where the weapon is now. Returns the first wall, rock or door that it cut into since the last
        /// call. A body in front of it takes the blow instead.
        std::optional<WeaponContact> follow(
            const WeaponLine& line, const MWWorld::ConstPtr& actor, const MWPhysics::RayCastingInterface& rayCasting);

        /// Where the weapon has been since the swing began.
        const std::vector<WeaponLine>& getLines() const { return mLines; }

        void reset() { mLines.clear(); }

    private:
        std::vector<WeaponLine> mLines;
    };
}

#endif
