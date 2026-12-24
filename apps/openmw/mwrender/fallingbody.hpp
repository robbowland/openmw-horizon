#ifndef OPENMW_MWRENDER_FALLINGBODY_H
#define OPENMW_MWRENDER_FALLINGBODY_H

#include <map>
#include <span>
#include <string>
#include <vector>

#include <osg/Matrix>
#include <osg/Vec3f>
#include <osg/observer_ptr>

#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/nodecallback.hpp>

#include "bodyparts.hpp"
#include "bonelayer.hpp"
#include "limpbody.hpp"

namespace MWRender
{
    /// How a body lies: its bones by name, each in the space of its actor, whatever leans or moves them in between.
    using BodyPose = std::map<std::string, osg::Matrix, Misc::StringUtils::CiComp>;

    /// How animation.dropBody (files/lua_api/openmw/animation.lua) lets a body go.
    struct BodyDrop
    {
        float mSeconds = 0.5f; // the muscles take to give way
        osg::Vec3f mVelocity; // of the whole body, as at a run; world space, units a second
        osg::Vec3f mPush; // of the struck place; world space, units a second
        osg::Vec3f mPushedAt; // world space
        BodyPose mPose; // it fell before, and lies like this
    };

    /// Lets a dead body fall by its weight: the limp body's joints, on the skeleton. Its death goes on underneath. Runs
    /// on the bone all the others hang from, outside every other layer.
    class FallingBody : public SceneUtil::NodeCallback<FallingBody>
    {
    public:
        /// `actor`: the node that has the actor's place in the world.
        FallingBody(const osg::Group* actor, const osg::Group* modelRoot, std::span<const BodyJoint> joints,
            LimpBody::FindGround findGround, const BodyDrop& drop);

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

        /// Empty while it falls.
        BodyPose getRestingPose() const;

    private:
        struct Bone
        {
            LayerBone mLayer;
            osg::Matrix mDrawn; // by the clip, in model space
            osg::Matrix mFallen; // in the actor's space
        };

        /// The end of a limb has a weight but no bone.
        struct Tip
        {
            std::size_t mBone;
            osg::Vec3d mOffset; // in the turn of the bone, unscaled
        };

        void readPose();
        void layDown();
        void writePose();

        osg::observer_ptr<const osg::Group> mActor;
        osg::observer_ptr<const osg::Group> mModelRoot;
        std::vector<Bone> mBones;
        std::vector<Tip> mTips; // their joints of the limp body follow those of the bones
        LimpBody mBody;
        BodyDrop mDrop;
        std::vector<osg::Matrix> mPose; // world space, unscaled
        double mLastTime = -1.0;
        int mFollowed = 0; // frames of the clip, until it falls
        bool mLies;
    };
}

#endif
