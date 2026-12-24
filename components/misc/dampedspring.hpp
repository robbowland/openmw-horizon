#ifndef OPENMW_COMPONENTS_MISC_DAMPEDSPRING_H
#define OPENMW_COMPONENTS_MISC_DAMPEDSPRING_H

#include <algorithm>
#include <cmath>
#include <numbers>

namespace Misc
{
    /// One time step of a damped spring, solved exactly, so a swing is the same at 30 and at 120 frames a second.
    /// The same step serves every axis of a vector.
    class DampedSpringStep
    {
    public:
        /// @param frequency swings a second, undamped
        /// @param damping 1 comes back without passing the middle, 0 swings for ever
        DampedSpringStep(float frequency, float damping, float seconds)
        {
            const float pace = 2.f * std::numbers::pi_v<float> * frequency;
            const float decay = damping * pace;
            const float swing = pace * std::sqrt(std::max(0.f, 1.f - damping * damping));
            const float left = std::exp(-decay * seconds);
            // at full damping the sine over the swing's pace becomes the time itself
            const float sine = swing * seconds < 1e-3f ? seconds : std::sin(swing * seconds) / swing;
            const float cosine = std::cos(swing * seconds);
            mOffsetKept = left * (cosine + decay * sine);
            mSpeedToOffset = left * sine;
            mOffsetToSpeed = -left * sine * pace * pace;
            mSpeedKept = left * (cosine - decay * sine);
        }

        /// Moves the offset from the spring's middle, and its speed, on by the step.
        template <class T>
        void apply(T& offset, T& speed) const
        {
            const T moved = offset * mOffsetKept + speed * mSpeedToOffset;
            speed = offset * mOffsetToSpeed + speed * mSpeedKept;
            offset = moved;
        }

    private:
        float mOffsetKept;
        float mSpeedToOffset;
        float mOffsetToSpeed;
        float mSpeedKept;
    };
}

#endif
