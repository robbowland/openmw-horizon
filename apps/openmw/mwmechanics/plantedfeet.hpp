#ifndef OPENMW_MWMECHANICS_PLANTEDFEET_H
#define OPENMW_MWMECHANICS_PLANTEDFEET_H

#include <algorithm>
#include <cmath>

#include <osg/Math>

namespace MWMechanics
{
    /// The feet of a standing actor whose body turns over them. They stay where they stand through small turns and step
    /// after the body once it has turned away far enough (animation systems call this turning in place; Unreal Engine's
    /// sample game Lyra keeps the same angle as its root yaw offset).
    class PlantedFeet
    {
    public:
        /// The angle covered by one pair of steps in the turning animations.
        static constexpr float sStepAngle = 30.f;
        static constexpr float sFurthest = 45.f;

        /// @param legs angle of the legs from the body, to the left; updated
        /// @param rotation turn of the body in this frame, to the right
        /// @return turn of the feet in this frame, to the right; exactly 0 while they stand
        float turn(float& legs, float rotation, float duration)
        {
            const float furthest = osg::DegreesToRadians(sFurthest);
            const float turned = legs + rotation;
            if (std::abs(turned) > osg::DegreesToRadians(sStepAngle))
                mStepping = true;

            legs = std::clamp(turned, -furthest, furthest);
            if (mStepping)
            {
                // two steps in about 0.4 seconds, quicker the further the body is ahead
                const float speed = std::max(osg::DegreesToRadians(60.f), 4.f * std::abs(legs));
                legs = std::copysign(std::max(std::abs(legs) - speed * duration, 0.f), legs);
                mStepping = legs != 0.f;
            }
            return turned - legs;
        }

    private:
        bool mStepping = false;
    };
}

#endif
