#ifndef GAME_SOUND_ACOUSTICS_H
#define GAME_SOUND_ACOUSTICS_H

#include <array>
#include <optional>

#include <osg/Vec3f>

#include "../mwworld/ptr.hpp"

#include "soundoutput.hpp"

namespace MWSound
{
    /// Hears the space around the listener with physics rays. A sweep of rays from the listener (how enclosed the
    /// place is, how far its surfaces are) gives the reverb; a few rays towards a sound give how much of the way to it
    /// is blocked.
    class Acoustics
    {
    public:
        Acoustics();

        /// Casts the next few rays of the sweep and eases the reverb towards the latest sweep. A jump of the listener
        /// (a door, a teleport) sweeps at once and takes the new reverb without easing.
        void update(const osg::Vec3f& listener, float duration);

        /// The reverb to send to the output when it changed enough since the last one sent.
        std::optional<EnvironmentReverb> takeReverbUpdate();

        /// Share of the way from the listener to the sound that is blocked: 0 in the open, 1 behind a wall.
        /// The emitter's own collision does not count; sounds of actors are aimed at their middle, not their feet.
        float occlusion(const osg::Vec3f& listener, const osg::Vec3f& source, const MWWorld::ConstPtr& emitter) const;

    private:
        static constexpr std::size_t sRayCount = 32;

        EnvironmentReverb fromSweep(float strength) const;

        std::array<osg::Vec3f, sRayCount> mDirections;
        std::array<float, sRayCount> mHits; // distance to the hit, negative for none
        std::size_t mNextRay = 0;
        bool mHaveSweep = false;
        osg::Vec3f mLastListener;
        EnvironmentReverb mTarget;
        EnvironmentReverb mReverb;
        std::optional<EnvironmentReverb> mSent;
        bool mJumped = false;
        float mLogTimer = 0.0f;
        float mEnclosure = 0.0f;
        float mSize = 0.0f;
    };
}

#endif
