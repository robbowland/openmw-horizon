#ifndef GAME_RENDER_ANIMATION_H
#define GAME_RENDER_ANIMATION_H

#include "animationpriority.hpp"
#include "animblendcontroller.hpp"
#include "blendmask.hpp"
#include "bodyparts.hpp"
#include "bonegroup.hpp"

#include "../mwmechanics/blow.hpp"
#include "../mwmechanics/weaponpath.hpp"
#include "../mwworld/movementdirection.hpp"
#include "../mwworld/ptr.hpp"

#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/animblendrules.hpp>
#include <components/sceneutil/controller.hpp>
#include <components/sceneutil/creatureslope.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/textkeymap.hpp>

#include <components/sceneutil/util.hpp>
#include <components/vfs/pathutil.hpp>
#include <osg/MatrixTransform>
#include <osg/observer_ptr>

#include <map>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ESM
{
    struct Light;
    struct MagicEffect;
}

namespace Resource
{
    class ResourceSystem;
}

namespace SceneUtil
{
    struct KeyframeHolder;
    class KeyframeController;
    class LightSource;
    class LightListCallback;
    class Skeleton;
    struct LightCommon;
}

namespace MWRender
{

    class ResetAccumRootCallback;
    class RotateController;
    class TransparencyUpdater;
    class ShadowFloorUpdater;

    using ActiveControllersVector = std::vector<std::pair<osg::ref_ptr<osg::Node>, osg::ref_ptr<osg::Callback>>>;

    class EffectAnimationTime : public SceneUtil::ControllerSource
    {
    private:
        float mTime;

    public:
        float getValue(osg::NodeVisitor* nv) override;

        void addTime(float duration);
        void resetTime(float time);
        float getTime() const;

        EffectAnimationTime()
            : mTime(0)
        {
        }
    };

    /// @brief Detaches the node from its parent when the object goes out of scope.
    class PartHolder
    {
    public:
        PartHolder(osg::ref_ptr<osg::Node> node, VFS::Path::NormalizedView model);

        ~PartHolder();

        const osg::ref_ptr<osg::Node>& getNode() const { return mNode; }

        const VFS::Path::Normalized& getModel() const { return mModel; }

    private:
        osg::ref_ptr<osg::Node> mNode;
        VFS::Path::Normalized mModel;

        void operator=(const PartHolder&);
        PartHolder(const PartHolder&);
    };
    using PartHolderPtr = std::unique_ptr<PartHolder>;

    struct EffectParams
    {
        std::string mModelName; // Just here so we don't add the same effect twice
        std::shared_ptr<EffectAnimationTime> mAnimTime;
        float mMaxControllerLength;
        std::string mEffectId;
        bool mLoop;
        std::string mBoneName;
    };

    class UpdateVfxCallback : public SceneUtil::NodeCallback<UpdateVfxCallback>
    {
    public:
        UpdateVfxCallback(EffectParams& params)
            : mFinished(false)
            , mParams(params)
            , mStartingTime(0)
        {
        }

        bool mFinished;
        EffectParams mParams;

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

    private:
        double mStartingTime;
    };

    class Animation
    {
    public:
        // How a creature moves sideways (horizon): Auto turns to the way it moves only without side-step clips; Turn
        // always (an orbit, the head on its target); Step side-steps facing its target when it has the clips. Set from
        // Lua (animation.setSideStepStyle) so combat AI can vary creatures; reset with the animation.
        enum class SideStepStyle
        {
            Auto,
            Turn,
            Step,
        };

        using BlendMask = MWRender::BlendMask;
        using BoneGroup = MWRender::BoneGroup;
        using AnimPriority = MWRender::AnimPriority;

        class TextKeyListener
        {
        public:
            virtual void handleTextKey(
                std::string_view groupname, SceneUtil::TextKeyMap::ConstIterator key, const SceneUtil::TextKeyMap& map)
                = 0;

            virtual ~TextKeyListener() = default;
        };

        void setTextKeyListener(TextKeyListener* listener);

        virtual bool updateCarriedLeftVisible(ESM::RefId weaptype) const { return false; }

        typedef std::unordered_map<std::string, osg::ref_ptr<osg::MatrixTransform>, Misc::StringUtils::CiHash,
            Misc::StringUtils::CiEqual>
            NodeMap;

    protected:
        class AnimationTime : public SceneUtil::ControllerSource
        {
        private:
            std::shared_ptr<float> mTimePtr;

        public:
            void setTimePtr(std::shared_ptr<float> time) { mTimePtr = std::move(time); }
            std::shared_ptr<float> getTimePtr() const { return mTimePtr; }

            float getValue(osg::NodeVisitor* nv) override;
        };

        class NullAnimationTime : public SceneUtil::ControllerSource
        {
        public:
            float getValue(osg::NodeVisitor* nv) override { return 0.f; }
        };

        struct AnimSource;
        struct MovementPose;

        struct AnimState
        {
            std::shared_ptr<AnimSource> mSource;
            std::shared_ptr<MovementPose> mPose;
            float mStartTime = 0;
            float mLoopStartTime = 0;
            float mLoopStopTime = 0;
            float mStopTime = 0;

            std::shared_ptr<float> mTime = std::make_shared<float>(0.0f);
            float mSpeedMult = 1;

            bool mPlaying = false;
            bool mLoopingEnabled = true;
            uint32_t mLoopCount = 0;

            AnimPriority mPriority{ 0 };
            int mBlendMask = 0;
            bool mAutoDisable = true;

            std::string mGroupname;
            std::string mStartKey;
            std::string mStopKey;

            float getCompletion() const;
            float getTime() const { return *mTime; }
            void setTime(float time) { *mTime = time; }
            bool blendMaskContains(size_t blendMask) const { return (mBlendMask & (1 << blendMask)); }
            bool shouldLoop() const { return getTime() >= mLoopStopTime && mLoopingEnabled && mLoopCount > 0; }
        };

        typedef std::map<std::string, AnimState, std::less<>> AnimStateMap;
        AnimStateMap mStates;

        /// Controllers by the name of their bone, in lower case.
        typedef std::map<std::string, osg::ref_ptr<SceneUtil::KeyframeController>> ControllerMap;

        typedef std::vector<std::shared_ptr<AnimSource>> AnimSourceList;
        AnimSourceList mAnimSources;

        /// The beast skeleton's clips for a Khajiit or an Argonian, else empty: a person's clip is put on their legs.
        VFS::Path::Normalized mBeastClips;

        std::unordered_set<std::string_view> mSupportedAnimations;
        mutable std::vector<std::pair<std::string, MWWorld::MovementDirectionFlags>> mSupportedDirections;
        /// The answers of getTextKeyTime until the sources change, as a fighter asks for the same keys every frame.
        mutable std::map<std::string, float, std::less<>> mTextKeyTimes;

        osg::ref_ptr<osg::Group> mInsert;
        std::map<int, osg::NodePath> mNifRecordIndexToNodePath;

        osg::ref_ptr<osg::Group> mObjectRoot;
        SceneUtil::Skeleton* mSkeleton;

        // The node expected to accumulate movement during movement animations.
        osg::ref_ptr<osg::Node> mAccumRoot;

        // The controller animating that node.
        osg::ref_ptr<SceneUtil::KeyframeController> mAccumCtrl;

        // Used to reset the position of the accumulation root every frame - the movement should be applied to the
        // physics system
        osg::ref_ptr<ResetAccumRootCallback> mResetAccumRootCallback;

        // Keep track of controllers that we added to our scene graph.
        // We may need to rebuild these controllers when the active animation groups / sources change.
        ActiveControllersVector mActiveControllers;

        // Keep track of the animation controllers for easy access
        std::map<osg::ref_ptr<osg::Node>, osg::ref_ptr<NifAnimBlendController>> mAnimBlendControllers;
        std::map<osg::ref_ptr<osg::Node>, osg::ref_ptr<BoneAnimBlendController>> mBoneAnimBlendControllers;

        std::shared_ptr<AnimationTime> mAnimationTimePtr[sNumBlendMasks];

        mutable NodeMap mNodeMap;
        mutable bool mNodeMapCreated;

        osg::ref_ptr<const osg::Node> mOwnFlesh; // the model as loaded, without what the creature wears
        mutable std::optional<BodyFlesh> mFlesh; // measured when first needed

        MWWorld::Ptr mPtr;

        // how wet an actor is from the rain (0 dry to 1 soaked), its sky checked every half second; the object shaders
        // read it as actorWetness
        float mWetness = 0.f;
        float mWetnessCheck = 0.f;
        bool mUnderSky = false;
        osg::ref_ptr<osg::Uniform> mWetnessUniform;
        void updateWetness(float duration);

        // Dirt and blood (local): how dirty the feet are from walking out of doors (mud where the ground is wet;
        // water washes it off) and up to six blood stains, each riding the bone nearest where it landed. The object
        // shaders read them as actorGrime (dirt, mud, feet height, dirt height), actorWounds (world position, radius)
        // and actorWoundColors (colour, age in minutes).
        struct Wound
        {
            osg::observer_ptr<osg::Node> mBone;
            osg::Vec3f mOffset; // in the bone's frame
            osg::Vec3f mColor;
            float mRadius = 0.f;
            float mAge = 0.f; // seconds
        };
        static constexpr std::size_t sMaxWounds = 6;
        std::vector<Wound> mWounds;
        float mDirt = 0.f;
        float mMud = 0.f;
        float mDirtHeight = -1.f;
        // the ground underfoot (Lua, from the texture each step lands on): dirt gathered per step there (< 0 unknown:
        // any ground out of doors), its mud and colour, seconds since told; the dirt's colour, from the grounds it
        // came from (actorGrimeColor)
        float mGroundDirt = -1.f;
        float mGroundMud = 0.f;
        float mGroundAge = 1e6f;
        osg::Vec3f mGroundColor;
        bool mGroundColored = false;
        osg::Vec3f mDirtColor{ 0.56f, 0.49f, 0.39f };
        osg::ref_ptr<osg::Uniform> mGrimeColorUniform;
        // where the feet are (ankles, world): each leg's dirt climbs from its own foot (actorFeet; none for creatures,
        // whose dirt is measured from where they stand)
        osg::ref_ptr<osg::Uniform> mFeetUniform;
        // the calf the dirt height was measured on (an observer: a rebuilt skeleton's calf may reuse its address)
        osg::observer_ptr<const osg::Node> mDirtShinBone;
        osg::Vec3f mDirtPosition;
        bool mDirtPositionKnown = false;
        osg::ref_ptr<osg::Uniform> mGrimeUniform;
        osg::ref_ptr<osg::Uniform> mWoundUniform;
        osg::ref_ptr<osg::Uniform> mWoundColorUniform;
        void updateGrime(float duration);

        Resource::ResourceSystem* mResourceSystem;

        osg::Vec3f mAccumulate;

        TextKeyListener* mTextKeyListener;

        osg::ref_ptr<RotateController> mHeadController;
        osg::ref_ptr<RotateController> mSpineController;
        osg::ref_ptr<RotateController> mRootController;
        float mHeadYawRadians;
        SideStepStyle mSideStepStyle{ SideStepStyle::Auto };
        float mHeadPitchRadians;
        float mUpperBodyYawRadians;
        float mLegsYawRadians;
        float mBodyPitchRadians;

        osg::ref_ptr<RotateController> addRotateController(std::string_view bone);

        /// Magic effects added to the object, on the transforms that carry them.
        struct AttachedEffect
        {
            osg::ref_ptr<osg::MatrixTransform> mTransform;
            osg::ref_ptr<UpdateVfxCallback> mCallback;
        };
        std::vector<AttachedEffect> mEffects;

        /// False once a new model or a removed part took the effect's bone away.
        bool isAttached(const AttachedEffect& effect) const;

        template <class Predicate>
        void removeEffectsIf(Predicate&& predicate);

        osg::ref_ptr<SceneUtil::LightSource> mGlowLight;
        osg::ref_ptr<SceneUtil::GlowUpdater> mGlowUpdater;
        osg::ref_ptr<TransparencyUpdater> mTransparencyUpdater;
        osg::ref_ptr<ShadowFloorUpdater> mShadowFloorUpdater;
        osg::ref_ptr<SceneUtil::LightSource> mExtraLightSource;

        float mAlpha;
        float mActorFade;

        mutable std::map<std::string, float, std::less<>> mAnimVelocities;

        osg::ref_ptr<SceneUtil::LightListCallback> mLightListCallback;

        bool mPlayScriptedOnly;
        bool mRequiresBoneMap;

        const NodeMap& getNodeMap() const;

        void detachControllers();

        /* Sets the appropriate animations on the bone groups based on priority by finding
         * the highest priority AnimationStates and linking the appropriate controllers stored
         * in the AnimationState to the corresponding nodes.
         */
        void resetActiveGroups();

        size_t detectBlendMask(const osg::Node* node, const std::string& controllerName) const;

        /// Returns this actor's own controllers for the bones of one blend mask. They are copied from the file the
        /// first time one of its animations plays: an actor has every animation of its skeleton at hand (thousands of
        /// files with a large mod list) and plays few of them.
        ControllerMap& getControllers(AnimSource& source, size_t blendMask);

        /* Updates the position of the accum root node for the given time, and
         * returns the wanted movement vector from the previous time. */
        void updatePosition(float oldtime, float newtime, osg::Vec3f& position);

        /* Resets the animation to the time of the specified start marker, without
         * moving anything, and set the end time to the specified stop marker. If
         * the marker is not found, or if the markers are the same, it returns
         * false.
         */
        bool reset(AnimState& state, const SceneUtil::TextKeyMap& keys, std::string_view groupname,
            std::string_view start, std::string_view stop, float startpoint, bool loopfallback);

        void handleTextKey(AnimState& state, std::string_view groupname, SceneUtil::TextKeyMap::ConstIterator key,
            const SceneUtil::TextKeyMap& map);

        /** Sets the root model of the object.
         *
         * Note that you must make sure all animation sources are cleared before resetting the object
         * root. All nodes previously retrieved with getNode will also become invalidated.
         * @param forceskeleton Wrap the object root in a Skeleton, even if it contains no skinned parts. Use this if
         * you intend to add skinned parts manually.
         * @param baseonly If true, then any meshes or particle systems in the model are ignored
         *      (useful for NPCs, where only the skeleton is needed for the root, and the actual NPC parts are then
         * assembled from separate files).
         */
        void setObjectRoot(const std::string& model, bool forceskeleton, bool baseonly, bool isCreature);

        void loadAdditionalAnimations(VFS::Path::NormalizedView model, const std::string& baseModel);

        /** Adds the keyframe controllers in the specified model as a new animation source.
         * @note Later added animation sources have the highest priority when it comes to finding a particular
         * animation.
         * @param kfname The file to add the keyframes for. Note that the .nif file extension will be replaced with .kf.
         * @param baseModel The filename of the mObjectRoot, only used for error messages.
         */
        void addAnimSource(std::string_view model, const std::string& baseModel);
        std::shared_ptr<AnimSource> addSingleAnimSource(VFS::Path::NormalizedView kfname, const std::string& baseModel);

        /** Adds an additional light to the given node using the specified ESM record. */
        void addExtraLight(osg::ref_ptr<osg::Group> parent, const SceneUtil::LightCommon& light);

        void clearAnimSources();

        /**
         * Provided to allow derived classes adding their own controllers. Note, the controllers must be added to
         * mActiveControllers so they get cleaned up properly on the next controller rebuild. A controller rebuild may
         * be necessary to ensure correct ordering.
         */
        virtual void addControllers();

        void removeFromSceneImpl();

        template <typename ControllerType>
        inline osg::Callback* handleBlendTransform(const osg::ref_ptr<osg::Node>& node,
            osg::ref_ptr<SceneUtil::KeyframeController> keyframeController,
            std::map<osg::ref_ptr<osg::Node>, osg::ref_ptr<ControllerType>>& blendControllers,
            const AnimBlendStateData& stateData, const std::shared_ptr<const SceneUtil::AnimBlendRules>& blendRules,
            const AnimState& active, size_t blendMask, const std::string& bone);

        void animationEnded(AnimState& state) const;

    public:
        Animation(
            const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode, Resource::ResourceSystem* resourceSystem);

        /// Must be thread safe
        virtual ~Animation();

        MWWorld::ConstPtr getPtr() const { return mPtr; }

        MWWorld::Ptr getPtr() { return mPtr; }

        /// Set active flag on the object skeleton, if one exists.
        /// @see SceneUtil::Skeleton::setActive
        /// 0 = Inactive, 1 = Active in place, 2 = Active
        void setActive(int active);

        osg::Group* getOrCreateObjectRoot();

        osg::Group* getObjectRoot();

        /**
         * @brief Add an effect mesh attached to a bone or the insert scene node
         * @param model
         * @param effectId An ID for this effect by which you can identify it later. If this is not wanted, set to -1.
         * @param loop Loop the effect. If false, it is removed automatically after it finishes playing. If true,
         *              you need to remove it manually using removeEffect when the effect should end.
         * @param bonename Bone to attach to, or empty string to use the scene node instead
         * @param texture override the texture specified in the model's materials - if empty, do not override
         * @param useAmbientLight attach white ambient light to the root VFX node of the scenegraph (Morrowind default)
         * @param autoTransform auto-calculate vfx transform
         * @param transform apply a relative transform
         * @param renderTarget show this Lua UI render target's texture as the base texture (see ui.createRenderTarget)
         * @param renderTargetNode only on nodes of this name (and below them); empty: the whole effect
         * @note Will not add an effect twice.
         */
        void addEffect(std::string_view model, std::string_view effectId, bool loop = false,
            std::string_view bonename = {}, std::string_view texture = {}, bool useAmbientLight = true,
            bool autoTransform = true, const std::optional<osg::Matrix>& transform = std::nullopt,
            std::string_view renderTarget = {}, std::string_view renderTargetNode = {});

        void removeEffect(std::string_view effectId);
        void removeEffects();
        std::vector<std::string> getLoopingEffects() const;

        // Add a spell casting glow to an object. From measuring video taken from the original engine,
        // the glow seems to be about 1.5 seconds except for telekinesis, which is 1 second.
        void addSpellCastGlow(const osg::Vec4f& color, float glowDuration = 1.5);

        virtual void updatePtr(const MWWorld::Ptr& ptr);

        bool hasAnimation(std::string_view anim) const;

        bool isLoopingAnimation(std::string_view group) const;

        // Specifies the axis' to accumulate on. Non-accumulated axis will just
        // move visually, but not affect the actual movement. Each x/y/z value
        // should be on the scale of 0 to 1.
        void setAccumulation(const osg::Vec3f& accum);

        /** Plays an animation.
         * Creates or updates AnimationStates to represent and manage animation playback.
         * \param groupname Name of the animation group to play.
         * \param priority Priority of the animation. The animation will play on
         *                 bone groups that don't have another animation set of a
         *                 higher priority.
         * \param blendMask Bone groups to play the animation on.
         * \param autodisable Automatically disable the animation when it stops
         *                    playing.
         * \param speedmult Speed multiplier for the animation.
         * \param start Key marker from which to start.
         * \param stop Key marker to stop at.
         * \param startpoint How far in between the two markers to start. 0 starts
         *                   at the start marker, 1 starts at the stop marker.
         * \param loops How many times to loop the animation. This will use the
         *              "loop start" and "loop stop" markers if they exist,
         *              otherwise it may fall back to "start" and "stop", but only if
         *              the \a loopFallback parameter is true.
         * \param loopFallback Allow looping an animation that has no loop keys, i.e. fall back to use
         *                     the "start" and "stop" keys for looping?
         */
        void play(std::string_view groupname, const AnimPriority& priority, int blendMask, bool autodisable,
            float speedmult, std::string_view start, std::string_view stop, float startpoint, uint32_t loops,
            bool loopfallback = false);

        /** Adjust the speed multiplier of an already playing animation.
         */
        void adjustSpeedMult(const std::string& groupname, float speedmult);

        /// Mix matching bone rotations at the current movement time. The original state owns travel and events.
        bool setMovementPose(std::string_view group, std::string_view pose, float weight);
        float getMovementPoseWeight(std::string_view group, std::string_view pose) const;

        /** Returns true if the named animation group is playing. */
        bool isPlaying(std::string_view groupname) const;

        /// Returns true if no important animations are currently playing on the upper body.
        bool upperBodyReady() const;

        /** Gets info about the given animation group.
         * \param groupname Animation group to check.
         * \param complete Stores completion amount (0 = at start key, 0.5 = half way between start and stop keys), etc.
         * \param speedmult Stores the animation speed multiplier
         * \return True if the animation is active, false otherwise.
         */
        bool getInfo(std::string_view groupname, float* complete = nullptr, float* speedmult = nullptr,
            uint32_t* loopcount = nullptr) const;

        /// Returns the group name of the animation currently active on that bone group.
        std::string_view getActiveGroup(BoneGroup boneGroup) const;

        /// Get the absolute position in the animation track of the first text key with the given group.
        float getStartTime(const std::string& groupname) const;

        /// Get the absolute position in the animation track of the text key
        float getTextKeyTime(std::string_view textKey) const;

        void getTextKeyMaps(std::vector<const SceneUtil::TextKeyMap*>& out) const;

        /// Get the current absolute position in the animation track for the animation that is currently playing from
        /// the given group.
        float getCurrentTime(std::string_view groupname) const;

        /** Disables the specified animation group;
         * \param groupname Animation group to disable.
         */
        void disable(std::string_view groupname);

        /** Retrieves the velocity (in units per second) that the animation will move. */
        float getVelocity(std::string_view groupname) const;

        virtual osg::Vec3f runAnimation(float duration);

        /// Local: plays the groups another animation of the same actor plays, each at the same point between its
        /// start and stop keys, with the same priorities, masks and body turns. Its text keys are not handled. The
        /// player's shadow body follows the first-person body with it.
        void mirrorStates(const Animation& source);

        /// A blood stain where a hit landed (world position), in the given colour, riding the nearest bone.
        void addWound(const osg::Vec3f& position, const osg::Vec3f& color, float radius);
        /// Local: the ground underfoot (openmw-footsteps tells it each step): dirt gathered per step there (nullopt:
        /// unknown), its mud (0-1), the texture it shows (its average colour colours the dirt).
        void setGround(std::optional<float> dirt, float mud, std::string_view texture);

        void setLoopingEnabled(std::string_view groupname, bool enabled);

        /// This is typically called as part of runAnimation, but may be called manually if needed.
        void updateEffects();

        /// Return a node with the specified name, or nullptr if not existing.
        /// @note The matching is case-insensitive.
        const osg::Node* getNode(std::string_view name) const;

        bool hasNode(std::string_view name) const { return getNode(name) != nullptr; }

        /// Return the world transform of the node with the specified name, or nothing if not existing.
        std::optional<osg::Matrixf> getNodeWorldTransform(std::string_view name) const;

        /// The bones that can have flesh on them, by name.
        std::vector<std::pair<std::string_view, const osg::Node*>> getBones() const;

        /// Of a creature by its own model; empty for people, whose skin, clothes and armour hide it.
        const BodyFlesh& getFlesh() const;

        /// Where the parts of the body are, and how thick.
        std::vector<MWMechanics::BodyPart> getBodyParts() const;

        /// Return the world transform of the head: the "Head" node if there is one, otherwise "Bip01 Head".
        std::optional<osg::Matrixf> getHeadWorldTransform() const;

        MWWorld::MovementDirectionFlags getSupportedMovementDirections(
            std::span<const std::string_view> prefixes) const;

        bool getPlayScriptedOnly() const { return mPlayScriptedOnly; }
        void setPlayScriptedOnly(bool playScriptedOnly) { mPlayScriptedOnly = playScriptedOnly; }

        virtual bool useShieldAnimations() const { return false; }
        /// Whether the bones of a tail on the skeleton have a tail round them.
        virtual bool hasTail() const { return true; }
        virtual bool getWeaponsShown() const { return false; }
        virtual void showWeapons(bool showWeapon) {}

        /// Where the held weapon is, or nullopt for bare hands.
        virtual std::optional<MWMechanics::WeaponLine> getWeaponLine() { return std::nullopt; }
        virtual bool getCarriedLeftShown() const { return false; }
        virtual void showCarriedLeft(bool show) {}
        virtual void setWeaponGroup(const std::string& group, bool relativeDuration) {}
        virtual void setVampire(bool vampire) {}
        void setAlpha(float actorFade, float alpha);
        /// Give this actor's shadow casters its floor height (indoor shadow occlusion), updated in runAnimation.
        void enableShadowFloor();
        virtual void setPitchFactor(float factor) {}
        virtual void attachArrow() {}
        virtual void detachArrow() {}
        virtual void releaseArrow(float attackStrength, float attackWindUp) {}
        virtual void enableHeadAnimation(bool enable) {}
        // TODO: move outside of this class
        /// Makes this object glow, by placing a Light in its center.
        /// @param effect Controls the radius and intensity of the light.
        virtual void setLightEffect(float effect);

        virtual void setHeadPitch(float pitchRadians);
        virtual void setHeadYaw(float yawRadians);
        virtual float getHeadPitch() const;
        virtual float getHeadYaw() const;

        void setSideStepStyle(SideStepStyle style) { mSideStepStyle = style; }
        SideStepStyle getSideStepStyle() const { return mSideStepStyle; }

        virtual void setUpperBodyYawRadians(float v) { mUpperBodyYawRadians = v; }
        virtual void setLegsYawRadians(float v) { mLegsYawRadians = v; }
        virtual float getUpperBodyYawRadians() const { return mUpperBodyYawRadians; }
        virtual float getLegsYawRadians() const { return mLegsYawRadians; }
        virtual void setBodyPitchRadians(float v) { mBodyPitchRadians = v; }
        virtual float getBodyPitchRadians() const { return mBodyPitchRadians; }
        /// local: how fast the actor means to walk (x right, y ahead), without the surge of each step that the clip adds.
        virtual void setWalkVelocity(const osg::Vec2f& velocity) {}

        virtual void setAccurateAiming(bool enabled) {}

        // Visual ground alignment (creature slope pose). Only animations that own a slope
        // transform report state; others return nothing and ignore parameters.
        struct GroundAlignmentState
        {
            SceneUtil::CreatureSlope::Params mParams;
            osg::Vec3f mNormal; // support normal sampled this frame (world space)
            osg::Vec3f mUp; // smoothed rendered up direction (world space)
            float mSinkOffset = 0.f; // units the model is currently lowered by
            bool mOnTerrain = false; // pose fitted to terrain under the footprint, not the contact
        };
        virtual std::optional<GroundAlignmentState> getGroundAlignment() const { return std::nullopt; }
        virtual bool setGroundAlignment(const SceneUtil::CreatureSlope::Params& params) { return false; }
        virtual bool canBeHarvested() const { return false; }
        virtual void harvest(const MWWorld::Ptr& ptr) {}

        virtual void removeFromScene();

        std::optional<osg::Matrixf> getNodeTransformRelativeToBase(int nifRecordIndex);

    private:
        Animation(const Animation&);
        void operator=(Animation&);
    };

    class ObjectAnimation : public Animation
    {
    public:
        ObjectAnimation(const MWWorld::Ptr& ptr, const std::string& model, Resource::ResourceSystem* resourceSystem,
            bool animated, bool allowLight);

        bool canBeHarvested() const override;
        void harvest(const MWWorld::Ptr& ptr) override;
    };
}
#endif
