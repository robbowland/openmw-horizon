#ifndef OPENMW_MWRENDER_POSTURECONTROLLER_H
#define OPENMW_MWRENDER_POSTURECONTROLLER_H

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/Quat>
#include <osg/Vec3f>

#include <components/sceneutil/nodecallback.hpp>

namespace MWRender
{
    /// Per-bone turns over whatever the animation plays (a posture: an Orc's chest out, a High Elf's chin up; or a
    /// short gesture), set from Lua (animation.setBoneTurn) instead of a copy of every clip per posture. Each bone is
    /// turned in the actor's model space about its own pivot, after the animation has posed it and before foot IK
    /// (which runs last) and skinning read the bones. Each turn eases toward its target.
    struct PostureState
    {
        struct Turn
        {
            osg::Quat mTarget; // model space
            osg::Quat mCurrent;
            float mSeconds = 0.3f; // about the time to reach the target
            bool mReleased = false; // easing out: forgotten once it is
        };
        // One bone's turns by layer name, so that scripts sharing a bone add up. They are applied in name order (the
        // unnamed layer first), whichever script set its turn last.
        using Layers = std::map<std::string, Turn, std::less<>>;
        std::map<std::string, Layers> mBones; // by bone name, lower case; a bone once turned stays (the controller)

        /// See ActorAnimation::setBoneTurn. Returns whether the bone is new here.
        bool setTurn(std::string_view bone, const std::optional<osg::Vec3f>& degrees, float seconds,
            std::string_view layer);
    };

    class PostureController : public SceneUtil::NodeCallback<PostureController>
    {
    public:
        PostureController(const osg::Node* modelRoot, std::shared_ptr<PostureState> state,
            const std::map<std::string, osg::ref_ptr<osg::MatrixTransform>>& bones);

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

    private:
        struct Bone
        {
            PostureState::Layers* mLayers = nullptr;
            osg::ref_ptr<osg::MatrixTransform> mNode;
            int mDepth = 0;
            osg::Matrix mBase; // the animation's matrix this frame
            osg::Matrix mWritten; // the matrix last written (a bone no clip poses keeps it: no piling up)
            bool mHasWritten = false;
        };

        const osg::Node* mModelRoot;
        std::shared_ptr<PostureState> mState;
        std::vector<Bone> mBones; // parents before children
        double mLastTime = -1.0;
    };
}

#endif
