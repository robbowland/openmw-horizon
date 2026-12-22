#include "animation.hpp"
#include "footikcontroller.hpp"

#include <algorithm>
#include <array>
#include <cstdio>
#include <limits>
#include <optional>

#include <osg/BlendFunc>
#include <osg/Matrix>
#include <osg/MatrixTransform>
#include <osg/Switch>

#include <osg/Vec4f>
#include <osgParticle/ParticleProcessor>
#include <osgParticle/ParticleSystem>

#include <osgAnimation/Bone>
#include <osgAnimation/UpdateBone>

#include <components/debug/debuglog.hpp>

#include <components/nifosg/particle.hpp>

#include <components/resource/animblendrulesmanager.hpp>
#include <components/resource/imagemanager.hpp>
#include <components/resource/resourcesystem.hpp>
#include <components/resource/keyframemanager.hpp>
#include <components/resource/scenemanager.hpp>

#include <components/esm3/loadcont.hpp>
#include <components/esm3/loadcrea.hpp>
#include <components/esm3/loadmgef.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/esm3/loadrace.hpp>
#include <components/esm4/loadligh.hpp>

#include <components/misc/constants.hpp>
#include <components/misc/pathhelpers.hpp>
#include <components/misc/resourcehelpers.hpp>

#include <components/vfs/manager.hpp>
#include <components/vfs/pathutil.hpp>
#include <components/vfs/recursivedirectoryiterator.hpp>

#include <components/sceneutil/keyframe.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/lightutil.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/shadow.hpp>
#include <components/sceneutil/skeleton.hpp>
#include <components/sceneutil/statesetupdater.hpp>
#include <components/sceneutil/util.hpp>
#include <components/sceneutil/visitor.hpp>

#include <components/settings/values.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/luamanager.hpp"
#include "../mwbase/world.hpp"
#include "../mwphysics/collisiontype.hpp"
#include "../mwphysics/raycasting.hpp"
#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/containerstore.hpp"
#include "../mwworld/esmstore.hpp"

#include "../mwmechanics/character.hpp" // FIXME: for MWMechanics::Priority
#include "../mwmechanics/weapontype.hpp"

#include "actorutil.hpp"
#include "rotatecontroller.hpp"
#include "util.hpp"

#include <components/myguiplatform/myguirendermanager.hpp>
#include "vismask.hpp"
#include "windowlights.hpp"

namespace
{
    /// Removes all particle systems and related nodes in a subgraph.
    class RemoveParticlesVisitor : public osg::NodeVisitor
    {
    public:
        RemoveParticlesVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Node& node) override
        {
            if (dynamic_cast<osgParticle::ParticleProcessor*>(&node))
                mToRemove.emplace_back(&node);

            traverse(node);
        }

        void apply(osg::Drawable& drw) override
        {
            if (osgParticle::ParticleSystem* partsys = dynamic_cast<osgParticle::ParticleSystem*>(&drw))
                mToRemove.emplace_back(partsys);
        }

        void remove()
        {
            for (osg::Node* node : mToRemove)
            {
                // FIXME: a Drawable might have more than one parent
                if (node->getNumParents())
                    node->getParent(0)->removeChild(node);
            }
            mToRemove.clear();
        }

    private:
        std::vector<osg::ref_ptr<osg::Node>> mToRemove;
    };

    class DayNightCallback : public SceneUtil::NodeCallback<DayNightCallback, osg::Switch*>
    {
    public:
        explicit DayNightCallback(const MWRender::WindowLights::NightHours& hours)
            : mHours(hours)
        {
        }

        void operator()(osg::Switch* node, osg::NodeVisitor* nv)
        {
            const MWBase::World& world = *MWBase::Environment::get().getWorld();
            unsigned int state = world.getNightDayMode();
            // after its people's bedtime the window shows its day (unlit) child
            if (state == 1 && !mHours.lit(world.getTimeStamp().getHour()))
                state = 0;
            const unsigned int newState = node->getNumChildren() > state ? state : 0;

            const osg::Switch::ValueList& values = node->getValueList();
            if (newState >= values.size() || !values[newState] || std::count(values.begin(), values.end(), true) != 1)
                node->setSingleChildOn(newState);

            traverse(node, nv);
        }

    private:
        MWRender::WindowLights::NightHours mHours;
    };

    class AddSwitchCallbacksVisitor : public osg::NodeVisitor
    {
    public:
        explicit AddSwitchCallbacksVisitor(const MWRender::WindowLights::NightHours& hours)
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            , mHours(hours)
        {
        }

        void apply(osg::Switch& switchNode) override
        {
            if (switchNode.getName() == Constants::NightDayLabel)
                switchNode.addUpdateCallback(new DayNightCallback(mHours));

            traverse(switchNode);
        }

    private:
        MWRender::WindowLights::NightHours mHours;
    };

    class HarvestVisitor : public osg::NodeVisitor
    {
    public:
        HarvestVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Switch& node) override
        {
            if (node.getName() == Constants::HerbalismLabel)
            {
                node.setSingleChildOn(1);
            }

            traverse(node);
        }
    };

    bool equalsParts(std::string_view value, std::string_view s1, std::string_view s2, std::string_view s3 = {})
    {
        if (value.starts_with(s1))
        {
            value = value.substr(s1.size());
            if (value.starts_with(s2))
                return value.substr(s2.size()) == s3;
        }
        return false;
    }

    float calcAnimVelocity(const SceneUtil::TextKeyMap& keys, const SceneUtil::KeyframeController* nonaccumctrl,
        const osg::Vec3f& accum, std::string_view groupname)
    {
        float starttime = std::numeric_limits<float>::max();
        float stoptime = 0.0f;

        // Pick the last Loop Stop key and the last Loop Start key.
        // This is required because of broken text keys in AshVampire.nif.
        // It has *two* WalkForward: Loop Stop keys at different times, the first one is used for stopping playback
        // but the animation velocity calculation uses the second one.
        // As result the animation velocity calculation is not correct, and this incorrect velocity must be replicated,
        // because otherwise the Creature's Speed (dagoth uthol) would not be sufficient to move fast enough.
        auto keyiter = keys.rbegin();
        while (keyiter != keys.rend())
        {
            if (equalsParts(keyiter->second, groupname, ": start")
                || equalsParts(keyiter->second, groupname, ": loop start"))
            {
                starttime = keyiter->first;
                break;
            }
            ++keyiter;
        }
        keyiter = keys.rbegin();
        while (keyiter != keys.rend())
        {
            if (equalsParts(keyiter->second, groupname, ": stop"))
                stoptime = keyiter->first;
            else if (equalsParts(keyiter->second, groupname, ": loop stop"))
            {
                stoptime = keyiter->first;
                break;
            }
            ++keyiter;
        }

        if (stoptime > starttime)
        {
            osg::Vec3f startpos = osg::componentMultiply(nonaccumctrl->getTranslation(starttime), accum);
            osg::Vec3f endpos = osg::componentMultiply(nonaccumctrl->getTranslation(stoptime), accum);

            return (startpos - endpos).length() / (stoptime - starttime);
        }

        return 0.0f;
    }

    class GetExtendedBonesVisitor : public osg::NodeVisitor
    {
    public:
        GetExtendedBonesVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        void apply(osg::Node& node) override
        {
            if (SceneUtil::hasUserDescription(&node, "CustomBone"))
            {
                mFoundBones.emplace_back(&node, node.getParent(0));
                return;
            }

            traverse(node);
        }

        std::vector<std::pair<osg::Node*, osg::Group*>> mFoundBones;
    };

    class RemoveFinishedCallbackVisitor : public SceneUtil::RemoveVisitor
    {
    public:
        bool mHasMagicEffects;

        RemoveFinishedCallbackVisitor()
            : RemoveVisitor()
            , mHasMagicEffects(false)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            traverse(node);

            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                // We should remove empty transformation nodes and finished callbacks here
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    if (vfxCallback->mFinished)
                        mToRemove.emplace_back(node.asNode(), node.getParent(0));
                    else
                        mHasMagicEffects = true;
                }
            }
        }

        void apply(osg::Geometry&) override {}
    };

    class RemoveCallbackVisitor : public SceneUtil::RemoveVisitor
    {
    public:
        bool mHasMagicEffects;

        RemoveCallbackVisitor()
            : RemoveVisitor()
            , mHasMagicEffects(false)
        {
        }

        RemoveCallbackVisitor(std::string_view effectId)
            : RemoveVisitor()
            , mHasMagicEffects(false)
            , mEffectId(effectId)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            traverse(node);

            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    bool toRemove = mEffectId == "" || vfxCallback->mParams.mEffectId == mEffectId;
                    if (toRemove)
                        mToRemove.emplace_back(node.asNode(), node.getParent(0));
                    else
                        mHasMagicEffects = true;
                }
            }
        }

        void apply(osg::Geometry&) override {}

    private:
        std::string_view mEffectId;
    };

    class FindVfxCallbacksVisitor : public osg::NodeVisitor
    {
    public:
        std::vector<MWRender::UpdateVfxCallback*> mCallbacks;

        FindVfxCallbacksVisitor()
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
        {
        }

        FindVfxCallbacksVisitor(std::string_view effectId)
            : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            , mEffectId(effectId)
        {
        }

        void apply(osg::Node& node) override { traverse(node); }

        void apply(osg::MatrixTransform& node) override
        {
            osg::Callback* callback = node.getUpdateCallback();
            if (callback)
            {
                MWRender::UpdateVfxCallback* vfxCallback = dynamic_cast<MWRender::UpdateVfxCallback*>(callback);
                if (vfxCallback)
                {
                    if (mEffectId == "" || vfxCallback->mParams.mEffectId == mEffectId)
                    {
                        mCallbacks.push_back(vfxCallback);
                    }
                }
            }
            traverse(node);
        }

        void apply(osg::Geometry&) override {}

    private:
        std::string_view mEffectId;
    };

    void assignBoneBlendCallbackRecursive(MWRender::BoneAnimBlendController* controller, osg::Node* parent, bool isRoot)
    {
        // Attempt to cast node to an osgAnimation::Bone
        if (!isRoot && dynamic_cast<osgAnimation::Bone*>(parent))
        {
            // Wrapping in a custom callback object allows for nested callback chaining, otherwise it has link to self
            // issues we need to share the base BoneAnimBlendController as that contains blending information and is
            // guaranteed to update before
            osgAnimation::Bone* bone = static_cast<osgAnimation::Bone*>(parent);
            osg::ref_ptr<osg::Callback> cb = new MWRender::BoneAnimBlendControllerWrapper(controller, bone);

            // Ensure there is no other AnimBlendController - this can happen when using
            // multiple animations with different roots, such as NPC animation
            osg::Callback* updateCb = bone->getUpdateCallback();
            while (updateCb)
            {
                if (dynamic_cast<MWRender::BoneAnimBlendController*>(updateCb))
                {
                    osg::ref_ptr<osg::Callback> nextCb = updateCb->getNestedCallback();
                    bone->removeUpdateCallback(updateCb);
                    updateCb = nextCb;
                }
                else
                {
                    updateCb = updateCb->getNestedCallback();
                }
            }

            // Find UpdateBone callback and bind to just after that (order is important)
            // NOTE: if it doesn't have an UpdateBone callback, we shouldn't be doing blending!
            updateCb = bone->getUpdateCallback();
            while (updateCb)
            {
                if (dynamic_cast<osgAnimation::UpdateBone*>(updateCb))
                {
                    // Override the immediate callback after the UpdateBone
                    osg::ref_ptr<osg::Callback> lastCb = updateCb->getNestedCallback();
                    updateCb->setNestedCallback(cb);
                    if (lastCb)
                        cb->setNestedCallback(lastCb);
                    break;
                }

                updateCb = updateCb->getNestedCallback();
            }
        }

        // Traverse child bones if this is a group
        osg::Group* group = parent->asGroup();
        if (group)
            for (unsigned int i = 0; i < group->getNumChildren(); ++i)
                assignBoneBlendCallbackRecursive(controller, group->getChild(i), false);
    }
}

namespace MWRender
{
    class TransparencyUpdater : public SceneUtil::StateSetUpdater
    {
    public:
        TransparencyUpdater(float actorFade, float alpha)
            : mActorFade(actorFade)
            , mAlpha(alpha)
        {
        }

        void setAlpha(float actorFade, float alpha)
        {
            mActorFade = actorFade;
            mAlpha = alpha;
        }

    protected:
        void setDefaults(osg::StateSet* stateset) override
        {
            osg::BlendFunc* blendfunc(new osg::BlendFunc);
            stateset->setAttributeAndModes(blendfunc, osg::StateAttribute::ON);

            stateset->setRenderingHint(osg::StateSet::TRANSPARENT_BIN);
            stateset->setRenderBinMode(osg::StateSet::OVERRIDE_RENDERBIN_DETAILS);

            stateset->addUniform(new osg::Uniform("alpha", mAlpha));
            stateset->addUniform(new osg::Uniform("actorFade", mActorFade));
        }

        void apply(osg::StateSet* stateset, osg::NodeVisitor* /*nv*/) override
        {
            stateset->getUniform("actorFade")->set(mActorFade);
            stateset->getUniform("alpha")->set(mAlpha);
        }

    private:
        float mActorFade;
        float mAlpha;
    };

    // The height of the floor an actor stands on, for its shadow casters: indoors, a receiver well below it (the room
    // below an open balcony) drops the actor's shadow (SceneUtil::MWShadowTechnique, shadows_fragment.glsl).
    class ShadowFloorUpdater : public SceneUtil::StateSetUpdater
    {
    public:
        // Only while indoor shadow occlusion runs: otherwise the uniform would keep the actor's shadow casters out of
        // ShadowsBin's merged state for nothing.
        bool run(osg::Object* object, osg::Object* data) override
        {
            if (SceneUtil::ShadowManager::instance().isOcclusionActive())
                return SceneUtil::StateSetUpdater::run(object, data);
            return osg::Callback::traverse(object, data);
        }

        // Flying or swimming: nothing below to keep the shadow to.
        static constexpr float sNoFloor = -1e30f;

        void update(float z, bool onGround, bool unsupported)
        {
            if (unsupported)
                mFloor = sNoFloor;
            // in the air (a jump), the floor it left, until it falls below it
            else if (onGround || mFloor == sNoFloor || z < mFloor)
                mFloor = z;
        }

    protected:
        void setDefaults(osg::StateSet* stateset) override
        {
            stateset->addUniform(new osg::Uniform("shadowCasterFloor", mFloor));
        }

        void apply(osg::StateSet* stateset, osg::NodeVisitor* /*nv*/) override
        {
            stateset->getUniform("shadowCasterFloor")->set(mFloor);
        }

    private:
        float mFloor = sNoFloor;
    };

    struct Animation::AnimSource
    {
        std::shared_ptr<const SceneUtil::TextKeyMap> mTextKeys;

        /// Empty until needed: see getKeyframes.
        std::shared_ptr<const SceneUtil::KeyframeHolder> mKeyframes;

        /// The file and the skeleton, for the warning about a bone the skeleton lacks.
        VFS::Path::Normalized mName;
        std::string mBaseModel;

        /// Empty until one of the animations plays: see Animation::getControllers.
        std::optional<std::array<ControllerMap, sNumBlendMasks>> mControllerMaps;

        const SceneUtil::TextKeyMap& getTextKeys() const { return *mTextKeys; }

        /// Loads the file the first time and keeps it. Without any controller if it is damaged.
        const SceneUtil::KeyframeHolder& getKeyframes(Resource::KeyframeManager& manager);

        /// The file's own controller of a bone, or nullptr. It is shared by every actor: only for reading its keys.
        const SceneUtil::KeyframeController* findController(std::string_view bone, Resource::KeyframeManager& manager);

        std::shared_ptr<const SceneUtil::AnimBlendRules> mAnimBlendRules;
    };

    struct Animation::MovementPose
    {
        std::string mName;
        std::shared_ptr<AnimSource> mSource;
        float mWeight;
    };

    void UpdateVfxCallback::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        traverse(node, nv);

        if (mFinished)
            return;

        double newTime = nv->getFrameStamp()->getSimulationTime();
        if (mStartingTime == 0)
        {
            mStartingTime = newTime;
            return;
        }

        double duration = newTime - mStartingTime;
        mStartingTime = newTime;

        mParams.mAnimTime->addTime(static_cast<float>(duration));
        if (mParams.mAnimTime->getTime() >= mParams.mMaxControllerLength)
        {
            if (mParams.mLoop)
            {
                // Start from the beginning again; carry over the remainder
                // Not sure if this is actually needed, the controller function might already handle loops
                float remainder = mParams.mAnimTime->getTime() - mParams.mMaxControllerLength;
                mParams.mAnimTime->resetTime(remainder);
            }
            else
            {
                // Hide effect immediately
                node->setNodeMask(0);
                mFinished = true;
            }
        }
    }

    class ResetAccumRootCallback : public SceneUtil::NodeCallback<ResetAccumRootCallback, osg::MatrixTransform*>
    {
    public:
        void operator()(osg::MatrixTransform* transform, osg::NodeVisitor* nv)
        {
            osg::Matrix mat = transform->getMatrix();
            osg::Vec3f position = mat.getTrans();
            position = osg::componentMultiply(mResetAxes, position);
            mat.setTrans(position);
            transform->setMatrix(mat);

            traverse(transform, nv);
        }

        void setAccumulate(const osg::Vec3f& accumulate)
        {
            // anything that accumulates (1.f) should be reset in the callback to (0.f)
            mResetAxes.x() = accumulate.x() != 0.f ? 0.f : 1.f;
            mResetAxes.y() = accumulate.y() != 0.f ? 0.f : 1.f;
            mResetAxes.z() = accumulate.z() != 0.f ? 0.f : 1.f;
        }

    private:
        osg::Vec3f mResetAxes;
    };

    Animation::Animation(
        const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode, Resource::ResourceSystem* resourceSystem)
        : mInsert(std::move(parentNode))
        , mSkeleton(nullptr)
        , mNodeMapCreated(false)
        , mPtr(ptr)
        , mResourceSystem(resourceSystem)
        , mAccumulate(1.f, 1.f, 0.f)
        , mTextKeyListener(nullptr)
        , mHeadYawRadians(0.f)
        , mHeadPitchRadians(0.f)
        , mUpperBodyYawRadians(0.f)
        , mLegsYawRadians(0.f)
        , mBodyPitchRadians(0.f)
        , mHasMagicEffects(false)
        , mAlpha(1.f)
        , mActorFade(1.f)
        , mPlayScriptedOnly(false)
        , mRequiresBoneMap(false)
    {
        for (size_t i = 0; i < sNumBlendMasks; i++)
            mAnimationTimePtr[i] = std::make_shared<AnimationTime>();

        mLightListCallback = new SceneUtil::LightListCallback;
    }

    Animation::~Animation()
    {
        removeFromSceneImpl();
    }

    void Animation::setActive(int active)
    {
        if (mSkeleton)
            mSkeleton->setActive(static_cast<SceneUtil::Skeleton::ActiveType>(active));
    }

    void Animation::updatePtr(const MWWorld::Ptr& ptr)
    {
        mPtr = ptr;
    }

    void Animation::setAccumulation(const osg::Vec3f& accum)
    {
        mAccumulate = accum;

        if (mResetAccumRootCallback)
            mResetAccumRootCallback->setAccumulate(mAccumulate);
    }

    // controllerName is used for Collada animated deforming models
    size_t Animation::detectBlendMask(const osg::Node* node, const std::string& controllerName) const
    {
        static const std::string_view sBlendMaskRoots[sNumBlendMasks] = {
            "", /* Lower body / character root */
            "Bip01 Spine1", /* Torso */
            "Bip01 L Clavicle", /* Left arm */
            "Bip01 R Clavicle", /* Right arm */
        };

        while (node != mObjectRoot)
        {
            const std::string& name = node->getName();
            for (size_t i = 1; i < sNumBlendMasks; i++)
            {
                if (name == sBlendMaskRoots[i] || controllerName == sBlendMaskRoots[i])
                    return i;
            }

            assert(node->getNumParents() > 0);

            node = node->getParent(0);
        }

        return 0;
    }

    const SceneUtil::KeyframeHolder& Animation::AnimSource::getKeyframes(Resource::KeyframeManager& manager)
    {
        if (mKeyframes == nullptr)
        {
            try
            {
                mKeyframes = manager.get(mName);
            }
            catch (const std::exception& e)
            {
                Log(Debug::Error) << "Failed to load animation " << mName << ": " << e.what();
                mKeyframes = std::make_shared<SceneUtil::KeyframeHolder>();
            }
        }
        return *mKeyframes;
    }

    const SceneUtil::KeyframeController* Animation::AnimSource::findController(
        std::string_view bone, Resource::KeyframeManager& manager)
    {
        for (const auto& [name, controller] : getKeyframes(manager).mKeyframeControllers)
            if (Misc::StringUtils::ciEqual(name, bone))
                return controller;
        return nullptr;
    }

    Animation::ControllerMap& Animation::getControllers(AnimSource& source, size_t blendMask)
    {
        if (!source.mControllerMaps.has_value())
        {
            source.mControllerMaps.emplace();
            const NodeMap& nodeMap = getNodeMap();
            for (const auto& [name, controller] :
                source.getKeyframes(*mResourceSystem->getKeyframeManager()).mKeyframeControllers)
            {
                std::string bonename = Misc::StringUtils::lowerCase(name);
                NodeMap::const_iterator found = nodeMap.find(bonename);
                if (found == nodeMap.end())
                {
                    Log(Debug::Warning) << "Warning: addAnimSource: can't find bone '" + bonename << "' in "
                                        << source.mBaseModel << " (referenced by " << source.mName << ")";
                    continue;
                }

                const size_t boneMask = detectBlendMask(found->second, controller->getName());

                // clone the controller, because each Animation needs its own ControllerSource
                osg::ref_ptr<SceneUtil::KeyframeController> cloned
                    = osg::clone(controller.get(), osg::CopyOp::SHALLOW_COPY);
                cloned->setSource(mAnimationTimePtr[boneMask]);

                (*source.mControllerMaps)[boneMask].emplace(std::move(bonename), std::move(cloned));
            }
        }
        return (*source.mControllerMaps)[blendMask];
    }

    void Animation::loadAdditionalAnimations(VFS::Path::NormalizedView model, const std::string& baseModel)
    {
        constexpr VFS::Path::NormalizedView meshes("meshes/");
        if (!model.value().starts_with(meshes.value()))
            return;

        std::string path(model.value());

        constexpr VFS::Path::NormalizedView animations("animations/");
        path.replace(0, meshes.value().size(), animations.value());

        const std::string::size_type extensionStart = path.find_last_of(VFS::Path::extensionSeparator);
        if (extensionStart == std::string::npos)
            return;

        path.replace(extensionStart, path.size() - extensionStart, "/");

        constexpr VFS::Path::ExtensionView kf("kf");
        for (const VFS::Path::Normalized& name : mResourceSystem->getVFS()->getRecursiveDirectoryIterator(path))
            if (name.extension() == kf)
                addSingleAnimSource(name, baseModel);
    }

    void Animation::addAnimSource(std::string_view model, const std::string& baseModel)
    {
        constexpr VFS::Path::ExtensionView kf("kf");
        constexpr VFS::Path::ExtensionView nif("nif");

        VFS::Path::Normalized kfname(model);

        if (kfname.extension() == nif)
            kfname.changeExtension(kf);

        const std::size_t sources = mAnimSources.size();

        addSingleAnimSource(kfname, baseModel);

        if (Settings::game().mUseAdditionalAnimSources)
            loadAdditionalAnimations(kfname, baseModel);

        // Once for all the files, as it visits the whole model.
        if (mAnimSources.size() != sources)
        {
            SceneUtil::AssignControllerSourcesVisitor assignVisitor(mAnimationTimePtr[0]);
            mObjectRoot->accept(assignVisitor);
        }
    }

    std::shared_ptr<Animation::AnimSource> Animation::addSingleAnimSource(
        VFS::Path::NormalizedView kfname, const std::string& baseModel)
    {
        if (!mResourceSystem->getVFS()->exists(kfname))
            return nullptr;

        Resource::KeyframeManager& keyframeManager = *mResourceSystem->getKeyframeManager();
        std::shared_ptr<const SceneUtil::TextKeyMap> textKeys = keyframeManager.getTextKeys(kfname);

        if (textKeys->empty())
            return nullptr;

        std::shared_ptr<AnimSource> animsrc = std::make_shared<AnimSource>();

        animsrc->mTextKeys = std::move(textKeys);
        animsrc->mName = kfname;
        animsrc->mBaseModel = baseModel;

        mAnimSources.push_back(animsrc);

        mSupportedDirections.clear();
        for (const std::string& group : mAnimSources.back()->getTextKeys().getGroups())
            mSupportedAnimations.insert(group);

        // Determine the movement accumulation bone if necessary
        if (!mAccumRoot)
        {
            // Priority matters! bip01 is preferred.
            static const std::initializer_list<std::string_view> accumRootNames = { "bip01", "root bone" };
            const NodeMap& nodeMap = getNodeMap();
            NodeMap::const_iterator found = nodeMap.end();
            for (const std::string_view& name : accumRootNames)
            {
                found = nodeMap.find(name);
                if (found == nodeMap.end())
                    continue;
                if (animsrc->findController(name, keyframeManager) != nullptr)
                {
                    mAccumRoot = found->second;
                    break;
                }
            }
        }

        // Get the blending rules
        if (Settings::game().mSmoothAnimTransitions)
        {
            constexpr VFS::Path::ExtensionView yaml("yaml");

            // Note, even if the actual config is .json - we should send a .yaml path to AnimBlendRulesManager, the
            // manager will check for .json if it will not find a specified .yaml file.
            VFS::Path::Normalized blendConfigPath(kfname);
            blendConfigPath.changeExtension(yaml);

            // globalBlendConfigPath is only used with actors! Objects have no default blending.
            constexpr VFS::Path::NormalizedView globalBlendConfigPath("animations/animation-config.yaml");

            std::shared_ptr<const SceneUtil::AnimBlendRules> blendRules;
            if (mPtr.getClass().isActor())
            {
                blendRules
                    = mResourceSystem->getAnimBlendRulesManager()->getRules(globalBlendConfigPath, blendConfigPath);
                if (blendRules == nullptr)
                    Log(Debug::Warning) << "Unable to find animation blending rules: '" << blendConfigPath << "' or '"
                                        << globalBlendConfigPath << "'";
            }
            else
            {
                blendRules = mResourceSystem->getAnimBlendRulesManager()->getRules(blendConfigPath, blendConfigPath);
            }

            // At this point blendRules will either be nullptr or an AnimBlendRules instance with > 0 rules inside.
            animsrc->mAnimBlendRules = std::move(blendRules);
        }

        return animsrc;
    }

    void Animation::clearAnimSources()
    {
        mStates.clear();

        for (size_t i = 0; i < sNumBlendMasks; i++)
            mAnimationTimePtr[i]->setTimePtr(std::shared_ptr<float>());

        mAccumCtrl = nullptr;

        mSupportedAnimations.clear();
        mSupportedDirections.clear();
        mAnimSources.clear();

        mAnimVelocities.clear();
    }

    bool Animation::hasAnimation(std::string_view anim) const
    {
        return mSupportedAnimations.find(anim) != mSupportedAnimations.end();
    }

    bool Animation::isLoopingAnimation(std::string_view group) const
    {
        // In Morrowind, a some animation groups are always considered looping, regardless
        // of loop start/stop keys.
        // To be match vanilla behavior we probably only need to check this list, but we don't
        // want to prevent modded animations with custom group names from looping either.
        static const std::unordered_set<std::string_view> loopingAnimations = { "walkforward", "walkback", "walkleft",
            "walkright", "swimwalkforward", "swimwalkback", "swimwalkleft", "swimwalkright", "runforward", "runback",
            "runleft", "runright", "swimrunforward", "swimrunback", "swimrunleft", "swimrunright", "sneakforward",
            "sneakback", "sneakleft", "sneakright", "turnleft", "turnright", "swimturnleft", "swimturnright",
            "spellturnleft", "spellturnright", "torch", "idle", "idle2", "idle3", "idle4", "idle5", "idle6", "idle7",
            "idle8", "idle9", "idlesneak", "idlestorm", "idleswim", "jump", "inventoryhandtohand",
            "inventoryweapononehand", "inventoryweapontwohand", "inventoryweapontwowide" };
        static const std::vector<std::string_view> shortGroups = MWMechanics::getAllWeaponTypeShortGroups();

        if (getTextKeyTime(std::string(group) + ": loop start") >= 0)
            return true;

        // Most looping animations have variants for each weapon type shortgroup.
        // Just remove the shortgroup instead of enumerating all of the possible animation groupnames.
        // Make sure we pick the longest shortgroup so e.g. "bow" doesn't get picked over "crossbow"
        // when the shortgroup is crossbow.
        std::size_t suffixLength = 0;
        for (std::string_view suffix : shortGroups)
        {
            if (suffix.length() > suffixLength && group.ends_with(suffix))
            {
                suffixLength = suffix.length();
            }
        }
        group.remove_suffix(suffixLength);

        return loopingAnimations.count(group) > 0;
    }

    float Animation::getStartTime(const std::string& groupname) const
    {
        for (AnimSourceList::const_reverse_iterator iter(mAnimSources.rbegin()); iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& keys = (*iter)->getTextKeys();

            const auto found = keys.findGroupStart(groupname);
            if (found != keys.end())
                return found->first;
        }
        return -1.f;
    }

    float Animation::getTextKeyTime(std::string_view textKey) const
    {
        for (AnimSourceList::const_reverse_iterator iter(mAnimSources.rbegin()); iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& keys = (*iter)->getTextKeys();

            for (auto iterKey = keys.begin(); iterKey != keys.end(); ++iterKey)
            {
                if (iterKey->second.starts_with(textKey))
                    return iterKey->first;
            }
        }

        return -1.f;
    }

    void Animation::getTextKeyMaps(std::vector<const SceneUtil::TextKeyMap*>& out) const
    {
        for (const auto& source : mAnimSources)
            out.push_back(&source->getTextKeys());
    }

    void Animation::handleTextKey(AnimState& state, std::string_view groupname,
        SceneUtil::TextKeyMap::ConstIterator key, const SceneUtil::TextKeyMap& map)
    {
        std::string_view evt = key->second;

        if (evt.starts_with(groupname) && evt.substr(groupname.size()).starts_with(": "))
        {
            size_t off = groupname.size() + 2;
            if (evt.substr(off) == "loop start")
                state.mLoopStartTime = key->first;
            else if (evt.substr(off) == "loop stop")
                state.mLoopStopTime = key->first;
        }

        try
        {
            if (mTextKeyListener != nullptr)
                mTextKeyListener->handleTextKey(groupname, key, map);
        }
        catch (std::exception& e)
        {
            Log(Debug::Error) << "Error handling text key " << evt << ": " << e.what();
        }
    }

    void Animation::play(std::string_view groupname, const AnimPriority& priority, int blendMask, bool autodisable,
        float speedmult, std::string_view start, std::string_view stop, float startpoint, uint32_t loops,
        bool loopfallback)
    {
        if (!mObjectRoot || mAnimSources.empty())
            return;

        if (groupname.empty())
        {
            resetActiveGroups();
            return;
        }

        AnimStateMap::iterator foundstateiter = mStates.find(groupname);
        if (foundstateiter != mStates.end())
        {
            foundstateiter->second.mPriority = priority;
        }

        AnimStateMap::iterator stateiter = mStates.begin();
        while (stateiter != mStates.end())
        {
            if (stateiter->second.mPriority == priority && stateiter->first != groupname)
            {
                animationEnded(stateiter->second);
                stateiter = mStates.erase(stateiter);
            }
            else
                ++stateiter;
        }

        if (foundstateiter != mStates.end())
        {
            resetActiveGroups();
            return;
        }

        /* Look in reverse; last-inserted source has priority. */
        AnimState state;
        AnimSourceList::reverse_iterator iter(mAnimSources.rbegin());
        for (; iter != mAnimSources.rend(); ++iter)
        {
            const SceneUtil::TextKeyMap& textkeys = (*iter)->getTextKeys();
            if (reset(state, textkeys, groupname, start, stop, startpoint, loopfallback))
            {
                state.mSource = *iter;
                state.mSpeedMult = speedmult;
                state.mLoopCount = loops;
                state.mPlaying = (state.getTime() < state.mStopTime);
                state.mPriority = priority;
                state.mBlendMask = blendMask;
                state.mAutoDisable = autodisable;
                state.mGroupname = groupname;
                state.mStartKey = start;
                state.mStopKey = stop;
                mStates[std::string{ groupname }] = state;

                if (state.mPlaying)
                {
                    auto textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, groupname, textkey, textkeys);
                        ++textkey;
                    }
                }

                if (state.getTime() >= state.mLoopStopTime && state.mLoopCount > 0)
                {
                    state.mLoopCount--;
                    state.setTime(state.mLoopStartTime);
                    state.mPlaying = true;
                    if (state.getTime() >= state.mLoopStopTime)
                        break;

                    auto textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, groupname, textkey, textkeys);
                        ++textkey;
                    }
                }

                break;
            }
        }

        resetActiveGroups();
    }

    bool Animation::reset(AnimState& state, const SceneUtil::TextKeyMap& keys, std::string_view groupname,
        std::string_view start, std::string_view stop, float startpoint, bool loopfallback)
    {
        // Look for text keys in reverse. This normally wouldn't matter, but for some reason undeadwolf_2.nif has two
        // separate walkforward keys, and the last one is supposed to be used.
        auto groupend = keys.rbegin();
        for (; groupend != keys.rend(); ++groupend)
        {
            if (groupend->second.starts_with(groupname) && groupend->second.compare(groupname.size(), 2, ": ") == 0)
                break;
        }

        auto startkey = groupend;
        while (startkey != keys.rend() && !equalsParts(startkey->second, groupname, ": ", start))
            ++startkey;
        if (startkey == keys.rend() && start == "loop start")
        {
            startkey = groupend;
            while (startkey != keys.rend() && !equalsParts(startkey->second, groupname, ": start"))
                ++startkey;
        }
        if (startkey == keys.rend())
            return false;

        auto stopkey = groupend;
        std::size_t checkLength = groupname.size() + 2 + stop.size();
        while (stopkey != keys.rend()
            // We have to ignore extra garbage at the end.
            // The Scrib's idle3 animation has "Idle3: Stop." instead of "Idle3: Stop".
            // Why, just why? :(
            && !equalsParts(std::string_view{ stopkey->second }.substr(0, checkLength), groupname, ": ", stop))
            ++stopkey;
        if (stopkey == keys.rend())
            return false;

        if (startkey->first > stopkey->first)
            return false;

        state.mStartTime = startkey->first;
        if (loopfallback)
        {
            state.mLoopStartTime = startkey->first;
            state.mLoopStopTime = stopkey->first;
        }
        else
        {
            state.mLoopStartTime = startkey->first;
            state.mLoopStopTime = std::numeric_limits<float>::max();
        }
        state.mStopTime = stopkey->first;

        state.setTime(state.mStartTime + ((state.mStopTime - state.mStartTime) * startpoint));

        // mLoopStartTime and mLoopStopTime normally get assigned when encountering these keys while playing the
        // animation (see handleTextKey). But if startpoint is already past these keys, or start time is == stop time,
        // we need to assign them now.

        auto key = groupend;
        for (; key != startkey && key != keys.rend(); ++key)
        {
            if (key->first > state.getTime())
                continue;

            if (equalsParts(key->second, groupname, ": loop start"))
                state.mLoopStartTime = key->first;
            else if (equalsParts(key->second, groupname, ": loop stop"))
                state.mLoopStopTime = key->first;
        }

        return true;
    }

    void Animation::setTextKeyListener(TextKeyListener* listener)
    {
        mTextKeyListener = listener;
    }

    const Animation::NodeMap& Animation::getNodeMap() const
    {
        if (!mNodeMapCreated && mObjectRoot)
        {
            // If the base of this animation is an osgAnimation, we should map the bones not matrix transforms
            if (mRequiresBoneMap)
            {
                SceneUtil::NodeMapVisitorBoneOnly visitor(mNodeMap);
                mObjectRoot->accept(visitor);
            }
            else
            {
                SceneUtil::NodeMapVisitor visitor(mNodeMap);
                mObjectRoot->accept(visitor);
            }
            mNodeMapCreated = true;
        }
        return mNodeMap;
    }

    template <typename ControllerType>
    inline osg::Callback* Animation::handleBlendTransform(const osg::ref_ptr<osg::Node>& node,
        osg::ref_ptr<SceneUtil::KeyframeController> keyframeController,
        std::map<osg::ref_ptr<osg::Node>, osg::ref_ptr<ControllerType>>& blendControllers,
        const AnimBlendStateData& stateData, const std::shared_ptr<const SceneUtil::AnimBlendRules>& blendRules,
        const AnimState& active, size_t blendMask, const std::string& bone)
    {
        osg::ref_ptr<ControllerType> animController;
        if (blendControllers.contains(node))
        {
            animController = blendControllers.at(node);
            animController->setKeyframeTrack(keyframeController, stateData, blendRules);
        }
        else
        {
            animController = new ControllerType(keyframeController, stateData, blendRules);
            blendControllers.emplace(node, animController);

            if constexpr (std::is_same_v<ControllerType, BoneAnimBlendController>)
                assignBoneBlendCallbackRecursive(animController, node, true);
        }

        keyframeController->mTime = active.mTime;

        osg::Callback* asCallback = animController->getAsCallback();
        if constexpr (std::is_same_v<ControllerType, BoneAnimBlendController>)
        {
            // IMPORTANT: we must gather all transforms at point of change before next update
            // instead of at the root update callback because the root bone may require blending.
            if (animController->getBlendTrigger())
                animController->gatherRecursiveBoneTransforms(static_cast<osgAnimation::Bone*>(node.get()));

            // Register blend callback after the initial animation callback
            node->addUpdateCallback(asCallback);
            mActiveControllers.emplace_back(node, asCallback);

            return keyframeController->getAsCallback();
        }
        else
        {
            animController->setPose(nullptr, nullptr);
            if (const auto& pose = active.mPose; pose && node != mAccumRoot)
            {
                const auto& tracks = getControllers(*pose->mSource, blendMask);
                if (const auto track = tracks.find(bone); track != tracks.end())
                    animController->setPose(track->second, std::shared_ptr<const float>(pose, &pose->mWeight));
            }
            return asCallback;
        }
    }

    void Animation::detachControllers()
    {
        // remove all previous external controllers from the scene graph
        for (auto it = mActiveControllers.begin(); it != mActiveControllers.end(); ++it)
        {
            osg::Node* node = it->first;
            node->removeUpdateCallback(it->second);

            // Should be no longer needed with OSG 3.4
            it->second->setNestedCallback(nullptr);
        }

        mActiveControllers.clear();
    }

    void Animation::resetActiveGroups()
    {
        detachControllers();
        mAccumCtrl = nullptr;

        for (size_t blendMask = 0; blendMask < sNumBlendMasks; blendMask++)
        {
            AnimStateMap::const_iterator active = mStates.end();

            AnimStateMap::const_iterator state = mStates.begin();
            for (; state != mStates.end(); ++state)
            {
                if (!state->second.blendMaskContains(blendMask))
                    continue;

                if (active == mStates.end()
                    || active->second.mPriority[(BoneGroup)blendMask] < state->second.mPriority[(BoneGroup)blendMask])
                    active = state;
            }

            mAnimationTimePtr[blendMask]->setTimePtr(
                active == mStates.end() ? std::shared_ptr<float>() : active->second.mTime);

            // add external controllers for the AnimSource active in this blend mask
            if (active != mStates.end())
            {
                std::shared_ptr<AnimSource> animsrc = active->second.mSource;
                const AnimBlendStateData stateData
                    = { .mGroupname = active->second.mGroupname, .mStartKey = active->second.mStartKey };

                ControllerMap& controllers = getControllers(*animsrc, blendMask);
                for (ControllerMap::iterator it = controllers.begin(); it != controllers.end(); ++it)
                {
                    osg::ref_ptr<osg::Node> node = getNodeMap().at(
                        it->first); // this should not throw, we already checked for the node existing in getControllers

                    const bool useSmoothAnims = Settings::game().mSmoothAnimTransitions;

                    osg::Callback* callback = it->second->getAsCallback();
                    if (useSmoothAnims)
                    {
                        if (dynamic_cast<NifOsg::MatrixTransform*>(node.get()))
                        {
                            callback = handleBlendTransform<NifAnimBlendController>(node, it->second,
                                mAnimBlendControllers, stateData, animsrc->mAnimBlendRules, active->second, blendMask,
                                it->first);
                        }
                        else if (dynamic_cast<osgAnimation::Bone*>(node.get()))
                        {
                            callback = handleBlendTransform<BoneAnimBlendController>(node, it->second,
                                mBoneAnimBlendControllers, stateData, animsrc->mAnimBlendRules, active->second,
                                blendMask, it->first);
                        }
                    }

                    node->addUpdateCallback(callback);
                    mActiveControllers.emplace_back(node, callback);

                    if (blendMask == 0 && node == mAccumRoot)
                    {
                        mAccumCtrl = it->second;

                        // make sure reset is last in the chain of callbacks
                        if (!mResetAccumRootCallback)
                        {
                            mResetAccumRootCallback = new ResetAccumRootCallback;
                            mResetAccumRootCallback->setAccumulate(mAccumulate);
                        }
                        mAccumRoot->addUpdateCallback(mResetAccumRootCallback);
                        mActiveControllers.emplace_back(mAccumRoot, mResetAccumRootCallback);
                    }
                }
            }
        }

        addControllers();
    }

    void Animation::adjustSpeedMult(const std::string& groupname, float speedmult)
    {
        AnimStateMap::iterator state(mStates.find(groupname));
        if (state != mStates.end())
            state->second.mSpeedMult = speedmult;
    }

    float Animation::getMovementPoseWeight(std::string_view group, std::string_view pose) const
    {
        const auto it = mStates.find(group);
        if (it == mStates.end() || !it->second.mPose || it->second.mPose->mName != pose)
            return 0.f;
        return it->second.mPose->mWeight;
    }

    bool Animation::setMovementPose(std::string_view group, std::string_view pose, float weight)
    {
        const auto it = mStates.find(group);
        if (it == mStates.end() || !Settings::game().mSmoothAnimTransitions)
            return false;

        AnimState& state = it->second;
        if (state.mPose && state.mPose->mName != pose)
            return false;
        if (weight <= 0.f)
        {
            if (state.mPose)
            {
                state.mPose.reset();
                resetActiveGroups();
            }
            return true;
        }

        if (!state.mPlaying || state.mPriority[BoneGroup_LowerBody] != MWMechanics::Priority_Movement
            || getActiveGroup(BoneGroup_LowerBody) != group || state.mStartKey != "start" || state.mStopKey != "stop")
            return false;

        weight = std::min(weight, 1.f);
        if (state.mPose)
        {
            state.mPose->mWeight = weight;
            return true;
        }

        AnimState sample;
        for (auto src = mAnimSources.rbegin(); src != mAnimSources.rend(); ++src)
        {
            if (!reset(sample, (*src)->getTextKeys(), pose, "start", "stop", 0.f, false))
                continue;
            if (sample.mStartTime != state.mStartTime || sample.mStopTime != state.mStopTime)
                return false;
            state.mPose = std::make_shared<MovementPose>(std::string(pose), *src, weight);
            resetActiveGroups();
            return true;
        }
        return false;
    }

    bool Animation::isPlaying(std::string_view groupname) const
    {
        AnimStateMap::const_iterator state(mStates.find(groupname));
        if (state != mStates.end())
            return state->second.mPlaying;
        return false;
    }

    bool Animation::getInfo(std::string_view groupname, float* complete, float* speedmult, uint32_t* loopcount) const
    {
        AnimStateMap::const_iterator iter = mStates.find(groupname);
        if (iter == mStates.end())
        {
            if (complete)
                *complete = 0.0f;
            if (speedmult)
                *speedmult = 0.0f;
            if (loopcount)
                *loopcount = 0;
            return false;
        }

        if (complete)
        {
            *complete = iter->second.getCompletion();
        }
        if (speedmult)
            *speedmult = iter->second.mSpeedMult;

        if (loopcount)
            *loopcount = iter->second.mLoopCount;
        return true;
    }

    std::string_view Animation::getActiveGroup(BoneGroup boneGroup) const
    {
        if (auto timePtr = mAnimationTimePtr[boneGroup]->getTimePtr())
            for (auto& state : mStates)
                if (state.second.mTime == timePtr)
                    return state.first;
        return "";
    }

    float Animation::getCurrentTime(std::string_view groupname) const
    {
        AnimStateMap::const_iterator iter = mStates.find(groupname);
        if (iter == mStates.end())
            return -1.f;

        return iter->second.getTime();
    }

    void Animation::disable(std::string_view groupname)
    {
        AnimStateMap::iterator iter = mStates.find(groupname);
        if (iter != mStates.end())
        {
            animationEnded(iter->second);
            mStates.erase(iter);
        }
        resetActiveGroups();
    }

    float Animation::getVelocity(std::string_view groupname) const
    {
        if (!mAccumRoot)
            return 0.0f;

        std::map<std::string, float>::const_iterator found = mAnimVelocities.find(groupname);
        if (found != mAnimVelocities.end())
            return found->second;

        // Look in reverse; last-inserted source has priority.
        AnimSourceList::const_reverse_iterator animsrc(mAnimSources.rbegin());
        for (; animsrc != mAnimSources.rend(); ++animsrc)
        {
            const SceneUtil::TextKeyMap& keys = (*animsrc)->getTextKeys();
            if (keys.hasGroupStart(groupname))
                break;
        }
        if (animsrc == mAnimSources.rend())
            return 0.0f;

        float velocity = 0.0f;
        const SceneUtil::TextKeyMap& keys = (*animsrc)->getTextKeys();

        Resource::KeyframeManager& keyframeManager = *mResourceSystem->getKeyframeManager();
        if (const SceneUtil::KeyframeController* controller
            = (*animsrc)->findController(mAccumRoot->getName(), keyframeManager))
            velocity = calcAnimVelocity(keys, controller, mAccumulate, groupname);

        // If there's no velocity, keep looking
        if (!(velocity > 1.0f))
        {
            AnimSourceList::const_reverse_iterator animiter = mAnimSources.rbegin();
            while (*animiter != *animsrc)
                ++animiter;

            while (!(velocity > 1.0f) && ++animiter != mAnimSources.rend())
            {
                const SceneUtil::TextKeyMap& keys2 = (*animiter)->getTextKeys();
                if (!keys2.hasGroupStart(groupname))
                    continue;

                if (const SceneUtil::KeyframeController* controller
                    = (*animiter)->findController(mAccumRoot->getName(), keyframeManager))
                    velocity = calcAnimVelocity(keys2, controller, mAccumulate, groupname);
            }
        }

        mAnimVelocities.emplace(groupname, velocity);

        return velocity;
    }

    void Animation::updatePosition(float oldtime, float newtime, osg::Vec3f& position)
    {
        // Get the difference from the last update, and move the position
        osg::Vec3f off = osg::componentMultiply(mAccumCtrl->getTranslation(newtime), mAccumulate);
        position += off - osg::componentMultiply(mAccumCtrl->getTranslation(oldtime), mAccumulate);
    }

    void Animation::enableShadowFloor()
    {
        if (mShadowFloorUpdater)
            return;
        mShadowFloorUpdater = new ShadowFloorUpdater;
        if (mObjectRoot)
            mObjectRoot->addCullCallback(mShadowFloorUpdater);
    }

    void Animation::updateWetness(float duration)
    {
        // Rain wets an actor out in it and it dries under cover or indoors: the sky over its head every half second (a
        // ray up against the rain's slant, so the lee of an awning shelters it), the rain falling now; wet in about a minute, dry over two game hours (four minutes at the usual time
        // scale). Its object shaders look darker and glossier by it (actorWetness).
        if (!mObjectRoot || !mPtr.getClass().isActor())
            return;
        const MWBase::World& world = *MWBase::Environment::get().getWorld();
        const float rainfall = world.getRainfall();
        mWetnessCheck -= duration;
        if (mWetnessCheck <= 0.f)
        {
            mWetnessCheck = 0.5f;
            mUnderSky = false;
            if (rainfall > 0.f)
            {
                const osg::Vec3f head = mPtr.getRefData().getPosition().asVec3() + osg::Vec3f(0.f, 0.f, 120.f);
                constexpr int mask = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap;
                mUnderSky = !world.getRayCasting()->castRay(head, head - world.getRainDirection() * 1500.f, mask).mHit;
            }
        }
        const float target = mUnderSky ? rainfall : 0.f;
        const float tau = target > mWetness ? 20.f : 240.f;
        mWetness = target + (mWetness - target) * std::exp(-duration / tau);
        if (!mWetnessUniform)
        {
            if (mWetness < 0.005f)
                return;
            mWetnessUniform = new osg::Uniform("actorWetness", 0.f);
            mWetnessUniform->setDataVariance(osg::Object::DYNAMIC);
        }
        osg::StateSet* stateset = mObjectRoot->getOrCreateStateSet();
        if (stateset->getUniform("actorWetness") != mWetnessUniform.get())
            stateset->addUniform(mWetnessUniform);
        float applied = 0.f;
        mWetnessUniform->get(applied);
        if (std::abs(applied - mWetness) > 0.005f || (mWetness < 0.005f && applied != 0.f))
            mWetnessUniform->set(mWetness < 0.005f ? 0.f : mWetness);
    }

    void Animation::addWound(const osg::Vec3f& position, const osg::Vec3f& color, float radius)
    {
        if (!mObjectRoot)
            return;
        // the nearest bone (the root and the accumulation node aside) carries it
        osg::Node* nearest = nullptr;
        osg::Matrix nearestToWorld;
        float best = std::numeric_limits<float>::max();
        for (const auto& [name, node] : getNodeMap())
        {
            if (name == "bip01" || name == "bip01 nonaccum" || node->getNumParents() == 0)
                continue;
            const osg::NodePathList paths = node->getParentalNodePaths();
            if (paths.empty())
                continue;
            const osg::Matrix toWorld = osg::computeLocalToWorld(paths[0]);
            const float distance = (toWorld.getTrans() - position).length2();
            if (distance < best)
            {
                best = distance;
                nearest = node.get();
                nearestToWorld = toWorld;
            }
        }
        if (nearest == nullptr)
            return;
        Wound wound;
        wound.mBone = nearest;
        wound.mOffset = position * osg::Matrix::inverse(nearestToWorld);
        wound.mColor = color;
        wound.mRadius = radius;
        if (mWounds.size() >= sMaxWounds)
            mWounds.erase(std::max_element(mWounds.begin(), mWounds.end(),
                [](const Wound& a, const Wound& b) { return a.mAge < b.mAge; }));
        mWounds.push_back(wound);
    }

    namespace
    {
        // The colour of dust off a ground texture: its average (cached per texture), lighter and greyer as dry dust is
        // (a texture's average is darkened by its own shading: dust is lifted most of the way to half brightness).
        std::optional<osg::Vec3f> groundDustColor(std::string_view texture, Resource::ResourceSystem& resources)
        {
            static std::map<std::string, std::optional<osg::Vec3f>, std::less<>> cache;
            const auto found = cache.find(texture);
            if (found != cache.end())
                return found->second;
            std::optional<osg::Vec3f> result;
            const VFS::Manager& vfs = *resources.getVFS();
            std::string name(texture);
            if (name.find('.') == std::string::npos)
                name += ".dds";
            const VFS::Path::Normalized path
                = Misc::ResourceHelpers::correctTexturePath(VFS::Path::Normalized(name), vfs);
            if (vfs.exists(path))
            {
                osg::ref_ptr<osg::Image> image = resources.getImageManager()->getImage(path);
                if (image && image->s() > 4 && image->t() > 4)
                {
                    osg::Vec3f sum;
                    constexpr int n = 12;
                    for (int i = 0; i < n; ++i)
                        for (int j = 0; j < n; ++j)
                        {
                            const osg::Vec4 c = image->getColor(osg::Vec2((i + 0.5f) / n, (j + 0.5f) / n));
                            sum += osg::Vec3f(c.r(), c.g(), c.b());
                        }
                    osg::Vec3f average = sum / (n * n);
                    const float grey = std::max(average * osg::Vec3f(0.299f, 0.587f, 0.114f), 0.02f);
                    average = average * 0.65f + osg::Vec3f(grey, grey, grey) * 0.35f;
                    average *= std::max(grey, grey + (0.5f - grey) * 0.75f) / grey;
                    result = osg::Vec3f(std::min(average.x(), 1.f), std::min(average.y(), 1.f), std::min(average.z(), 1.f));
                }
            }
            cache.emplace(std::string(texture), result);
            return result;
        }
    }

    void Animation::setGround(std::optional<float> dirt, float mud, std::string_view texture)
    {
        mGroundDirt = dirt.value_or(-1.f);
        mGroundMud = mud;
        mGroundAge = 0.f;
        mGroundColored = false;
        if (!texture.empty())
            if (const std::optional<osg::Vec3f> color = groundDustColor(texture, *mResourceSystem))
            {
                mGroundColor = *color;
                mGroundColored = true;
            }
        static const bool log = std::getenv("OPENMW_GRIME_LOG") != nullptr;
        if (log)
            Log(Debug::Info) << "Grime ground " << mPtr.getCellRef().getRefId() << " " << texture << " dirt "
                             << mGroundDirt << " mud " << mud << " colour "
                             << (mGroundColored ? mGroundColor.x() : -1.f) << "," << mGroundColor.y() << ","
                             << mGroundColor.z();
    }

    void Animation::updateGrime(float duration)
    {
        // Feet get dusty walking out of doors (full after about five minutes on foot), muddy where the ground is wet;
        // wading or swimming washes them, and they clean slowly otherwise (half in about twenty minutes). Where Lua
        // says what the ground is (openmw-footsteps, each step), the dirt is that ground's: its colour and its own rate
        // (soft ground, indoors too: a cave floor), and hard floors rub it off. Blood stays wet for minutes and fades
        // over about forty, faster in water or rain. OPENMW_GRIME_QA=dirt,mud[,r,g,b] sets every actor's dirt for
        // photographs.
        if (!mObjectRoot || !mPtr.getClass().isActor())
            return;
        const MWBase::World& world = *MWBase::Environment::get().getWorld();
        const osg::Vec3f origin = mPtr.getRefData().getPosition().asVec3();
        if (mDirtHeight < 0.f)
            mDirtHeight = std::max(10.f, world.getHalfExtents(mPtr).z() * 2.f * 0.34f);
        const bool inWater = world.isSwimming(mPtr) || world.isWading(mPtr);
        const bool outdoors = mPtr.isInCell() && (mPtr.getCell()->isExterior() || mPtr.getCell()->isQuasiExterior());
        mGroundAge += duration;
        const bool groundKnown = mGroundAge < 3.f && mGroundDirt >= 0.f;
        if (mDirtPositionKnown && (outdoors || groundKnown) && !inWater && world.isOnGround(mPtr))
        {
            osg::Vec3f step = origin - mDirtPosition;
            step.z() = 0.f;
            const float walked = std::min(step.length(), 50.f);
            const float gain = walked / 60000.f * (groundKnown ? mGroundDirt : 1.f);
            if (gain > 0.f)
            {
                // the colour, by how much each ground has given
                const osg::Vec3f color = groundKnown && mGroundColored ? mGroundColor : osg::Vec3f(0.56f, 0.49f, 0.39f);
                mDirtColor += (color - mDirtColor) * (gain / std::max(mDirt + gain, 1e-4f));
                mDirt = std::min(1.f, mDirt + gain);
            }
            else if (groundKnown)
                mDirt *= std::exp(-walked / 30000.f); // stone, wood, carpet
            const float wet = std::max(outdoors ? world.getWetness() : 0.f, groundKnown ? mGroundMud : 0.f);
            mMud += (wet - mMud) * (1.f - std::exp(-duration / (wet > mMud ? 20.f : 60.f)));
        }
        mDirtPosition = origin;
        mDirtPositionKnown = true;
        mDirt *= std::exp(-duration / (inWater ? 3.f : 1800.f));
        static const char* qa = std::getenv("OPENMW_GRIME_QA");
        if (qa != nullptr)
        {
            // the dirt alone: in the ground's colour and mud at once
            float dirt = 0.f, mud = 0.f, r = 0.f, g = 0.f, b = 0.f;
            const int read = std::sscanf(qa, "%f,%f,%f,%f,%f", &dirt, &mud, &r, &g, &b);
            if (read >= 1)
                mDirt = dirt;
            if (read >= 2)
                mMud = mud;
            else if (groundKnown)
            {
                if (mGroundColored)
                    mDirtColor = mGroundColor;
                mMud = std::max(outdoors ? world.getWetness() : 0.f, mGroundMud);
            }
            if (read == 5)
                mDirtColor = osg::Vec3f(r, g, b);
        }

        const float rain = world.getRainfall();
        for (Wound& wound : mWounds)
            wound.mAge += duration * (inWater ? 60.f : 1.f + 3.f * rain);
        mWounds.erase(std::remove_if(mWounds.begin(), mWounds.end(),
                          [](const Wound& w) { return w.mAge > 2400.f || w.mBone == nullptr; }),
            mWounds.end());

        if (!mGrimeUniform)
        {
            if (mDirt < 0.005f && mWounds.empty())
                return;
            mGrimeUniform = new osg::Uniform("actorGrime", osg::Vec4f());
            mGrimeColorUniform = new osg::Uniform("actorGrimeColor", osg::Vec4f());
            mFeetUniform = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorFeet", 2);
            mWoundUniform = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorWounds", sMaxWounds);
            mWoundColorUniform = new osg::Uniform(osg::Uniform::FLOAT_VEC4, "actorWoundColors", sMaxWounds);
            for (osg::Uniform* uniform : { mGrimeUniform.get(), mGrimeColorUniform.get(), mFeetUniform.get(),
                     mWoundUniform.get(), mWoundColorUniform.get() })
                uniform->setDataVariance(osg::Object::DYNAMIC);
        }
        osg::StateSet* stateset = mObjectRoot->getOrCreateStateSet();
        if (stateset->getUniform("actorGrime") != mGrimeUniform.get())
        {
            stateset->addUniform(mGrimeUniform);
            stateset->addUniform(mGrimeColorUniform);
            stateset->addUniform(mFeetUniform);
            stateset->addUniform(mWoundUniform);
            stateset->addUniform(mWoundColorUniform);
        }
        mGrimeColorUniform->set(osg::Vec4f(mDirtColor, 0.f));
        // the ankles of a dirty biped (a lifted foot keeps its dirt; on a slope each leg has its own ground), and its
        // dirt's height from its shin (knee to ankle, the same in any pose): full dirt is solid up the lower third of
        // the shin and ragged to just below the knee
        // Bones by their matrices up to the model root (no node paths per bone) and the root's world matrix once; the
        // shin is measured once per skeleton. Past 4000 units of the player the feet are not sent (the shader falls
        // back to the height over where the actor stands).
        const NodeMap& nodes = getNodeMap();
        const auto boneNode = [&nodes](const char* name) -> const osg::Node* {
            const auto found = nodes.find(name);
            return found == nodes.end() ? nullptr : found->second.get();
        };
        const osg::Node* feetBones[2] = { boneNode("bip01 l foot"), boneNode("bip01 r foot") };
        const osg::Vec3f playerAt
            = MWBase::Environment::get().getWorld()->getPlayerPtr().getRefData().getPosition().asVec3();
        const bool sendFeet = mDirt >= 0.005f && feetBones[0] != nullptr && feetBones[1] != nullptr
            && (origin - playerAt).length2() < 4000.f * 4000.f;
        osg::Matrix rootToWorld;
        bool rootKnown = false;
        if (sendFeet)
        {
            const osg::NodePathList paths = mObjectRoot->getParentalNodePaths();
            if (!paths.empty())
            {
                rootToWorld = osg::computeLocalToWorld(paths[0]);
                rootKnown = true;
            }
        }
        for (unsigned int i = 0; i < 2; ++i)
        {
            osg::Vec4f foot;
            if (rootKnown)
                foot = osg::Vec4f(
                    (FootIkController::modelMatrix(feetBones[i], mObjectRoot.get()) * rootToWorld).getTrans(), 1.f);
            mFeetUniform->setElement(i, foot);
        }
        if (rootKnown)
            if (const osg::Node* calf = boneNode("bip01 l calf"); calf != nullptr && calf != mDirtShinBone.get())
            {
                mDirtShinBone = calf;
                // in the world (the actor's scale is above the model root)
                const osg::Vec3f knee = (FootIkController::modelMatrix(calf, mObjectRoot.get()) * rootToWorld).getTrans();
                const osg::Vec3f ankle
                    = (FootIkController::modelMatrix(feetBones[0], mObjectRoot.get()) * rootToWorld).getTrans();
                const float height = (knee - ankle).length() * 1.15f;
                static const bool log = std::getenv("OPENMW_GRIME_LOG") != nullptr;
                if (log)
                    Log(Debug::Info) << "Grime height " << mPtr.getCellRef().getRefId() << " shin " << height
                                     << " (box " << mDirtHeight << ")";
                mDirtHeight = height;
            }
        mGrimeUniform->set(osg::Vec4f(mDirt < 0.005f ? 0.f : mDirt, mMud, origin.z() - 4.f, mDirtHeight));
        for (std::size_t i = 0; i < sMaxWounds; ++i)
        {
            osg::Vec4f where, color;
            if (i < mWounds.size())
            {
                osg::ref_ptr<osg::Node> bone;
                const osg::NodePathList paths
                    = mWounds[i].mBone.lock(bone) ? bone->getParentalNodePaths() : osg::NodePathList();
                if (!paths.empty())
                {
                    where = osg::Vec4f(mWounds[i].mOffset * osg::computeLocalToWorld(paths[0]), mWounds[i].mRadius);
                    color = osg::Vec4f(mWounds[i].mColor, mWounds[i].mAge / 60.f);
                }
            }
            mWoundUniform->setElement(i, where);
            mWoundColorUniform->setElement(i, color);
        }
    }

    osg::Vec3f Animation::runAnimation(float duration)
    {
        updateWetness(duration);
        updateGrime(duration);
        if (mShadowFloorUpdater && SceneUtil::ShadowManager::instance().isOcclusionActive())
        {
            const MWBase::World& world = *MWBase::Environment::get().getWorld();
            mShadowFloorUpdater->update(mPtr.getRefData().getPosition().pos[2], world.isOnGround(mPtr),
                world.isFlying(mPtr) || world.isSwimming(mPtr));
        }

        osg::Vec3f movement(0.f, 0.f, 0.f);
        AnimStateMap::iterator stateiter = mStates.begin();
        while (stateiter != mStates.end())
        {
            AnimState& state = stateiter->second;
            if (mPlayScriptedOnly && !state.mPriority.contains(MWMechanics::Priority_Scripted))
            {
                ++stateiter;
                continue;
            }

            const SceneUtil::TextKeyMap& textkeys = state.mSource->getTextKeys();
            auto textkey = textkeys.upperBound(state.getTime());

            float timepassed = duration * state.mSpeedMult;
            while (state.mPlaying)
            {
                if (!state.shouldLoop())
                {
                    float targetTime = state.getTime() + timepassed;
                    if (textkey == textkeys.end() || textkey->first > targetTime)
                    {
                        if (mAccumCtrl && state.mTime == mAnimationTimePtr[0]->getTimePtr())
                            updatePosition(state.getTime(), targetTime, movement);
                        state.setTime(std::min(targetTime, state.mStopTime));
                    }
                    else
                    {
                        if (mAccumCtrl && state.mTime == mAnimationTimePtr[0]->getTimePtr())
                            updatePosition(state.getTime(), textkey->first, movement);
                        state.setTime(textkey->first);
                    }

                    state.mPlaying = (state.getTime() < state.mStopTime);
                    timepassed = targetTime - state.getTime();

                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, stateiter->first, textkey, textkeys);
                        ++textkey;
                    }
                }
                if (state.shouldLoop())
                {
                    state.mLoopCount--;
                    state.setTime(state.mLoopStartTime);
                    state.mPlaying = true;

                    textkey = textkeys.lowerBound(state.getTime());
                    while (textkey != textkeys.end() && textkey->first <= state.getTime())
                    {
                        handleTextKey(state, stateiter->first, textkey, textkeys);
                        ++textkey;
                    }

                    if (state.getTime() >= state.mLoopStopTime)
                        break;
                }

                if (timepassed <= 0.0f)
                    break;
            }

            if (!state.mPlaying && state.mAutoDisable)
            {
                animationEnded(stateiter->second);
                stateiter = mStates.erase(stateiter);

                resetActiveGroups();
            }
            else
                ++stateiter;
        }

        updateEffects();

        const float epsilon = 0.001f;
        float yawOffset = 0;
        if (mRootController)
        {
            bool enable = std::abs(mLegsYawRadians) > epsilon || std::abs(mBodyPitchRadians) > epsilon;
            mRootController->setEnabled(enable);
            if (enable)
            {
                osg::Quat legYaw = osg::Quat(mLegsYawRadians, osg::Vec3f(0, 0, 1));
                mRootController->setRotate(legYaw * osg::Quat(mBodyPitchRadians, osg::Vec3f(1, 0, 0)));
                yawOffset = mLegsYawRadians;
                // When yawing the root, also update the accumulated movement.
                movement = legYaw * movement;
            }
        }
        if (mSpineController)
        {
            float yaw = mUpperBodyYawRadians - yawOffset;
            bool enable = std::abs(yaw) > epsilon;
            mSpineController->setEnabled(enable);
            if (enable)
            {
                mSpineController->setRotate(osg::Quat(yaw, osg::Vec3f(0, 0, 1)));
                yawOffset = mUpperBodyYawRadians;
            }
        }
        if (mHeadController)
        {
            float yaw = mHeadYawRadians - yawOffset;
            bool enable = (std::abs(mHeadPitchRadians) > epsilon || std::abs(yaw) > epsilon);
            mHeadController->setEnabled(enable);
            if (enable)
                mHeadController->setRotate(
                    osg::Quat(mHeadPitchRadians, osg::Vec3f(1, 0, 0)) * osg::Quat(yaw, osg::Vec3f(0, 0, 1)));
        }

        return movement;
    }

    void Animation::mirrorStates(const Animation& source)
    {
        if (!mObjectRoot || mAnimSources.empty())
            return;
        bool changed = false;
        for (auto it = mStates.begin(); it != mStates.end();)
        {
            const auto found = source.mStates.find(it->first);
            if (found == source.mStates.end() || found->second.mStartKey != it->second.mStartKey
                || found->second.mStopKey != it->second.mStopKey)
            {
                animationEnded(it->second);
                it = mStates.erase(it);
                changed = true;
            }
            else
                ++it;
        }
        for (const auto& [group, from] : source.mStates)
        {
            auto it = mStates.find(group);
            if (it == mStates.end())
            {
                AnimState state;
                bool found = false;
                for (auto src = mAnimSources.rbegin(); src != mAnimSources.rend() && !found; ++src)
                {
                    if (reset(state, (*src)->getTextKeys(), group, from.mStartKey, from.mStopKey, 0.f, false))
                    {
                        state.mSource = *src;
                        found = true;
                    }
                }
                if (!found)
                    continue;
                state.mGroupname = group;
                state.mStartKey = from.mStartKey;
                state.mStopKey = from.mStopKey;
                it = mStates.emplace(group, std::move(state)).first;
                changed = true;
            }
            AnimState& state = it->second;
            if (!(state.mPriority == from.mPriority) || state.mBlendMask != from.mBlendMask)
                changed = true;
            state.mPriority = from.mPriority;
            state.mBlendMask = from.mBlendMask;
            state.mSpeedMult = from.mSpeedMult;
            state.mLoopCount = from.mLoopCount;
            state.mLoopingEnabled = from.mLoopingEnabled;
            state.mPlaying = from.mPlaying;
            // the source's groups end it, not this
            state.mAutoDisable = false;
            const float span = from.mStopTime - from.mStartTime;
            const float completion
                = span > 0.f ? std::clamp((from.getTime() - from.mStartTime) / span, 0.f, 1.f) : 0.f;
            state.setTime(state.mStartTime + completion * (state.mStopTime - state.mStartTime));
        }
        if (mAccumulate != source.mAccumulate)
            setAccumulation(source.mAccumulate);
        mHeadYawRadians = source.mHeadYawRadians;
        mHeadPitchRadians = source.mHeadPitchRadians;
        mUpperBodyYawRadians = source.mUpperBodyYawRadians;
        mLegsYawRadians = source.mLegsYawRadians;
        mBodyPitchRadians = source.mBodyPitchRadians;
        if (changed)
            resetActiveGroups();
    }

    void Animation::setLoopingEnabled(std::string_view groupname, bool enabled)
    {
        AnimStateMap::iterator state(mStates.find(groupname));
        if (state != mStates.end())
            state->second.mLoopingEnabled = enabled;
    }

    void loadBonesFromFile(
        osg::ref_ptr<osg::Node>& baseNode, VFS::Path::NormalizedView model, Resource::ResourceSystem* resourceSystem)
    {
        const osg::Node* node = resourceSystem->getSceneManager()->getTemplate(model).get();
        osg::ref_ptr<osg::Node> sheathSkeleton(
            const_cast<osg::Node*>(node)); // const-trickery required because there is no const version of NodeVisitor

        GetExtendedBonesVisitor getBonesVisitor;
        sheathSkeleton->accept(getBonesVisitor);
        for (auto& nodePair : getBonesVisitor.mFoundBones)
        {
            SceneUtil::FindByNameVisitor findVisitor(nodePair.second->getName());
            baseNode->accept(findVisitor);

            osg::Group* sheathParent = findVisitor.mFoundNode;
            if (sheathParent)
            {
                osg::Node* copy = static_cast<osg::Node*>(nodePair.first->clone(osg::CopyOp::DEEP_COPY_NODES));
                sheathParent->addChild(copy);
            }
        }
    }

    void injectCustomBones(
        osg::ref_ptr<osg::Node>& node, const std::string& model, Resource::ResourceSystem* resourceSystem)
    {
        if (model.empty())
            return;

        std::string animationPath = model;
        if (animationPath.find("meshes") == 0)
        {
            animationPath.replace(0, 6, "animations");
        }
        animationPath.replace(animationPath.size() - 4, 4, "/");

        for (const VFS::Path::Normalized& name : resourceSystem->getVFS()->getRecursiveDirectoryIterator(animationPath))
        {
            if (Misc::getFileExtension(name) == "nif")
                loadBonesFromFile(node, name, resourceSystem);
        }
    }

    osg::ref_ptr<osg::Node> getModelInstance(Resource::ResourceSystem* resourceSystem, const std::string& model,
        bool baseonly, bool inject, const std::string& defaultSkeleton)
    {
        Resource::SceneManager* sceneMgr = resourceSystem->getSceneManager();
        if (baseonly)
        {
            typedef std::map<std::string, osg::ref_ptr<osg::Node>> Cache;
            static Cache cache;
            Cache::iterator found = cache.find(model);
            if (found == cache.end())
            {
                osg::ref_ptr<osg::Node> created = sceneMgr->getInstance(VFS::Path::toNormalized(model));

                if (inject)
                {
                    injectCustomBones(created, defaultSkeleton, resourceSystem);
                    injectCustomBones(created, model, resourceSystem);
                }

                SceneUtil::CleanObjectRootVisitor removeDrawableVisitor;
                created->accept(removeDrawableVisitor);
                removeDrawableVisitor.remove();

                cache.insert(std::make_pair(model, created));

                return sceneMgr->getInstance(created);
            }
            else
                return sceneMgr->getInstance(found->second);
        }
        else
        {
            osg::ref_ptr<osg::Node> created = sceneMgr->getInstance(VFS::Path::toNormalized(model));

            if (inject)
            {
                injectCustomBones(created, defaultSkeleton, resourceSystem);
                injectCustomBones(created, model, resourceSystem);
            }

            return created;
        }
    }

    void Animation::setObjectRoot(const std::string& model, bool forceskeleton, bool baseonly, bool isCreature)
    {
        // A retained bone can still run callbacks that borrow the old model root.
        detachControllers();
        osg::ref_ptr<osg::StateSet> previousStateset;
        if (mObjectRoot)
        {
            if (mLightListCallback)
                mObjectRoot->removeCullCallback(mLightListCallback);
            if (mTransparencyUpdater)
                mObjectRoot->removeCullCallback(mTransparencyUpdater);
            if (mShadowFloorUpdater)
                mObjectRoot->removeCullCallback(mShadowFloorUpdater);
            previousStateset = mObjectRoot->getStateSet();
            mObjectRoot->getParent(0)->removeChild(mObjectRoot);
        }
        mObjectRoot = nullptr;
        mSkeleton = nullptr;

        mNodeMap.clear();
        mNodeMapCreated = false;
        mAnimBlendControllers.clear();
        mBoneAnimBlendControllers.clear();
        mAccumRoot = nullptr;
        mAccumCtrl = nullptr;
        // Still holds the callbacks nested after it on the old accumulation root, which it would bring to the new one
        mResetAccumRootCallback = nullptr;

        std::string defaultSkeleton;
        bool inject = false;

        if (Settings::game().mUseAdditionalAnimSources && mPtr.getClass().isActor())
        {
            if (isCreature)
            {
                MWWorld::LiveCellRef<ESM::Creature>* ref = mPtr.get<ESM::Creature>();
                if (ref->mBase->mFlags & ESM::Creature::Bipedal)
                {
                    defaultSkeleton = Settings::models().mXbaseanim.get().value();
                    inject = true;
                }
            }
            else
            {
                inject = true;
                MWWorld::LiveCellRef<ESM::NPC>* ref = mPtr.get<ESM::NPC>();
                if (!ref->mBase->mModel.empty())
                {
                    // If NPC has a custom animation model attached, we should inject bones from default skeleton for
                    // given race and gender as well Since it is a quite rare case, there should not be a noticable
                    // performance loss Note: consider that player and werewolves have no custom animation files
                    // attached for now
                    const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();
                    const ESM::Race* race = store.get<ESM::Race>().find(ref->mBase->mRace);

                    const bool firstPerson = false;
                    const bool isBeast = (race->mData.mFlags & ESM::Race::Beast) != 0;
                    const bool isFemale = !ref->mBase->isMale();
                    const bool werewolf = false;

                    defaultSkeleton = Misc::ResourceHelpers::correctActorModelPath(
                        VFS::Path::toNormalized(getActorSkeleton(firstPerson, isFemale, isBeast, werewolf)),
                        mResourceSystem->getVFS());
                }
            }
        }

        if (!forceskeleton)
        {
            osg::ref_ptr<osg::Node> created
                = getModelInstance(mResourceSystem, model, baseonly, inject, defaultSkeleton);
            mInsert->addChild(created);
            mObjectRoot = created->asGroup();
            if (!mObjectRoot)
            {
                mInsert->removeChild(created);
                mObjectRoot = new osg::Group;
                mObjectRoot->addChild(created);
                mInsert->addChild(mObjectRoot);
            }
            osg::ref_ptr<SceneUtil::Skeleton> skel = dynamic_cast<SceneUtil::Skeleton*>(mObjectRoot.get());
            if (skel)
                mSkeleton = skel.get();
        }
        else
        {
            osg::ref_ptr<osg::Node> created
                = getModelInstance(mResourceSystem, model, baseonly, inject, defaultSkeleton);
            osg::ref_ptr<SceneUtil::Skeleton> skel = dynamic_cast<SceneUtil::Skeleton*>(created.get());
            if (!skel)
            {
                skel = new SceneUtil::Skeleton;
                skel->addChild(created);
            }
            mSkeleton = skel.get();
            mObjectRoot = skel;
            mInsert->addChild(mObjectRoot);
        }

        // osgAnimation formats with skeletons should have their nodemap be bone instances
        // FIXME: better way to detect osgAnimation here instead of relying on extension?
        mRequiresBoneMap = mSkeleton != nullptr && !Misc::StringUtils::ciEndsWith(model, ".nif");

        if (previousStateset)
            mObjectRoot->setStateSet(previousStateset);

        if (isCreature)
        {
            SceneUtil::RemoveTriBipVisitor removeTriBipVisitor;
            mObjectRoot->accept(removeTriBipVisitor);
            removeTriBipVisitor.remove();
        }

        if (!mLightListCallback)
            mLightListCallback = new SceneUtil::LightListCallback;
        mObjectRoot->addCullCallback(mLightListCallback);
        if (mTransparencyUpdater)
            mObjectRoot->addCullCallback(mTransparencyUpdater);
        if (mShadowFloorUpdater)
            mObjectRoot->addCullCallback(mShadowFloorUpdater);
    }

    osg::Group* Animation::getObjectRoot()
    {
        return mObjectRoot.get();
    }

    osg::Group* Animation::getOrCreateObjectRoot()
    {
        if (mObjectRoot)
            return mObjectRoot.get();

        mObjectRoot = new osg::Group;
        mInsert->addChild(mObjectRoot);
        return mObjectRoot.get();
    }

    void Animation::addSpellCastGlow(const osg::Vec4f& color, float glowDuration)
    {
        if (!mGlowUpdater || (mGlowUpdater->isDone() || (mGlowUpdater->isPermanentGlowUpdater() == true)))
        {
            if (mGlowUpdater && mGlowUpdater->isDone())
                mObjectRoot->removeUpdateCallback(mGlowUpdater);

            if (mGlowUpdater && mGlowUpdater->isPermanentGlowUpdater())
            {
                mGlowUpdater->setColor(color);
                mGlowUpdater->setDuration(glowDuration);
            }
            else if (mObjectRoot)
                mGlowUpdater = SceneUtil::addEnchantedGlow(mObjectRoot, mResourceSystem, color, glowDuration);
        }
    }

    void Animation::addExtraLight(osg::ref_ptr<osg::Group> parent, const SceneUtil::LightCommon& esmLight)
    {
        bool exterior = mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior();

        mExtraLightSource = SceneUtil::addLight(parent, esmLight, Mask_Lighting, exterior);
        mExtraLightSource->setActorFade(mActorFade);
    }

    void Animation::addEffect(std::string_view model, std::string_view effectId, bool loop, std::string_view bonename,
        std::string_view texture, bool useAmbientLight, bool autoTransform, const std::optional<osg::Matrix>& transform,
        std::string_view renderTarget, std::string_view renderTargetNode)
    {
        if (!mObjectRoot.get())
            return;

        // Early out if we already have this effect
        FindVfxCallbacksVisitor visitor(effectId);
        mInsert->accept(visitor);

        for (std::vector<UpdateVfxCallback*>::iterator it = visitor.mCallbacks.begin(); it != visitor.mCallbacks.end();
             ++it)
        {
            UpdateVfxCallback* callback = *it;

            if (loop && !callback->mFinished && callback->mParams.mLoop && callback->mParams.mBoneName == bonename)
                return;
        }

        EffectParams params;
        params.mModelName = model;
        osg::ref_ptr<osg::Group> parentNode;
        if (bonename.empty())
            parentNode = mInsert;
        else
        {
            NodeMap::const_iterator found = getNodeMap().find(bonename);
            if (found == getNodeMap().end())
                throw std::runtime_error("Can't find bone " + std::string{ bonename });

            parentNode = found->second;
        }

        osg::ref_ptr<osg::MatrixTransform> trans = new osg::MatrixTransform;

        osg::Matrix finalTransform;

        if (!mPtr.getClass().isNpc() && autoTransform)
        {
            osg::Vec3f bounds(MWBase::Environment::get().getWorld()->getHalfExtents(mPtr) * 2.f);
            float scale = std::max({ bounds.x(), bounds.y(), bounds.z() / 2.f }) / 64.f;
            if (scale > 1.f)
                finalTransform = osg::Matrix::scale(scale, scale, scale);
            float offset = 0.f;
            if (bounds.z() < 128.f)
                offset = bounds.z() - 128.f;
            else if (bounds.z() < bounds.x() + bounds.y())
                offset = 128.f - bounds.z();
            if (MWBase::Environment::get().getWorld()->isFlying(mPtr))
                offset /= 20.f;

            finalTransform.setTrans(osg::Vec3f(0.f, 0.f, offset * scale));
        }

        if (transform)
        {
            finalTransform *= (*transform);
        }

        trans->setMatrix(finalTransform);

        parentNode->addChild(trans);

        osg::ref_ptr<osg::Node> node
            = mResourceSystem->getSceneManager()->getInstance(VFS::Path::toNormalized(model), trans);

        if (useAmbientLight)
        {
            // Morrowind has a white ambient light attached to the root VFX node of the scenegraph
            SceneUtil::configureSunAmbientOverride(osg::Vec4f(1, 1, 1, 1), node->getOrCreateStateSet());
            node->getOrCreateStateSet()->addUniform(new osg::Uniform("alpha", 1.f), osg::StateAttribute::ON);
        }

        mResourceSystem->getSceneManager()->setUpNormalsRTForStateSet(node->getOrCreateStateSet(), false);

        SceneUtil::FindMaxControllerLengthVisitor findMaxLengthVisitor;
        node->accept(findMaxLengthVisitor);

        node->setNodeMask(Mask_Effect);

        params.mMaxControllerLength = findMaxLengthVisitor.getMaxLength();
        params.mLoop = loop;
        params.mEffectId = effectId;
        params.mBoneName = bonename;
        params.mAnimTime = std::make_shared<EffectAnimationTime>();
        trans->addUpdateCallback(new UpdateVfxCallback(params));

        SceneUtil::AssignControllerSourcesVisitor assignVisitor(
            std::shared_ptr<SceneUtil::ControllerSource>(params.mAnimTime));
        node->accept(assignVisitor);

        // Notify that this animation has attached magic effects
        mHasMagicEffects = true;

        overrideFirstRootTexture(VFS::Path::toNormalized(texture), mResourceSystem, *node);

        if (!renderTarget.empty())
        {
            MyGUIPlatform::LayerRenderTarget* target
                = MyGUIPlatform::RenderManager::getInstance().getLayerTarget(renderTarget);
            if (!target)
                throw std::runtime_error("No UI render target " + std::string(renderTarget));
            if (renderTargetNode.empty())
            {
                overrideTexture(target->getTexture(), *node);
                target->setSurface(node);
            }
            else
            {
                SceneUtil::FindByNameVisitor findNodes{ std::string(renderTargetNode) };
                node->accept(findNodes);
                if (!findNodes.mFoundNode)
                    throw std::runtime_error(
                        "No node " + std::string(renderTargetNode) + " in " + std::string(model));
                overrideTexture(target->getTexture(), *findNodes.mFoundNode);
                target->setSurface(findNodes.mFoundNode);
            }
        }
    }

    void Animation::removeEffect(std::string_view effectId)
    {
        RemoveCallbackVisitor visitor(effectId);
        mInsert->accept(visitor);
        visitor.remove();
        mHasMagicEffects = visitor.mHasMagicEffects;
    }

    void Animation::removeEffects()
    {
        removeEffect("");
    }

    std::vector<std::string_view> Animation::getLoopingEffects() const
    {
        if (!mHasMagicEffects)
            return {};

        FindVfxCallbacksVisitor visitor;
        mInsert->accept(visitor);

        std::vector<std::string_view> out;

        for (std::vector<UpdateVfxCallback*>::iterator it = visitor.mCallbacks.begin(); it != visitor.mCallbacks.end();
             ++it)
        {
            UpdateVfxCallback* callback = *it;

            if (callback->mParams.mLoop && !callback->mFinished)
                out.push_back(callback->mParams.mEffectId);
        }
        return out;
    }

    void Animation::updateEffects()
    {
        // We do not need to visit scene every frame.
        // We can use a bool flag to check in spellcasting effect found.
        if (!mHasMagicEffects)
            return;

        // TODO: objects without animation still will have
        // transformation nodes with finished callbacks
        RemoveFinishedCallbackVisitor visitor;
        mInsert->accept(visitor);
        visitor.remove();
        mHasMagicEffects = visitor.mHasMagicEffects;
    }

    bool Animation::upperBodyReady() const
    {
        for (AnimStateMap::const_iterator stateiter = mStates.begin(); stateiter != mStates.end(); ++stateiter)
        {
            if (stateiter->second.mPriority.contains(int(MWMechanics::Priority_Hit))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Weapon))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Knockdown))
                || stateiter->second.mPriority.contains(int(MWMechanics::Priority_Death)))
                return false;
        }
        return true;
    }

    const osg::Node* Animation::getNode(std::string_view name) const
    {
        NodeMap::const_iterator found = getNodeMap().find(name);
        if (found == getNodeMap().end())
            return nullptr;
        else
            return found->second;
    }

    std::optional<osg::Matrixf> Animation::getNodeWorldTransform(std::string_view name) const
    {
        const osg::Node* node = getNode(name);
        if (node == nullptr)
            return std::nullopt;
        // Never empty: a node without parents still yields the path to itself
        return osg::computeLocalToWorld(node->getParentalNodePaths()[0]);
    }

    std::optional<osg::Matrixf> Animation::getHeadWorldTransform() const
    {
        if (std::optional<osg::Matrixf> transform = getNodeWorldTransform("Head"))
            return transform;
        return getNodeWorldTransform("Bip01 Head");
    }

    void Animation::setAlpha(float actorFade, float alpha)
    {
        if ((alpha == mAlpha && actorFade == mActorFade) || !mObjectRoot)
            return;
        mAlpha = alpha;
        mActorFade = actorFade;

        // TODO: we use it to fade actors away too, but it would be nice to have a dithering shader instead.
        if (mAlpha != 1.f || mActorFade != 1.f)
        {
            if (mTransparencyUpdater == nullptr)
            {
                mTransparencyUpdater = new TransparencyUpdater(actorFade, alpha);
                mObjectRoot->addCullCallback(mTransparencyUpdater);
            }
            else
                mTransparencyUpdater->setAlpha(actorFade, alpha);
        }
        else
        {
            mObjectRoot->removeCullCallback(mTransparencyUpdater);
            mTransparencyUpdater = nullptr;
        }
        if (mExtraLightSource)
            mExtraLightSource->setActorFade(actorFade);
    }

    void Animation::setLightEffect(float effect)
    {
        if (effect == 0)
        {
            if (mGlowLight)
            {
                mInsert->removeChild(mGlowLight);
                mGlowLight = nullptr;
            }
        }
        else
        {
            // 1 pt of Light magnitude corresponds to 1 foot of radius
            float radius = effect * std::ceil(Constants::UnitsPerFoot);
            // Arbitrary multiplier used to make the obvious cut-off less obvious
            float cutoffMult = 3;

            if (!mGlowLight || (radius * cutoffMult) != mGlowLight->getRadius())
            {
                if (mGlowLight)
                {
                    mInsert->removeChild(mGlowLight);
                    mGlowLight = nullptr;
                }

                SceneUtil::Light light;
                light.setDiffuse(osg::Vec4f(0, 0, 0, 0));
                light.setSpecular(osg::Vec4f(0, 0, 0, 0));
                light.setAmbient(osg::Vec4f(1.5f, 1.5f, 1.5f, 1.f));

                bool isExterior = mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior();
                SceneUtil::configureLight(light, radius, isExterior);

                mGlowLight = new SceneUtil::LightSource;
                mGlowLight->setNodeMask(Mask_Lighting);
                mInsert->addChild(mGlowLight);
                mGlowLight->setLight(light);
            }

            mGlowLight->setRadius(radius * cutoffMult);
        }
    }

    void Animation::addControllers()
    {
        mHeadController = addRotateController("bip01 head");
        mSpineController = addRotateController("bip01 spine1");
        mRootController = addRotateController("bip01");
    }

    osg::ref_ptr<RotateController> Animation::addRotateController(std::string_view bone)
    {
        auto iter = getNodeMap().find(bone);
        if (iter == getNodeMap().end())
            return nullptr;
        osg::MatrixTransform* node = iter->second;

        bool foundKeyframeCtrl = false;
        osg::Callback* cb = node->getUpdateCallback();
        while (cb)
        {
            if (dynamic_cast<NifAnimBlendController*>(cb) || dynamic_cast<BoneAnimBlendController*>(cb)
                || dynamic_cast<SceneUtil::KeyframeController*>(cb))
            {
                foundKeyframeCtrl = true;
                break;
            }
            cb = cb->getNestedCallback();
        }
        // Note: AnimBlendController also does the reset so if one is present - we should add the rotation node
        // Without KeyframeController the orientation will not be reseted each frame, so
        // RotateController shouldn't be used for such nodes.
        if (!foundKeyframeCtrl)
            return nullptr;

        osg::ref_ptr<RotateController> controller(new RotateController(mObjectRoot.get()));
        node->addUpdateCallback(controller);
        mActiveControllers.emplace_back(node, controller);
        return controller;
    }

    void Animation::setHeadPitch(float pitchRadians)
    {
        mHeadPitchRadians = pitchRadians;
    }

    void Animation::setHeadYaw(float yawRadians)
    {
        mHeadYawRadians = yawRadians;
    }

    float Animation::getHeadPitch() const
    {
        return mHeadPitchRadians;
    }

    float Animation::getHeadYaw() const
    {
        return mHeadYawRadians;
    }

    void Animation::removeFromScene()
    {
        removeFromSceneImpl();
    }

    std::optional<osg::Matrixf> Animation::getNodeTransformRelativeToBase(int nifRecordIndex)
    {
        auto nodePathFound = mNifRecordIndexToNodePath.find(nifRecordIndex);
        if (nodePathFound == mNifRecordIndexToNodePath.end())
        {
            NifOsg::FindGroupByRecordIndex visitor(nifRecordIndex);
            mInsert->accept(visitor);
            if (!visitor.mFound)
                return std::nullopt;
            osg::NodePath nodePath = visitor.mFoundPath;
            nodePath.erase(nodePath.begin());
            nodePathFound = mNifRecordIndexToNodePath.emplace(nifRecordIndex, nodePath).first;
        }
        return osg::computeLocalToWorld(nodePathFound->second);
    }

    void Animation::removeFromSceneImpl()
    {
        if (mGlowLight != nullptr)
            mInsert->removeChild(mGlowLight);

        if (mObjectRoot != nullptr)
            mInsert->removeChild(mObjectRoot);
    }

    void Animation::animationEnded(AnimState& state) const
    {
        MWBase::Environment::get().getLuaManager()->animationEnded(
            mPtr, state.mGroupname, state.getTime(), state.getCompletion(), state.mStartKey, state.mStopKey);
    }

    MWWorld::MovementDirectionFlags Animation::getSupportedMovementDirections(
        std::span<const std::string_view> prefixes) const
    {
        MWWorld::MovementDirectionFlags result = 0;
        for (const std::string_view prefix : prefixes)
        {
            auto it = std::find_if(mSupportedDirections.begin(), mSupportedDirections.end(),
                [prefix](const auto& direction) { return direction.first == prefix; });
            if (it == mSupportedDirections.end())
            {
                mSupportedDirections.emplace_back(prefix, 0);
                it = mSupportedDirections.end() - 1;
                for (const std::string_view animation : mSupportedAnimations)
                {
                    if (!animation.starts_with(prefix))
                        continue;
                    if (animation.ends_with("forward"))
                        it->second |= MWWorld::MovementDirectionFlag_Forward;
                    else if (animation.ends_with("back"))
                        it->second |= MWWorld::MovementDirectionFlag_Back;
                    else if (animation.ends_with("left"))
                        it->second |= MWWorld::MovementDirectionFlag_Left;
                    else if (animation.ends_with("right"))
                        it->second |= MWWorld::MovementDirectionFlag_Right;
                }
            }
            result |= it->second;
        }
        return result;
    }

    // ------------------------------------------------------

    float Animation::AnimationTime::getValue(osg::NodeVisitor*)
    {
        if (mTimePtr)
            return *mTimePtr;
        return 0.f;
    }

    float EffectAnimationTime::getValue(osg::NodeVisitor*)
    {
        return mTime;
    }

    void EffectAnimationTime::addTime(float duration)
    {
        mTime += duration;
    }

    void EffectAnimationTime::resetTime(float time)
    {
        mTime = time;
    }

    float EffectAnimationTime::getTime() const
    {
        return mTime;
    }

    // --------------------------------------------------------------------------------

    ObjectAnimation::ObjectAnimation(const MWWorld::Ptr& ptr, const std::string& model,
        Resource::ResourceSystem* resourceSystem, bool animated, bool allowLight)
        : Animation(ptr, osg::ref_ptr<osg::Group>(ptr.getRefData().getBaseNode()), resourceSystem)
    {
        if (!model.empty())
        {
            setObjectRoot(model, false, false, false);
            if (animated)
                addAnimSource(model, model);

            if (!ptr.getClass().getEnchantment(ptr).empty())
                mGlowUpdater = SceneUtil::addEnchantedGlow(
                    mObjectRoot, mResourceSystem, ptr.getClass().getEnchantmentColor(ptr));
        }
        if (ptr.getType() == ESM::Light::sRecordId && allowLight)
            addExtraLight(getOrCreateObjectRoot(), SceneUtil::LightCommon(*ptr.get<ESM::Light>()->mBase));
        if (ptr.getType() == ESM4::Light::sRecordId && allowLight)
            addExtraLight(getOrCreateObjectRoot(), SceneUtil::LightCommon(*ptr.get<ESM4::Light>()->mBase));

        if (!allowLight && mObjectRoot)
        {
            RemoveParticlesVisitor visitor;
            mObjectRoot->accept(visitor);
            visitor.remove();
        }

        if (Settings::game().mDayNightSwitches && SceneUtil::hasUserDescription(mObjectRoot, Constants::NightDayLabel))
        {
            const bool exterior = ptr.isInCell() && ptr.getCell()->getCell()->isExterior();
            const WindowLights::NightHours hours = exterior
                ? WindowLights::nightHours(
                    ptr.getRefData().getPosition().asVec3(), ptr.getCell()->getCell()->getWorldSpace())
                : WindowLights::NightHours();
            AddSwitchCallbacksVisitor visitor(hours);
            mObjectRoot->accept(visitor);
            // daylight through the window, indoors
            if (Settings::shaders().mWindowLight > 0.f && ptr.isInCell() && !ptr.getCell()->getCell()->isExterior())
            {
                const osg::Vec3f pos = ptr.getRefData().getPosition().asVec3();
                WindowLights::addWindowLight(mObjectRoot, pos,
                    ptr.getCellRef().getRefId().toDebugString() + " at " + std::to_string(static_cast<int>(pos.x()))
                        + "," + std::to_string(static_cast<int>(pos.y())) + "," + std::to_string(static_cast<int>(pos.z())));
            }
            // and at night outdoors, its light on the street
            else if (Settings::shaders().mNightWindowLight > 0.f && ptr.isInCell() && ptr.getCell()->getCell()->isExterior())
                WindowLights::addNightWindowLights(mObjectRoot, ptr.getCellRef().getRefId().toDebugString(), hours);
        }

        if (Settings::game().mGraphicHerbalism && ptr.getRefData().getCustomData() != nullptr
            && ObjectAnimation::canBeHarvested())
        {
            harvest(ptr);
        }
    }

    void ObjectAnimation::harvest(const MWWorld::Ptr& ptr)
    {
        const MWWorld::ContainerStore& store = ptr.getClass().getContainerStore(ptr);
        if (!store.hasVisibleItems())
        {
            HarvestVisitor visitor;
            mObjectRoot->accept(visitor);
        }
    }

    bool ObjectAnimation::canBeHarvested() const
    {
        if (mPtr.getType() != ESM::Container::sRecordId)
            return false;

        const MWWorld::LiveCellRef<ESM::Container>* ref = mPtr.get<ESM::Container>();
        if (!(ref->mBase->mFlags & ESM::Container::Organic))
            return false;

        return SceneUtil::hasUserDescription(mObjectRoot, Constants::HerbalismLabel);
    }

    // ------------------------------

    PartHolder::PartHolder(osg::ref_ptr<osg::Node> node, VFS::Path::NormalizedView model)
        : mNode(std::move(node))
        , mModel(model)
    {
    }

    PartHolder::~PartHolder()
    {
        if (mNode.get() && !mNode->getNumParents())
            Log(Debug::Verbose) << "Part \"" << mNode->getName() << "\" has no parents";

        if (mNode.get() && mNode->getNumParents())
        {
            if (mNode->getNumParents() > 1)
                Log(Debug::Verbose) << "Part \"" << mNode->getName() << "\" has multiple (" << mNode->getNumParents()
                                    << ") parents";
            mNode->getParent(0)->removeChild(mNode);
        }
    }

    float Animation::AnimState::getCompletion() const
    {
        if (mStopTime > mStartTime)
            return (getTime() - mStartTime) / (mStopTime - mStartTime);
        else
            return mPlaying ? 0.0f : 1.0f;
    }
}
