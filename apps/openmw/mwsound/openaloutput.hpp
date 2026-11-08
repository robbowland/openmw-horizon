#ifndef GAME_SOUND_OPENALOUTPUT_H
#define GAME_SOUND_OPENALOUTPUT_H

#include <array>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <components/vfs/pathutil.hpp>

#include "al.h"
#include "alc.h"
#include "alext.h"

#include "soundoutput.hpp"

namespace MWSound
{
    class SoundManager;
    class SoundBase;
    class Sound;
    class Stream;

    class OpenALOutput : public SoundOutput
    {
        ALCdevice* mDevice;
        ALCcontext* mContext;

        struct
        {
            bool EXT_EFX : 1;
            bool SOFT_HRTF : 1;
        } ALC = { false, false };
        struct
        {
            bool SOFT_source_spatialize : 1;
        } AL = { false };

        typedef std::deque<ALuint> IDDq;
        IDDq mFreeSources;

        typedef std::vector<Sound*> SoundVec;
        SoundVec mActiveSounds;
        typedef std::vector<Stream*> StreamVec;
        StreamVec mActiveStreams;

        osg::Vec3f mListenerPos;
        osg::Vec3f mListenerVel;
        osg::Vec3f mListenerDir;
        osg::Vec3f mListenerUp;
        Environment mListenerEnv;
        bool mHasWater = false;
        float mWaterLevel = 0.f;
        float mListenerDepth = -1.f;

        ALuint mWaterFilter;
        // direct and reverb-send filters for sounds behind walls (their gains are set per source before use)
        ALuint mOcclusionFilter;
        ALuint mOcclusionSendFilter;
        ALuint mWaterEffect;
        ALuint mDefaultEffect;
        ALuint mEffectSlot;

        // other rooms that sounds reverberate in, by a second send with its own filter: their effects and slots,
        // reverbs, directions (world, from the listener) and the pans last loaded (listener space)
        ALint mSends = 1;
        ALuint mRoomSendFilter = 0;
        std::array<ALuint, sRooms> mRoomEffects{};
        std::array<ALuint, sRooms> mRoomSlots{};
        std::array<EnvironmentReverb, sRooms> mRooms{};
        std::array<osg::Vec3f, sRooms> mRoomDirections{};
        std::array<osg::Vec3f, sRooms> mRoomPans{};
        std::array<bool, sRooms> mRoomLoaded{};
        void loadRoom(std::size_t index);
        // a world direction from the listener as a reverb pan vector (EAX's left-handed listener space)
        osg::Vec3f roomPan(const osg::Vec3f& direction) const;

        struct StreamThread;
        std::unique_ptr<StreamThread> mStreamThread;

        std::string mDeviceName;
        std::vector<ALCint> mContextAttributes;
        std::mutex mReopenMutex;

        class DefaultDeviceThread;
        std::unique_ptr<DefaultDeviceThread> mDefaultDeviceThread;

        void initCommon2D(ALuint source, const osg::Vec3f& pos, ALfloat gain, ALfloat pitch, bool loop, bool useenv);
        void initCommon3D(ALuint source, const osg::Vec3f& pos, const osg::Vec3f& vel, ALfloat mindist, ALfloat maxdist,
            ALfloat gain, ALfloat pitch, bool loop, bool useenv);

        void updateCommon(ALuint source, const osg::Vec3f& pos, const osg::Vec3f& vel, ALfloat maxdist, ALfloat gain,
            ALfloat pitch, bool useenv);

        float getTimeScaledPitch(SoundBase* sound);

        void applyOcclusion(ALuint source, SoundBase* sound);
        // where the listener hears a sound: turned towards the way round when it is blocked
        osg::Vec3f heardPosition(const SoundBase* sound) const;

        OpenALOutput& operator=(const OpenALOutput& rhs);
        OpenALOutput(const OpenALOutput& rhs);

        static void eventCallback(
            ALenum eventType, ALuint object, ALuint param, ALsizei length, const ALchar* message, void* userParam);

        void onDisconnect();

    public:
        std::vector<std::string> enumerate() override;
        bool init(const std::string& devname, const std::string& hrtfname, HrtfMode hrtfmode) override;
        void deinit() override;

        std::vector<std::string> enumerateHrtf() override;

        std::pair<Sound_Handle, size_t> loadSound(VFS::Path::NormalizedView fname) override;
        size_t unloadSound(Sound_Handle data) override;

        bool playSound(Sound* sound, Sound_Handle data, float offset) override;
        bool playSound3D(Sound* sound, Sound_Handle data, float offset) override;
        void finishSound(Sound* sound) override;
        bool isSoundPlaying(Sound* sound) override;
        void updateSound(Sound* sound) override;

        bool streamSound(DecoderPtr decoder, Stream* sound, bool getLoudnessData = false) override;
        bool streamSound3D(DecoderPtr decoder, Stream* sound, bool getLoudnessData) override;
        void finishStream(Stream* sound) override;
        double getStreamDelay(Stream* sound) override;
        float getStreamOffset(Stream* sound) override;
        float getStreamLoudness(Stream* sound) override;
        bool isStreamPlaying(Stream* sound) override;
        void updateStream(Stream* sound) override;

        void startUpdate() override;
        void finishUpdate() override;

        void updateWater(bool hasWater, float level, float depth) override;

        void updateListener(const osg::Vec3f& pos, const osg::Vec3f& atdir, const osg::Vec3f& updir,
            const osg::Vec3f& vel, Environment env) override;

        void updateReverb(const EnvironmentReverb& reverb) override;
        void updateRoom(std::size_t index, const EnvironmentReverb& reverb, const osg::Vec3f& direction) override;

        void pauseSounds(int types) override;
        void resumeSounds(int types) override;

        void pauseActiveDevice() override;
        void resumeActiveDevice() override;

        OpenALOutput(SoundManager& mgr);
        virtual ~OpenALOutput();
    };
}

#endif
