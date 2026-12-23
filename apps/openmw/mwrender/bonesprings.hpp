#ifndef OPENMW_MWRENDER_BONESPRINGS_H
#define OPENMW_MWRENDER_BONESPRINGS_H

#include <array>
#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <osg/Matrix>
#include <osg/MatrixTransform>
#include <osg/Vec2f>
#include <osg/Vec3f>
#include <osg/ref_ptr>

#include <components/sceneutil/nodecallback.hpp>

#include "blendmask.hpp"
#include "bonelayer.hpp"
#include "footikcontroller.hpp"

namespace MWRender
{
    /// How one bone swings; animation.setBoneSpring (files/lua_api/openmw/animation.lua) says what each value does.
    struct BoneSpring
    {
        float mFrequency = 2.f; // swings a second
        float mDamping = 0.6f; // 1 comes back without passing the pose
        float mLag = 1.f; // 0-1
        float mSink = 1.f; // the same, up and down
        float mLean = 0.f; // 0-1
        float mLevel = 0.f; // 0-1
        float mGive = 1.f;
        float mLimit = 0.26f; // radians
        float mShift = 0.f; // units
        bool mFollowsBone = true; // shaken by its parent bone's movement, else by the actor's own only
        int mBelow = std::numeric_limits<int>::max(); // clip priority
        std::string mGrips; // a bone's name in lower case, or empty
        std::optional<osg::Vec3f> mHinge; // unit length, along the parent bone's axes
        std::optional<osg::Vec3f> mWeightAt; // in the bone's own frame; by default the next bone
    };

    /// Weight for any bone. Springs start each frame from the pose that the animation, posture and foot IK left: a
    /// body leans into a start or a turn, arms and tails trail and swing past, a landing sinks into the knees and a
    /// blow shakes what it hits. The feet then go back where they were, and so does the second hand on a two-handed
    /// grip. Runs on the bone all the others hang from, before (so outside) foot IK's callback. Kept while controllers
    /// are rebuilt: a swing outlives the clip it started in.
    class BoneSprings : public SceneUtil::NodeCallback<BoneSprings>
    {
    public:
        struct Bone
        {
            osg::ref_ptr<osg::MatrixTransform> mNode;
            std::size_t mGroup = 0; // the bone group whose clip poses it
        };

        /// No value: the bone settles and is then left alone. `bone` is in lower case, as everywhere here.
        void setSpring(const std::string& bone, const std::optional<BoneSpring>& spring);
        /// A plain spring for the length of a push, on a bone that has none.
        void lendSpring(const std::string& bone);
        /// No springs and no shift from here on; what swings settles.
        void release();

        /// Moves the body, feet staying put, eased over about `seconds`; model space, units.
        void shiftBody(const osg::Vec3f& units, float seconds);

        /// The struck place starts to move with this velocity (world space): the nearest sprung bone and the ones that
        /// carry it share it.
        void push(const osg::Vec3f& velocity, const osg::Vec3f& at);
        void pushBone(const std::string& bone, const osg::Vec3f& velocity);
        /// Radians a second about the model's axes.
        void turnBone(const std::string& bone, const osg::Vec3f& turn);

        /// Whether there is anything to swing or shift.
        bool isNeeded() const { return !mSwings.empty() || mShift.isActive(); }
        /// The bones bind() needs: sprung ones and those a hand grips with.
        std::vector<std::string> getBones() const;

        /// The skeleton to work on: the bone this runs on (none of its own controllers may be sprung), the bones asked
        /// for that it has, and the legs that keep their place.
        void bind(const osg::Group* modelRoot, const osg::Node* root, const std::map<std::string, Bone>& bones,
            const std::vector<FootIkController::Leg>& legs);
        bool isBound(const osg::Group* modelRoot) const { return mBound && mModelRoot == modelRoot; }

        /// The highest priority of the clips that play on each bone group.
        void setClipPriorities(const std::array<int, sNumBlendMasks>& priorities) { mClipPriorities = priorities; }

        /// Away from the player nothing swings; on the ground, going up and down does not count.
        void setPlace(bool near, bool onGround)
        {
            mNear = near;
            mOnGround = onGround;
        }

        /// How fast the actor means to walk; world space. The clip's own surge at each step is not a start or a stop.
        void setWalk(const osg::Vec2f& velocity) { mWalk = velocity; }

        void operator()(osg::Node* node, osg::NodeVisitor* nv);

    private:
        /// What carries a spring, in the world: how each point of it moves, and how that changed since last frame.
        struct Carrier
        {
            osg::Matrix mWorld;
            osg::Matrix mVelocity; // a point in its frame times this: that point's velocity
            osg::Matrix mJolt; // the same for the change of velocity
            int mFrames = 0; // followed without a break: the second knows a velocity, the third a jolt

            void follow(const osg::Matrix& world, float seconds);
            bool isFollowed() const { return mFrames > 2; }
        };

        struct Swing
        {
            BoneSpring mSpring;
            bool mLeaving = false; // no longer wanted: goes once it has settled
            // from the pose, about and along the parent bone's axes
            osg::Vec3f mTurn;
            osg::Vec3f mTurnSpeed;
            osg::Vec3f mMove;
            osg::Vec3f mMoveSpeed;
            float mSlack = 0.f; // 1 just struck, when the muscles give, to 0
            Carrier mCarrier; // the parent bone, for a spring that follows it
            osg::Vec3f mWeightAt; // in the bone's own frame
            std::size_t mGroup = 0;
        };

        struct Shift
        {
            osg::Vec3f mTarget;
            osg::Vec3f mNow;
            osg::Vec3f mSpeed;
            float mSeconds = 0.3f;

            bool isActive() const { return mTarget != osg::Vec3f() || mNow != osg::Vec3f(); }
        };

        /// A bone on the way from the model root to a sprung bone, a foot or a gripping hand; parents come before
        /// their children.
        struct Joint
        {
            LayerBone mBone;
            int mParent = -1; // none: the model root
            Swing* mSwing = nullptr;
            osg::Matrix mLocal; // as found this frame, then as swung
            osg::Matrix mFound; // model space, as the animation and foot IK left it
            osg::Matrix mSwung; // model space, springs included
            bool mTurned = false; // mLocal is not what was found
            bool mCarried = false; // it or a bone that carries it is turned
        };

        /// Two bones that bend so that a third stays in its place: a leg, or an arm on a grip.
        struct Limb
        {
            int mUpper = -1;
            int mLower = -1;
            int mEnd = -1;
            osg::Vec3f mBend; // the way it bends when nearly straight
        };

        struct Grip
        {
            Limb mArm;
            int mHeld = -1; // the hand that holds the same haft
        };

        float advance(const osg::NodeVisitor& visitor);
        void feelMovement(float seconds);
        bool isStirred() const;
        void readPose();
        void swingBones(float seconds);
        void drive(Swing& swing, const osg::Matrix& local, const osg::Matrix& parent, float seconds);
        void turn(Joint& joint, const osg::Matrix& parentFound, const osg::Matrix& parent);
        void carry(std::size_t from);
        void keepFeet();
        void keepGrips();
        void reach(const Limb& limb, const osg::Matrix& target, float soften);
        void writePose();
        void dropSettled();
        void rest();
        void share(int struck, const osg::Vec3f& velocity, const osg::Vec3f& at);
        void readShownPose();
        int addJoint(osg::MatrixTransform* node);
        int findSwing(const std::string& bone) const;
        const osg::Matrix& getParent(const Joint& joint, const osg::Matrix Joint::* space) const;
        osg::Matrix between(int child, int ancestor) const;

        std::map<std::string, Swing> mSwings; // by bone name
        Shift mShift;
        std::vector<Joint> mJoints;
        std::vector<Limb> mLegs;
        std::vector<Grip> mGrips;
        int mHips = -1; // the joint a shift of the body moves: everything but the root hangs from it
        osg::ref_ptr<const osg::Group> mModelRoot;
        bool mBound = false;
        std::array<int, sNumBlendMasks> mClipPriorities{};
        bool mNear = true;
        bool mOnGround = true;

        osg::Vec2f mWalk;
        osg::Matrix mWorld; // the model root's, its height counting falls and jumps only
        Carrier mActor; // the same, but moved as the actor means to walk
        osg::Vec3d mWalked;
        double mRealHeight = 0.0;
        float mTurnRate = 0.f; // of the actor, radians a second
        float mTurnJolt = 0.f;
        osg::Vec3d mSmoothVelocity; // the actor's
        osg::Vec3f mPull; // the actor's smoothed acceleration along the ground, in g; model space
        double mLastTime = -1.0;
        bool mSettled = true;
    };
}

#endif
