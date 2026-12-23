#include "bonesprings.hpp"

#include <algorithm>
#include <cmath>

#include <osg/Camera>
#include <osg/FrameStamp>
#include <osg/NodeVisitor>

#include <components/misc/constants.hpp>
#include <components/misc/dampedspring.hpp>
#include <components/misc/mathutil.hpp>

#include "footiksolver.hpp"

namespace MWRender
{
    namespace
    {
        // Past this speed (units a second; no fall is faster) an actor was put where it is, it did not move there.
        constexpr float sTeleportSpeed = 4500.f;
        // The actor's acceleration is smoothed over about this many seconds.
        constexpr float sPullSeconds = 0.1f;
        // A blow that passes this many units beside a joint (half a person's chest) twists it as much as it swings it
        // over.
        constexpr float sTwistsAt = 8.f;
        // A joint struck this fast (radians a second) gives way fully: its spring is this much slower, and tightens
        // again over about so many seconds.
        constexpr float sGivesAt = 5.f;
        constexpr float sSlackness = 0.6f;
        constexpr float sSlackSeconds = 0.4f;
        // How far a leg may stretch, as a share of its length, before the hips come down for it.
        constexpr float sLegReach = 0.985f;

        osg::Matrix worldMatrix(const osg::Node* node)
        {
            osg::Matrix world;
            for (; node != nullptr && node->asCamera() == nullptr;
                node = node->getNumParents() > 0 ? node->getParent(0) : nullptr)
                if (const osg::Transform* transform = node->asTransform())
                {
                    osg::Matrix local;
                    transform->computeLocalToWorldMatrix(local, nullptr);
                    world.postMult(local);
                }
            return world;
        }

        /// a x + b y of two affine matrices; the last column stays an affine matrix's, so a point can be multiplied by
        /// it.
        osg::Matrix combine(const osg::Matrix& a, double x, const osg::Matrix& b, double y)
        {
            osg::Matrix result;
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 3; ++column)
                    result(row, column) = a(row, column) * x + b(row, column) * y;
            return result;
        }

        /// A vector given in the space a frame is placed in, along the frame's own axes.
        osg::Vec3f inside(const osg::Matrix& frame, const osg::Vec3f& vector)
        {
            const double scale = osg::Vec3d(frame(0, 0), frame(0, 1), frame(0, 2)).length2();
            return osg::Matrix::transform3x3(frame, vector) / scale;
        }

        /// Held within a limit it nears but never meets: a small offset passes almost unchanged, a large one never
        /// stops dead.
        osg::Vec3f within(const osg::Vec3f& offset, float limit)
        {
            if (limit <= 0.f)
                return osg::Vec3f();
            return offset / std::sqrt(1.f + offset.length2() / (limit * limit));
        }

        osg::Quat toQuat(const osg::Vec3f& turn)
        {
            const float angle = turn.length();
            return angle > 1e-6f ? osg::Quat(angle, turn / angle) : osg::Quat();
        }

        /// The part of a turn that is about one axis, in radians.
        float turnAbout(const osg::Quat& turn, const osg::Vec3f& axis)
        {
            const osg::Vec3d along(turn.x(), turn.y(), turn.z());
            return static_cast<float>(Misc::normalizeAngle(2.0 * std::atan2(along * osg::Vec3d(axis), turn.w())));
        }

        float heading(const osg::Matrix& world)
        {
            return static_cast<float>(std::atan2(-world(1, 0), world(1, 1)));
        }

        /// Where the weight of a bone hangs unless the script says: at the next bone.
        osg::Vec3f findNextBone(const osg::MatrixTransform& bone)
        {
            for (unsigned int i = 0; i < bone.getNumChildren(); ++i)
                if (const osg::Transform* transform = bone.getChild(i)->asTransform())
                    if (const osg::MatrixTransform* child = transform->asMatrixTransform())
                        if (child->getMatrix().getTrans().length2() > 1.0)
                            return child->getMatrix().getTrans();
            return osg::Vec3f(10.f, 0.f, 0.f);
        }

        float distanceToSegment(const osg::Vec3f& point, const osg::Vec3f& from, const osg::Vec3f& to)
        {
            const osg::Vec3f along = to - from;
            const float share = std::clamp((point - from) * along / std::max(along.length2(), 1e-6f), 0.f, 1.f);
            return (point - from - along * share).length();
        }
    }

    void BoneSprings::setSpring(const std::string& bone, const std::optional<BoneSpring>& spring)
    {
        mSettled = false;
        if (!spring)
        {
            if (const auto found = mSwings.find(bone); found != mSwings.end())
                found->second.mLeaving = true;
            return;
        }
        const auto [swing, added] = mSwings.try_emplace(bone);
        mBound = mBound && !added && swing->second.mSpring.mGrips == spring->mGrips
            && swing->second.mSpring.mWeightAt == spring->mWeightAt;
        swing->second.mSpring = *spring;
        swing->second.mLeaving = false;
    }

    void BoneSprings::lendSpring(const std::string& bone)
    {
        const auto [swing, added] = mSwings.try_emplace(bone);
        if (!added)
            return;
        swing->second.mLeaving = true;
        mBound = false;
    }

    void BoneSprings::release()
    {
        for (auto& [name, swing] : mSwings)
            swing.mLeaving = true;
        mShift.mTarget = osg::Vec3f();
        mSettled = false;
    }

    std::vector<std::string> BoneSprings::getBones() const
    {
        std::vector<std::string> bones;
        for (const auto& [name, swing] : mSwings)
        {
            bones.push_back(name);
            if (!swing.mSpring.mGrips.empty())
                bones.push_back(swing.mSpring.mGrips);
        }
        return bones;
    }

    void BoneSprings::shiftBody(const osg::Vec3f& units, float seconds)
    {
        mShift.mTarget = units;
        mShift.mSeconds = seconds;
        mSettled = false;
    }

    void BoneSprings::push(const osg::Vec3f& velocity, const osg::Vec3f& at)
    {
        if (!mBound)
            return;
        readShownPose();
        const osg::Matrix world = worldMatrix(mModelRoot);
        const osg::Vec3f struckAt = at * osg::Matrix::inverse(world);
        int struck = -1;
        float nearest = std::numeric_limits<float>::max();
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            const Joint& joint = mJoints[i];
            if (joint.mSwing == nullptr || joint.mSwing->mSpring.mGive <= 0.f)
                continue;
            const float distance
                = distanceToSegment(struckAt, joint.mSwung.getTrans(), joint.mSwing->mWeightAt * joint.mSwung);
            if (distance < nearest)
            {
                nearest = distance;
                struck = static_cast<int>(i);
            }
        }
        share(struck, inside(world, velocity), struckAt);
    }

    void BoneSprings::pushBone(const std::string& bone, const osg::Vec3f& velocity)
    {
        const int struck = findSwing(bone);
        if (struck < 0)
            return;
        readShownPose();
        share(struck, inside(worldMatrix(mModelRoot), velocity),
            mJoints[struck].mSwing->mWeightAt * mJoints[struck].mSwung);
    }

    void BoneSprings::turnBone(const std::string& bone, const osg::Vec3f& turn)
    {
        const int struck = findSwing(bone);
        if (struck < 0)
            return;
        readShownPose();
        mJoints[struck].mSwing->mTurnSpeed += inside(getParent(mJoints[struck], &Joint::mSwung), turn);
        mSettled = false;
    }

    /// Each sprung bone from the struck one up to the hips takes its share, so that together they start the struck
    /// place off at the given velocity (model space).
    void BoneSprings::share(int struck, const osg::Vec3f& velocity, const osg::Vec3f& at)
    {
        float total = 0.f;
        for (int i = struck; i >= 0; i = mJoints[i].mParent)
            if (mJoints[i].mSwing != nullptr)
                total += mJoints[i].mSwing->mSpring.mGive;
        if (total <= 0.f)
            return;
        for (int i = struck; i >= 0; i = mJoints[i].mParent)
        {
            if (mJoints[i].mSwing == nullptr)
                continue;
            Swing& swing = *mJoints[i].mSwing;
            const osg::Matrix& parent = getParent(mJoints[i], &Joint::mSwung);
            const osg::Vec3f part = inside(parent, velocity) * (swing.mSpring.mGive / total);
            if (swing.mSpring.mShift > 0.f)
            {
                swing.mMoveSpeed += part;
                continue;
            }
            const osg::Vec3f before = swing.mTurnSpeed;
            // A blow aimed through a bone swings it over; one that passes beside it, at a shoulder, mostly twists it.
            const osg::Vec3f arm = inside(parent, at - mJoints[i].mSwung.getTrans());
            osg::Vec3f axis = osg::Matrix::transform3x3(swing.mWeightAt, mJoints[i].mBone.mNode->getMatrix());
            const float length = axis.normalize();
            const osg::Vec3f along = axis * (arm * axis);
            const float turning = (arm ^ part) * axis;
            const float lever2 = turning * turning / std::max((part - axis * (part * axis)).length2(), 1e-6f);
            const float twist = lever2 / (lever2 + sTwistsAt * sTwistsAt);
            // (a blow right beside the joint would spin it: it counts as landing at least half way out to the weight)
            swing.mTurnSpeed += (along ^ part) * ((1.f - twist) / std::max(along.length2(), 0.25f * length * length));
            if (lever2 > 1e-4f)
                swing.mTurnSpeed += axis * (turning * twist / lever2);
            swing.mSlack = std::max(swing.mSlack, std::min((swing.mTurnSpeed - before).length() / sGivesAt, 1.f));
        }
        mSettled = false;
    }

    void BoneSprings::bind(const osg::Group* modelRoot, const osg::Node* root, const std::map<std::string, Bone>& bones,
        const std::vector<FootIkController::Leg>& legs)
    {
        for (Joint& joint : mJoints)
            joint.mBone.restore();
        if (mModelRoot != modelRoot)
            rest();
        mModelRoot = modelRoot;
        mJoints.clear();
        mLegs.clear();
        mGrips.clear();
        mHips = -1;

        for (auto& [name, swing] : mSwings)
        {
            const auto bone = bones.find(name);
            // the root's own controllers pose it before restore() can put it back
            if (bone == bones.end() || bone->second.mNode == root)
                continue;
            mJoints[addJoint(bone->second.mNode)].mSwing = &swing;
            swing.mGroup = bone->second.mGroup;
            swing.mWeightAt = swing.mSpring.mWeightAt.value_or(findNextBone(*bone->second.mNode));
        }

        for (const FootIkController::Leg& leg : legs)
            mLegs.push_back(Limb{ addJoint(leg.mThigh), addJoint(leg.mCalf), addJoint(leg.mFoot), leg.mBendHint });
        if (!mLegs.empty())
            for (int i = mJoints[mLegs.front().mUpper].mParent; i >= 0; i = mJoints[i].mParent)
                if (mJoints[i].mParent >= 0 && mJoints[mJoints[i].mParent].mBone.mNode == root)
                    mHips = i;

        for (const auto& [name, swing] : mSwings)
        {
            const auto hand = bones.find(name);
            const auto held = bones.find(swing.mSpring.mGrips);
            if (hand == bones.end() || held == bones.end())
                continue;
            Grip grip;
            grip.mHeld = addJoint(held->second.mNode);
            grip.mArm.mEnd = addJoint(hand->second.mNode);
            grip.mArm.mLower = mJoints[grip.mArm.mEnd].mParent;
            grip.mArm.mUpper = grip.mArm.mLower < 0 ? -1 : mJoints[grip.mArm.mLower].mParent;
            grip.mArm.mBend = osg::Vec3f(0.f, -1.f, 0.f);
            if (grip.mArm.mUpper >= 0)
                mGrips.push_back(grip);
        }
        mBound = true;
        mSettled = false;
    }

    int BoneSprings::addJoint(osg::MatrixTransform* node)
    {
        const auto known = std::find_if(
            mJoints.begin(), mJoints.end(), [&](const Joint& joint) { return joint.mBone.mNode == node; });
        if (known != mJoints.end())
            return static_cast<int>(known - mJoints.begin());
        Joint joint;
        joint.mBone.mNode = node;
        for (osg::Node* above = node; above->getNumParents() > 0 && above->getParent(0) != mModelRoot;)
        {
            above = above->getParent(0);
            osg::Transform* transform = above->asTransform();
            if (transform == nullptr || transform->asMatrixTransform() == nullptr)
                continue;
            joint.mParent = addJoint(transform->asMatrixTransform());
            break;
        }
        mJoints.push_back(joint);
        return static_cast<int>(mJoints.size()) - 1;
    }

    int BoneSprings::findSwing(const std::string& bone) const
    {
        const auto swing = mSwings.find(bone);
        if (swing == mSwings.end())
            return -1;
        for (std::size_t i = 0; i < mJoints.size(); ++i)
            if (mJoints[i].mSwing == &swing->second)
                return static_cast<int>(i);
        return -1;
    }

    const osg::Matrix& BoneSprings::getParent(const Joint& joint, const osg::Matrix Joint::* space) const
    {
        static const osg::Matrix sModelRoot;
        return joint.mParent < 0 ? sModelRoot : mJoints[joint.mParent].*space;
    }

    void BoneSprings::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        for (Joint& joint : mJoints)
            joint.mBone.restore();
        traverse(node, nv); // the animation, posture, look-at and foot IK pose the bones

        const float seconds = advance(*nv);
        if (!mBound || !mNear)
        {
            rest();
            return;
        }
        if (seconds > 0.f)
            feelMovement(seconds);
        if (mSettled && !isStirred())
            return;
        readPose();
        swingBones(seconds);
        keepFeet();
        keepGrips();
        writePose();
        dropSettled();
    }

    float BoneSprings::advance(const osg::NodeVisitor& visitor)
    {
        const double now = visitor.getFrameStamp() ? visitor.getFrameStamp()->getSimulationTime() : 0.0;
        const double passed = now - mLastTime;
        mLastTime = now;
        if (passed >= 0.0 && passed <= 0.25)
            return static_cast<float>(passed);
        // out of view for a while, or another game loaded: whatever swung then is over
        rest();
        return 0.f;
    }

    void BoneSprings::rest()
    {
        for (auto& [name, swing] : mSwings)
        {
            swing.mTurn = swing.mTurnSpeed = swing.mMove = swing.mMoveSpeed = osg::Vec3f();
            swing.mSlack = 0.f;
            swing.mCarrier.mFrames = 0;
        }
        mShift.mNow = mShift.mTarget;
        mShift.mSpeed = osg::Vec3f();
        mActor.mFrames = 0;
        mPull = osg::Vec3f();
        mTurnJolt = 0.f;
        mSettled = false;
    }

    void BoneSprings::Carrier::follow(const osg::Matrix& world, float seconds)
    {
        if ((world.getTrans() - mWorld.getTrans()).length() > sTeleportSpeed * seconds)
            mFrames = 0;
        const osg::Matrix none = combine(world, 0.0, world, 0.0);
        const osg::Matrix velocity = mFrames > 0 ? combine(world, 1.0 / seconds, mWorld, -1.0 / seconds) : none;
        mJolt = mFrames > 1 ? combine(velocity, 1.0, mVelocity, -1.0) : none;
        mVelocity = velocity;
        mWorld = world;
        mFrames = std::min(mFrames + 1, 3);
    }

    /// The actor's own movement: how its velocity and its turning changed, and the pull it leans into.
    void BoneSprings::feelMovement(float seconds)
    {
        mWorld = worldMatrix(mModelRoot);
        // Stairs lift an actor by whole steps between two frames; its body rises evenly. Only a fall and a jump count.
        const double height = mWorld.getTrans().z();
        mWalked += osg::Vec3d(mWalk.x() * seconds, mWalk.y() * seconds, mOnGround ? 0.0 : height - mRealHeight);
        mRealHeight = height;
        mWorld.setTrans(mWorld.getTrans().x(), mWorld.getTrans().y(), mWalked.z());
        osg::Matrix walked = mWorld;
        walked.setTrans(mWalked);

        const float before = heading(mActor.mWorld);
        mActor.follow(walked, seconds);
        const osg::Vec3d velocity = mActor.mVelocity.getTrans();
        const float turnRate = Misc::normalizeAngle(heading(mActor.mWorld) - before) / seconds;
        if (!mActor.isFollowed())
        {
            mTurnRate = mActor.mFrames > 1 ? turnRate : 0.f;
            mSmoothVelocity = velocity;
            return;
        }
        mTurnJolt = turnRate - mTurnRate;
        mTurnRate = turnRate;

        // The smoothed velocity trails the real one by its smoothed acceleration times the smoothing time.
        mSmoothVelocity += (velocity - mSmoothVelocity) * (1.0 - std::exp(-seconds / sPullSeconds));
        osg::Vec3f pull = (velocity - mSmoothVelocity) / (sPullSeconds * Constants::GravityUnits);
        pull.z() = 0.f;
        mPull = inside(mActor.mWorld, pull);
    }

    bool BoneSprings::isStirred() const
    {
        return mPull.length2() > 1e-5f || std::abs(mTurnJolt) > 0.02f || mActor.mJolt.getTrans().length2() > 1.0;
    }

    void BoneSprings::readPose()
    {
        for (Joint& joint : mJoints)
        {
            joint.mLocal = joint.mBone.mNode->getMatrix();
            joint.mFound = joint.mLocal * getParent(joint, &Joint::mFound);
            joint.mTurned = false;
        }
    }

    void BoneSprings::readShownPose()
    {
        for (Joint& joint : mJoints)
            joint.mSwung = joint.mBone.mNode->getMatrix() * getParent(joint, &Joint::mSwung);
    }

    void BoneSprings::swingBones(float seconds)
    {
        if (seconds > 0.f && mShift.isActive())
        {
            // a spring at full damping has come about 95% of the way after 3/4 of its period
            const Misc::DampedSpringStep step(0.75f / std::max(mShift.mSeconds, 0.01f), 1.f, seconds);
            osg::Vec3f left = mShift.mNow - mShift.mTarget;
            step.apply(left, mShift.mSpeed);
            const bool arrived = left.length2() < 1e-6f && mShift.mSpeed.length2() < 1e-4f;
            mShift.mNow = arrived ? mShift.mTarget : mShift.mTarget + left;
        }
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            Joint& joint = mJoints[i];
            const osg::Matrix& parent = getParent(joint, &Joint::mSwung);
            if (joint.mSwing != nullptr)
            {
                if (seconds > 0.f)
                    drive(*joint.mSwing, joint.mLocal, parent, seconds);
                turn(joint, getParent(joint, &Joint::mFound), parent);
            }
            if (static_cast<int>(i) == mHips && mShift.mNow != osg::Vec3f())
            {
                joint.mLocal.setTrans(joint.mLocal.getTrans() + inside(parent, mShift.mNow));
                joint.mTurned = true;
            }
            carry(i);
        }
    }

    void BoneSprings::carry(std::size_t i)
    {
        Joint& joint = mJoints[i];
        joint.mCarried = joint.mTurned || (joint.mParent >= 0 && mJoints[joint.mParent].mCarried);
        joint.mSwung = joint.mCarried ? joint.mLocal * getParent(joint, &Joint::mSwung) : joint.mFound;
    }

    /// One frame of a spring: what the movement of its carrier did to it, then its own swing. `local` is the bone's
    /// pose, `parent` its parent bone as swung (model space); the spring's state is along the parent's axes.
    void BoneSprings::drive(Swing& swing, const osg::Matrix& local, const osg::Matrix& parent, float seconds)
    {
        const BoneSpring& spring = swing.mSpring;
        const osg::Matrix parentWorld = parent * mWorld;
        if (spring.mFollowsBone)
            swing.mCarrier.follow(parentWorld, seconds);

        osg::Vec3f leanTurn;
        osg::Vec3f leanMove;
        if (!swing.mLeaving && mClipPriorities[swing.mGroup] < spring.mBelow)
        {
            const osg::Vec3f joint = local.getTrans();
            const osg::Vec3f arm = osg::Matrix::transform3x3(swing.mWeightAt, local);
            // How much of the change in a place's velocity the weight there misses: it keeps the old one.
            const auto missed = [&](const osg::Vec3f& place) {
                const osg::Vec3f change
                    = spring.mFollowsBone ? place * swing.mCarrier.mJolt : (place * parent) * mActor.mJolt;
                return inside(parentWorld,
                    osg::Vec3f(change.x() * spring.mLag, change.y() * spring.mLag, change.z() * spring.mSink));
            };
            swing.mTurnSpeed -= (arm ^ missed(joint + arm)) / arm.length2();
            if (!spring.mFollowsBone)
            {
                // the actor turning: a trunk trails about its own length
                const osg::Vec3f up = inside(parent, osg::Vec3f(0.f, 0.f, 1.f));
                swing.mTurnSpeed -= arm * ((arm * up) * mTurnJolt * spring.mLag / arm.length2());
            }
            // (a body leaning by its pull in radians is in balance, near enough)
            leanTurn = inside(parent, osg::Vec3f(-mPull.y(), mPull.x(), 0.f)) * spring.mLean;
            if (spring.mShift > 0.f)
            {
                swing.mMoveSpeed -= missed(joint);
                const float height = std::max(0.f, static_cast<float>((joint * parent).z()));
                leanMove = inside(parent, mPull) * (height * spring.mLean);
            }
        }

        if (spring.mHinge)
        {
            swing.mTurnSpeed = *spring.mHinge * (swing.mTurnSpeed * *spring.mHinge);
            leanTurn = *spring.mHinge * (leanTurn * *spring.mHinge);
        }

        const Misc::DampedSpringStep step(
            spring.mFrequency * (1.f - sSlackness * swing.mSlack), spring.mDamping, seconds);
        swing.mSlack *= std::exp(-seconds / sSlackSeconds);
        const auto swingAbout = [&](osg::Vec3f& offset, osg::Vec3f& speed, const osg::Vec3f& middle, float limit) {
            offset -= middle;
            step.apply(offset, speed);
            offset += middle;
            // (shown within the limit: past a few times that it would only hang there)
            if (offset.length() > 3.f * limit)
                offset *= 3.f * limit / offset.length();
        };
        swingAbout(swing.mTurn, swing.mTurnSpeed, leanTurn, spring.mLimit);
        swingAbout(swing.mMove, swing.mMoveSpeed, leanMove, spring.mShift);
    }

    void BoneSprings::turn(Joint& joint, const osg::Matrix& parentFound, const osg::Matrix& parent)
    {
        const Swing& swing = *joint.mSwing;
        osg::Quat turn;
        if (swing.mSpring.mLevel > 0.f && joint.mParent >= 0 && mJoints[joint.mParent].mCarried)
            turn.slerp(swing.mSpring.mLevel, osg::Quat(), (parentFound * osg::Matrix::inverse(parent)).getRotate());
        float limit = swing.mSpring.mLimit;
        if (swing.mSpring.mHinge)
        {
            // an elbow or a knee opens towards straight, never past it
            const float bend = turnAbout(joint.mLocal.getRotate(), *swing.mSpring.mHinge);
            if (bend * (swing.mTurn * *swing.mSpring.mHinge) < 0.f)
                limit = std::min(limit, 0.8f * std::abs(bend));
        }
        turn = turn * toQuat(within(swing.mTurn, limit));
        const osg::Vec3f move = within(swing.mMove, swing.mSpring.mShift);
        if (turn.zeroRotation() && move == osg::Vec3f())
            return;
        const osg::Vec3d at = joint.mLocal.getTrans() + move;
        joint.mLocal.setTrans(osg::Vec3d());
        joint.mLocal.postMultRotate(turn);
        joint.mLocal.setTrans(at);
        joint.mTurned = true;
    }

    void BoneSprings::keepFeet()
    {
        const bool moved = std::any_of(mLegs.begin(), mLegs.end(), [&](const Limb& leg) {
            const int hips = mJoints[leg.mUpper].mParent;
            return hips >= 0 && mJoints[hips].mCarried;
        });
        if (!moved)
            return;

        // Where a leg is now too short to reach its foot, the hips come down until it does.
        float drop = 0.f;
        for (const Limb& leg : mLegs)
        {
            const osg::Vec3f knee = mJoints[leg.mLower].mFound.getTrans();
            const osg::Vec3f foot = mJoints[leg.mEnd].mFound.getTrans();
            const osg::Vec3f thigh = mJoints[leg.mUpper].mFound.getTrans();
            const float length = (knee - thigh).length() + (foot - knee).length();
            const float reach = std::max(length * sLegReach, (foot - thigh).length());
            const osg::Vec3f from = osg::Vec3f(mJoints[leg.mUpper].mSwung.getTrans()) - foot;
            const float height = std::sqrt(std::max(0.f, reach * reach - from.x() * from.x() - from.y() * from.y()));
            drop = std::min(drop, height - from.z());
        }
        if (mHips >= 0 && drop < 0.f)
        {
            Joint& hips = mJoints[mHips];
            hips.mLocal.setTrans(
                hips.mLocal.getTrans() + inside(getParent(hips, &Joint::mSwung), osg::Vec3f(0.f, 0.f, drop)));
            hips.mTurned = true;
            for (std::size_t i = mHips; i < mJoints.size(); ++i)
                carry(i);
        }

        for (const Limb& leg : mLegs)
            reach(leg, mJoints[leg.mEnd].mFound, 0.97f);
    }

    void BoneSprings::keepGrips()
    {
        for (const Grip& grip : mGrips)
        {
            const Joint& hand = mJoints[grip.mArm.mEnd];
            const Joint& held = mJoints[grip.mHeld];
            if (hand.mCarried || held.mCarried)
                reach(grip.mArm, hand.mFound * osg::Matrix::inverse(held.mFound) * held.mSwung, 0.995f);
        }
    }

    /// Bends the limb so its end is at the target again, turned as the target is.
    void BoneSprings::reach(const Limb& limb, const osg::Matrix& target, float soften)
    {
        Joint& upper = mJoints[limb.mUpper];
        Joint& lower = mJoints[limb.mLower];
        Joint& end = mJoints[limb.mEnd];
        // Bones between the joints (a guar's horselink) ride along as posed.
        const osg::Matrix lowerLinks = between(limb.mLower, limb.mUpper);
        const osg::Matrix endLinks = between(limb.mEnd, limb.mLower);
        FootIk::LegPose pose{ upper.mLocal, lower.mLocal * lowerLinks, end.mLocal * endLinks };
        const osg::Vec3f lift = target.getTrans() - end.mSwung.getTrans();
        const osg::Quat tilt = (osg::Matrix::inverse(end.mSwung) * target).getRotate();
        FootIk::solveLeg(getParent(upper, &Joint::mSwung), pose, lift, tilt, limb.mBend, soften);
        upper.mLocal = pose.mThigh;
        lower.mLocal = pose.mCalf * osg::Matrix::inverse(lowerLinks);
        end.mLocal = pose.mFoot * osg::Matrix::inverse(endLinks);
        upper.mTurned = lower.mTurned = end.mTurned = true;
        carry(limb.mUpper);
        carry(limb.mLower);
        carry(limb.mEnd);
    }

    osg::Matrix BoneSprings::between(int child, int ancestor) const
    {
        osg::Matrix links;
        for (int i = mJoints[child].mParent; i >= 0 && i != ancestor; i = mJoints[i].mParent)
            links.postMult(mJoints[i].mLocal);
        return links;
    }

    void BoneSprings::writePose()
    {
        for (Joint& joint : mJoints)
            if (joint.mTurned)
                joint.mBone.write(joint.mLocal);
    }

    void BoneSprings::dropSettled()
    {
        mSettled = !mShift.isActive();
        for (auto it = mSwings.begin(); it != mSwings.end();)
        {
            Swing& swing = it->second;
            const bool still = swing.mTurn.length2() < 1e-8f && swing.mTurnSpeed.length2() < 1e-6f
                && swing.mMove.length2() < 1e-6f && swing.mMoveSpeed.length2() < 1e-4f;
            if (still)
                swing.mTurn = swing.mTurnSpeed = swing.mMove = swing.mMoveSpeed = osg::Vec3f();
            // a spring that follows its bone watches the clip's every move
            mSettled = mSettled && still && (swing.mLeaving || !swing.mSpring.mFollowsBone);
            if (!still || !swing.mLeaving)
            {
                ++it;
                continue;
            }
            std::erase_if(mGrips, [&](const Grip& grip) { return mJoints[grip.mArm.mEnd].mSwing == &swing; });
            for (Joint& joint : mJoints)
                if (joint.mSwing == &swing)
                    joint.mSwing = nullptr;
            it = mSwings.erase(it);
        }
    }
}
