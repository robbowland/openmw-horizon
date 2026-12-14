#ifndef GAME_SOUND_SOUND_H
#define GAME_SOUND_SOUND_H

#include <algorithm>
#include <array>
#include <cmath>

#include <glm/geometric.hpp>
#include <glm/vec3.hpp>

#include "soundoutput.hpp"

namespace MWSound
{
    /// What reaches the listener of a sound behind something: the gain of its direct sound in three bands (below
    /// 800 Hz, 800 Hz-8 kHz, above 8 kHz; 1 in the open), when part of it comes round by an opening the direction
    /// (a unit vector from the listener) it is heard from, and when it is in another room than the listener's, that
    /// room (one of the output's rooms, see Acoustics) and the share of its reverb that comes from there.
    struct Occlusion
    {
        float mBlocked = 0.0f; // share of the way that is blocked
        std::array<float, 3> mGain{ 1.0f, 1.0f, 1.0f };
        glm::vec3 mDirection{ 0.0f }; // zero: from the sound itself
        int mRoom = -1; // -1: the listener's room
        float mElsewhere = 0.0f;
    };

    // Extra play flags, not intended for caller use
    enum PlayModeEx
    {
        Play_2D = 0,
        Play_StopAtFadeEnd = 1 << 28,
        Play_FadeExponential = 1 << 29,
        Play_InFade = 1 << 30,
        Play_3D = 1 << 31,
        Play_FadeFlagsMask = (Play_StopAtFadeEnd | Play_FadeExponential),
    };

    // For testing individual PlayMode flags
    inline int operator&(int a, PlayMode b)
    {
        return a & static_cast<int>(b);
    }
    inline int operator&(PlayMode a, PlayMode b)
    {
        return static_cast<int>(a) & static_cast<int>(b);
    }

    struct SoundParams
    {
        glm::vec3 mPos{ 0.0f };
        glm::vec3 mLastPos{ 0.0f };
        glm::vec3 mVel{ 0.0f };
        float mVolume = 1.0f;
        float mBaseVolume = 1.0f;
        float mPitch = 1.0f;
        float mMinDistance = 1.0f;
        float mMaxDistance = 1000.0f;
        int mFlags = 0;
        float mFadeVolume = 1.0f;
        float mFadeTarget = 0.0f;
        float mFadeStep = 0.0f;
        Occlusion mOcclusion;
        Occlusion mOcclusionTarget;
        float mOcclusionAge = 0.0f;
        // how far the sound is moved to where it comes round (0: its own place), eased
        float mRedirect = 0.0f;
    };

    class SoundBase
    {
        SoundBase& operator=(const SoundBase&) = delete;
        SoundBase(const SoundBase&) = delete;
        SoundBase(SoundBase&&) = delete;

        SoundParams mParams;

    protected:
        Sound_Instance mHandle = nullptr;
        // the direct gains last given to the output, negative for none yet, and the room
        std::array<float, 3> mAppliedOcclusion{ -1.0f, -1.0f, -1.0f };
        int mAppliedRoom = -1;
        float mAppliedElsewhere = 0.0f;

        friend class OpenALOutput;

    public:
        void setPosition(const glm::vec3& pos) { mParams.mPos = pos; }
        void setLastPosition(const glm::vec3& lastpos) { mParams.mLastPos = lastpos; }
        void setVelocity(const glm::vec3& vel) { mParams.mVel = vel; }

        /// Moves a tracked sound to pos and derives its velocity from the distance covered in dt seconds.
        void moveTo(const glm::vec3& pos, float dt)
        {
            mParams.mLastPos = mParams.mPos;
            mParams.mPos = pos;
            mParams.mVel = (mParams.mPos - mParams.mLastPos) / dt;
        }
        void setVolume(float volume) { mParams.mVolume = volume; }
        void setBaseVolume(float volume) { mParams.mBaseVolume = volume; }

        /// What of the sound reaches the listener (see Occlusion). A new sound takes it at once; later tests set a
        /// target the sound eases to, so a sound passing a corner does not jump. The paths round are a Monte Carlo
        /// estimate, so a new test keeps half of the last one while the sound stays blocked.
        void setOcclusion(const Occlusion& occlusion)
        {
            mParams.mOcclusion = mParams.mOcclusionTarget = occlusion;
            mParams.mRedirect = glm::dot(occlusion.mDirection, occlusion.mDirection) > 0.0f ? 1.0f : 0.0f;
            mParams.mOcclusionAge = 0.0f;
        }
        void setOcclusionTarget(const Occlusion& occlusion)
        {
            Occlusion& target = mParams.mOcclusionTarget;
            const bool average = target.mBlocked > 0.0f && occlusion.mBlocked > 0.0f;
            for (std::size_t band = 0; band < 3; ++band)
                target.mGain[band] = average ? 0.5f * (target.mGain[band] + occlusion.mGain[band]) : occlusion.mGain[band];
            if (average && glm::dot(target.mDirection, target.mDirection) > 0.0f
                && glm::dot(occlusion.mDirection, occlusion.mDirection) > 0.0f)
                target.mDirection = glm::normalize(target.mDirection + occlusion.mDirection);
            else
                target.mDirection = occlusion.mDirection;
            target.mBlocked = occlusion.mBlocked;
            target.mRoom = occlusion.mRoom;
            target.mElsewhere = occlusion.mElsewhere;
            mParams.mOcclusionAge = 0.0f;
        }
        void updateOcclusion(float dt)
        {
            mParams.mOcclusionAge += dt;
            const float t = std::min(1.0f, dt / 0.15f);
            Occlusion& current = mParams.mOcclusion;
            const Occlusion& target = mParams.mOcclusionTarget;
            current.mBlocked += (target.mBlocked - current.mBlocked) * t;
            for (std::size_t band = 0; band < 3; ++band)
                current.mGain[band] += (target.mGain[band] - current.mGain[band]) * t;
            const bool redirected = glm::dot(target.mDirection, target.mDirection) > 0.0f;
            if (redirected)
            {
                // a new way round is taken at once if the sound was not moved yet, else turned to
                if (mParams.mRedirect < 0.01f || glm::dot(current.mDirection, current.mDirection) == 0.0f)
                    current.mDirection = target.mDirection;
                else
                    current.mDirection
                        = glm::normalize(current.mDirection + (target.mDirection - current.mDirection) * t);
            }
            mParams.mRedirect += ((redirected ? 1.0f : 0.0f) - mParams.mRedirect) * t;
            // a new room fades in once the old one has faded out
            if (current.mRoom != target.mRoom && (current.mRoom < 0 || current.mElsewhere < 0.05f))
                current.mRoom = target.mRoom;
            const float elsewhere = current.mRoom == target.mRoom ? target.mElsewhere : 0.0f;
            current.mElsewhere += (elsewhere - current.mElsewhere) * t;
        }
        const Occlusion& getOcclusion() const { return mParams.mOcclusion; }
        const Occlusion& getOcclusionTarget() const { return mParams.mOcclusionTarget; }
        float getOcclusionAge() const { return mParams.mOcclusionAge; }
        /// Where the listener hears the sound: its place, or turned towards the way it comes round, at the same
        /// distance.
        glm::vec3 getHeardPosition(const glm::vec3& listener) const
        {
            const glm::vec3& direction = mParams.mOcclusion.mDirection;
            if (mParams.mRedirect < 0.01f || glm::dot(direction, direction) == 0.0f)
                return mParams.mPos;
            const float distance = glm::distance(mParams.mPos, listener);
            if (distance < 1.0f)
                return mParams.mPos;
            const glm::vec3 own = (mParams.mPos - listener) / distance;
            const glm::vec3 heard = own + (direction - own) * mParams.mRedirect;
            const float heardLength = glm::length(heard);
            if (heardLength < 1e-3f)
                return mParams.mPos;
            return listener + heard * (distance / heardLength);
        }
        void setFadeout(float duration) { setFade(duration, 0.0, Play_StopAtFadeEnd); }

        /// Fade to the given linear gain within the specified amount of time.
        /// Note that the fade gain is independent of the sound volume.
        ///
        /// \param duration specifies the duration of the fade. For *linear*
        /// fades (default) this will be exactly the time at which the desired
        /// volume is reached. Let v0 be the initial volume, v1 be the target
        /// volume, and t0 be the initial time. Then the volume over time is
        /// given as
        ///
        ///   v(t) =  v0 + (v1 - v0) * (t - t0) / duration  if t <= t0 + duration
        ///   v(t) =  v1                                    if t >  t0 + duration
        ///
        /// For *exponential* fades this determines the time-constant of the
        /// exponential process describing the fade. In particular, we guarantee
        /// that we reach v0 + 0.99 * (v1 - v0) within the given duration.
        ///
        ///   v(t) = v1 + (v0 - v1) * exp(-4.6 * (t0 - t) / duration)
        ///
        /// where -4.6 is approximately log(1%) (i.e., -40 dB).
        ///
        /// This interpolation mode is meant for environmental sound effects to
        /// achieve less jarring transitions.
        ///
        /// \param targetVolume is the linear gain that should be reached at
        /// the end of the fade.
        ///
        /// \param flags may be a combination of Play_FadeExponential and
        /// Play_StopAtFadeEnd. If Play_StopAtFadeEnd is set, stops the sound
        /// once the fade duration has passed or the target volume has been
        /// reached. If Play_FadeExponential is set, enables the exponential
        /// fade mode (see above).
        void setFade(float duration, float targetVolume, int flags = 0)
        {
            // Approximation of log(1%) (i.e., -40 dB).
            constexpr float minus40Decibel = -4.6f;

            // Do nothing if already at the target, unless we need to trigger a stop event
            if ((mParams.mFadeVolume == targetVolume) && !(flags & Play_StopAtFadeEnd))
                return;

            mParams.mFadeTarget = targetVolume;
            mParams.mFlags = (mParams.mFlags & ~Play_FadeFlagsMask) | (flags & Play_FadeFlagsMask) | Play_InFade;
            if (duration > 0.0f)
            {
                if (mParams.mFlags & Play_FadeExponential)
                    mParams.mFadeStep = -minus40Decibel / duration;
                else
                    mParams.mFadeStep = (mParams.mFadeTarget - mParams.mFadeVolume) / duration;
            }
            else
            {
                mParams.mFadeVolume = mParams.mFadeTarget;
                mParams.mFadeStep = 0.0f;
            }
        }

        /// Updates the internal fading logic.
        ///
        /// \param dt is the time in seconds since the last call to update.
        ///
        /// \return true if the sound is still active, false if the sound has
        /// reached a fading destination that was marked with Play_StopAtFadeEnd.
        bool updateFade(float dt)
        {
            // Mark fade as done at this volume difference (-80dB when fading to zero)
            constexpr float minVolumeDifference = 1e-4f;

            if (!getInFade())
                return true;

            // Perform the actual fade operation
            const float deltaBefore = mParams.mFadeTarget - mParams.mFadeVolume;
            if (mParams.mFlags & Play_FadeExponential)
                mParams.mFadeVolume += mParams.mFadeStep * deltaBefore * dt;
            else
                mParams.mFadeVolume += mParams.mFadeStep * dt;
            const float deltaAfter = mParams.mFadeTarget - mParams.mFadeVolume;

            // Abort fade if we overshot or reached the minimum difference
            if ((std::signbit(deltaBefore) != std::signbit(deltaAfter)) || (std::abs(deltaAfter) < minVolumeDifference))
            {
                mParams.mFadeVolume = mParams.mFadeTarget;
                mParams.mFlags &= ~Play_InFade;
            }

            return getInFade() || !(mParams.mFlags & Play_StopAtFadeEnd);
        }

        const glm::vec3& getPosition() const { return mParams.mPos; }
        const glm::vec3& getLastPosition() const { return mParams.mLastPos; }
        const glm::vec3& getVelocity() const { return mParams.mVel; }
        float getRealVolume() const { return mParams.mVolume * mParams.mBaseVolume * mParams.mFadeVolume; }
        float getPitch() const { return mParams.mPitch; }
        float getMinDistance() const { return mParams.mMinDistance; }
        float getMaxDistance() const { return mParams.mMaxDistance; }

        MWSound::Type getPlayType() const { return static_cast<MWSound::Type>(mParams.mFlags & MWSound::Type::Mask); }
        bool getUseEnv() const { return !(mParams.mFlags & MWSound::PlayMode::NoEnv); }
        bool getIsLooping() const { return mParams.mFlags & MWSound::PlayMode::Loop; }
        bool getDistanceCull() const { return mParams.mFlags & MWSound::PlayMode::RemoveAtDistance; }
        bool getIs3D() const { return mParams.mFlags & Play_3D; }
        bool getInFade() const { return mParams.mFlags & Play_InFade; }

        void init(const SoundParams& params)
        {
            mParams = params;
            mHandle = nullptr;
            mAppliedOcclusion.fill(-1.0f);
            mAppliedRoom = -1;
            mAppliedElsewhere = 0.0f;
        }

        SoundBase() = default;
    };

    class Sound : public SoundBase
    {
        Sound& operator=(const Sound&) = delete;
        Sound(const Sound&) = delete;
        Sound(Sound&&) = delete;

    public:
        Sound() = default;
    };

    class Stream : public SoundBase
    {
        Stream& operator=(const Stream&) = delete;
        Stream(const Stream&) = delete;
        Stream(Stream&&) = delete;

    public:
        Stream() = default;
    };
}

#endif
