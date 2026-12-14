#ifndef GAME_SOUND_SOUNDOUTPUT_H
#define GAME_SOUND_SOUNDOUTPUT_H

#include <memory>
#include <string>
#include <vector>

#include <components/settings/hrtfmode.hpp>
#include <components/vfs/pathutil.hpp>

#include <glm/vec3.hpp>

#include "../mwbase/soundmanager.hpp"

namespace MWSound
{
    class SoundManager;
    struct SoundDecoder;
    class Sound;
    class Stream;

    // An opaque handle for the implementation's sound buffers.
    typedef void* Sound_Handle;
    // An opaque handle for the implementation's sound instances.
    typedef void* Sound_Instance;

    enum Environment
    {
        Env_Normal,
        Env_Underwater
    };

    using HrtfMode = Settings::HrtfMode;

    /// Reverb of the space around the listener (EAX reverb terms)
    // rooms besides the listener's that sounds reverberate in
    constexpr std::size_t sRooms = 3;

    struct EnvironmentReverb
    {
        float mDensity = 1.0f;
        float mGain = 0.0f;
        float mGainHF = 0.89f;
        float mDecayTime = 1.0f;
        float mDecayHFRatio = 0.83f;
        float mDecayLFRatio = 1.0f;
        float mReflectionsGain = 0.05f;
        float mReflectionsDelay = 0.007f;
        float mLateGain = 1.0f;
        float mLateDelay = 0.011f;
    };

    class SoundOutput
    {
        SoundManager& mManager;

        virtual std::vector<std::string> enumerate() = 0;
        virtual bool init(const std::string& devname, const std::string& hrtfname, HrtfMode hrtfmode) = 0;
        virtual void deinit() = 0;

        virtual std::vector<std::string> enumerateHrtf() = 0;

        virtual std::pair<Sound_Handle, size_t> loadSound(VFS::Path::NormalizedView fname) = 0;
        virtual size_t unloadSound(Sound_Handle data) = 0;

        virtual bool playSound(Sound* sound, Sound_Handle data, float offset) = 0;
        virtual bool playSound3D(Sound* sound, Sound_Handle data, float offset) = 0;
        virtual void finishSound(Sound* sound) = 0;
        virtual bool isSoundPlaying(Sound* sound) = 0;
        virtual void updateSound(Sound* sound) = 0;

        virtual bool streamSound(DecoderPtr decoder, Stream* sound, bool getLoudnessData = false) = 0;
        virtual bool streamSound3D(DecoderPtr decoder, Stream* sound, bool getLoudnessData) = 0;
        virtual void finishStream(Stream* sound) = 0;
        virtual double getStreamDelay(Stream* sound) = 0;
        virtual float getStreamOffset(Stream* sound) = 0;
        virtual float getStreamLoudness(Stream* sound) = 0;
        virtual bool isStreamPlaying(Stream* sound) = 0;
        virtual void updateStream(Stream* sound) = 0;

        virtual void startUpdate() = 0;
        virtual void finishUpdate() = 0;

        virtual void updateListener(
            const glm::vec3& pos, const glm::vec3& atdir, const glm::vec3& updir, const glm::vec3& vel, Environment env)
            = 0;

        /// The listener's water (see MWBase::SoundManager::setListenerWater), for sounds across the surface
        virtual void updateWater(bool /*hasWater*/, float /*level*/, float /*depth*/) {}

        virtual void updateReverb(const EnvironmentReverb& reverb) = 0;
        /// The reverb of another room that sounds in it are sent to (index below sRooms), heard from a direction
        /// (a unit vector from the listener in world space; zero: all round).
        virtual void updateRoom(std::size_t index, const EnvironmentReverb& reverb, const glm::vec3& direction) = 0;

        virtual void pauseSounds(int types) = 0;
        virtual void resumeSounds(int types) = 0;

        virtual void pauseActiveDevice() = 0;
        virtual void resumeActiveDevice() = 0;

        SoundOutput& operator=(const SoundOutput& rhs);
        SoundOutput(const SoundOutput& rhs);

    protected:
        bool mInitialized;

        SoundOutput(SoundManager& mgr)
            : mManager(mgr)
            , mInitialized(false)
        {
        }

    public:
        virtual ~SoundOutput() {}

        bool isInitialized() const { return mInitialized; }

        friend class OpenALOutput;
        friend class SoundManager;
        friend class SoundBufferPool;
    };
}

#endif
