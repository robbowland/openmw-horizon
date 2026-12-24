#ifndef OPENMW_MECHANICS_BLOW_H
#define OPENMW_MECHANICS_BLOW_H

#include <optional>
#include <span>
#include <string>

#include <osg/Vec3f>

#include "weaponpath.hpp"

namespace MWMechanics
{
    /// The flesh round one bone.
    struct BodyPart
    {
        std::string mBone;
        osg::Vec3f mFrom;
        osg::Vec3f mTo;
        float mGirth; // from the bone to the skin
    };

    /// Where on a body a blow lands.
    struct BlowSpot
    {
        osg::Vec3f mPosition;
        osg::Vec3f mDirection; // the way the weapon goes there, unit length, or zero if unknown
        std::string mBone; // empty if unknown
    };

    /// The first spot of the body that a weapon on this path touches; a hand or a forearm only if the weapon gets no
    /// further. If it touches none, the one it comes closest to: the game grants a blow more reach than the weapon has.
    std::optional<BlowSpot> findBlowSpot(std::span<const WeaponLine> path, std::span<const BodyPart> body);

    /// The fist, claw or jaws of a body without a weapon that are nearest to the middle of the other.
    std::optional<WeaponLine> findStrikingLimb(std::span<const BodyPart> attacker, std::span<const BodyPart> victim);
}

#endif
