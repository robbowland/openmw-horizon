#include "handikcontroller.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include <osg/FrameStamp>
#include <osg/NodeVisitor>
#include <osg/Transform>

#include <components/debug/debuglog.hpp>
#include <components/sceneutil/visitor.hpp>

#include "footikcontroller.hpp"
#include "footiksolver.hpp"

namespace MWRender
{
    namespace
    {
        // Degrees a joint bends for each degree asked: a relaxed hand closes from the little finger, and the tips bend
        // less than the middle joints
        constexpr std::array<float, 5> sDigitCurl{ 0.f, 0.85f, 1.f, 1.05f, 1.1f };
        constexpr std::array<float, 3> sJointCurl{ 1.f, 1.15f, 0.75f };

        /// A critically damped spring stepped exactly.
        template <class T>
        void spring(T& value, T& speed, const T& target, float rate, float duration)
        {
            if (duration <= 0.f)
                return;
            const T away = value - target;
            const T drive = speed + away * rate;
            const float decay = std::exp(-rate * duration);
            value = target + (away + drive * duration) * decay;
            speed = (speed - drive * (rate * duration)) * decay;
        }

        /// A reach of about `seconds`, eased out of rest as well as into it: the spring follows `lead`, which is on its
        /// way to the target itself.
        template <class T>
        void reach(T& value, T& speed, T& lead, const T& target, float seconds, float duration)
        {
            const float rate = 7.5f / std::max(seconds, 1e-3f);
            lead = target + (lead - target) * std::exp(-rate * duration);
            spring(value, speed, lead, rate, duration);
        }

        /// Where `follow` is measured from: the shoulder, ahead and back with the animation's own swing of the arm. Its
        /// height is the usual one, so a hand that slides on a wall doesn't go up and down on it with every step.
        osg::Vec3f followedFrom(const HandIk::Arm& animated, const HandTarget& target, float level)
        {
            const osg::Vec3f& shoulder = animated.mShoulder;
            return osg::Vec3f(shoulder.x(), shoulder.y() + (animated.mWrist.y() - shoulder.y()) * target.mSwing, level);
        }

        osg::Quat fingerTurn(const HandIkController::Finger& finger, float degrees)
        {
            return osg::Quat(degrees * HandIk::sDegree * sDigitCurl[finger.mDigit] * sJointCurl[finger.mJoint],
                osg::Vec3f(0.f, 0.f, 1.f));
        }

        /// The hinge as an angle about the arm's line, so it can be eased from one shape's to another's.
        float swivelBetween(const osg::Vec3f& shoulder, const HandIk::Shape& from, const HandIk::Shape& to)
        {
            const osg::Vec3f line = HandIk::normalized(to.mWrist - shoulder);
            osg::Quat carry;
            carry.makeRotate(HandIk::normalized(from.mWrist - shoulder), line);
            return HandIk::angleAbout(line, to.mHinge, carry * from.mHinge);
        }
    }

    void HandIkBones::write(osg::MatrixTransform& node, const osg::Matrix& matrix)
    {
        mBones.push_back({ &node, node.getMatrix() });
        node.setMatrix(matrix);
    }

    void HandIkBones::restore()
    {
        for (Bone& bone : mBones)
            bone.mNode->setMatrix(bone.mAnimated);
        mBones.clear();
    }

    HandIkController::HandIkController(osg::Group* modelRoot, osg::MatrixTransform* eyes,
        std::shared_ptr<HandIkState> state, std::shared_ptr<HandIkBones> bones, std::array<Arm, 2> arms,
        std::string actor)
        : mModelRoot(modelRoot)
        , mEyes(eyes)
        , mState(std::move(state))
        , mBones(std::move(bones))
        , mArms(std::move(arms))
        , mActor(std::move(actor))
    {
    }

    void HandIkController::operator()(osg::Node* node, osg::NodeVisitor* nv)
    {
        mBones->restore();
        traverse(node, nv);

        if (!mModelRoot.valid() || (!mState->mHands[0].mTarget && !mState->mHands[1].mTarget))
            return;
        const auto paths = mModelRoot->getParentalNodePaths();
        if (paths.empty())
            return;
        Frame frame;
        frame.mTime = nv->getFrameStamp() ? nv->getFrameStamp()->getSimulationTime() : 0.0;
        frame.mSceneRoot = paths[0].front();
        frame.mToWorld = osg::computeLocalToWorld(paths[0]);
        frame.mToModel = osg::Matrix::inverse(frame.mToWorld);
        for (std::size_t side = 0; side < mArms.size(); ++side)
            solve(side, frame);
    }

    std::optional<osg::Matrix> HandIkController::frameToModel(
        const HandTarget& target, std::size_t side, const Frame& frame)
    {
        if (target.mFrame == HandTarget::Frame::World)
            return frame.mToModel;
        if (target.mFrame == HandTarget::Frame::Actor)
        {
            // like any object's, in units of the world: the race's height and weight are not in it
            const osg::Vec3d scale = frame.mToWorld.getScale();
            return osg::Matrix::scale(1.0 / scale.x(), 1.0 / scale.y(), 1.0 / scale.z());
        }
        if (target.mFrame == HandTarget::Frame::ActorBone)
        {
            osg::observer_ptr<osg::MatrixTransform>& bone = mFrameBones[side];
            if (mFrameBoneNames[side] != target.mBone || !bone.valid())
            {
                SceneUtil::FindByNameVisitor find(target.mBone);
                mModelRoot->accept(find);
                mFrameBoneNames[side] = target.mBone;
                bone = dynamic_cast<osg::MatrixTransform*>(find.mFoundNode);
            }
            if (!bone.valid())
                return std::nullopt;
            return FootIkController::modelMatrix(bone.get(), mModelRoot.get());
        }

        osg::ref_ptr<const osg::Node> node;
        if (!target.mNode.lock(node))
            return std::nullopt;
        const auto paths = node->getParentalNodePaths();
        // taken out of the world: picked up, unloaded
        if (paths.empty() || paths[0].front() != frame.mSceneRoot)
            return std::nullopt;
        osg::Matrix toWorld = osg::computeLocalToWorld(paths[0]);
        const osg::Vec3d scale = toWorld.getScale();
        if (target.mFrame == HandTarget::Frame::Object && scale.x() > 0.0 && scale.y() > 0.0 && scale.z() > 0.0)
            toWorld.preMultScale(osg::Vec3d(1.0 / scale.x(), 1.0 / scale.y(), 1.0 / scale.z()));
        return toWorld * frame.mToModel;
    }

    void HandIkController::pin(HandTarget& target, std::size_t side, const Frame& frame)
    {
        const std::optional<osg::Matrix> toModel = frameToModel(target, side, frame);
        if (!toModel)
            return;
        const osg::Matrix toFrame = frame.mToModel * osg::Matrix::inverse(*toModel);
        target.mPosition = target.mPosition * toFrame;
        if (target.mTo)
            target.mTo = *target.mTo * toFrame;
        if (target.mNormal)
            target.mNormal = osg::Matrix::transform3x3(*target.mNormal, toFrame);
        if (target.mPalm)
            target.mPalm = osg::Matrix::transform3x3(*target.mPalm, toFrame);
        if (target.mFingers)
            target.mFingers = osg::Matrix::transform3x3(*target.mFingers, toFrame);
        target.mPin = false;
    }

    std::optional<osg::Vec3f> HandIkController::fingertips(const HandTarget& target, const Arm& arm) const
    {
        // the pad of the middle finger (of the second finger group, on a hand with two)
        osg::Vec3f pad(1.f, 0.6f, 0.f);
        bool found = false;
        for (auto finger = arm.mFingers.rbegin(); finger != arm.mFingers.rend(); ++finger)
        {
            if (finger->mDigit != 2)
                continue;
            const osg::Matrix joint = finger->mNode->getMatrix();
            if (target.mCurl)
                pad = fingerTurn(*finger, *target.mCurl) * pad + joint.getTrans();
            else
                pad = pad * joint;
            found = true;
        }
        return found ? std::optional(pad) : std::nullopt;
    }

    osg::Vec3f HandIkController::touchingPart(const HandTarget& target, const Arm& arm) const
    {
        const osg::Vec3f palm(4.f, 1.2f, 0.f);
        if (target.mTouch == HandTarget::Touch::Wrist)
            return osg::Vec3f();
        if (target.mTouch == HandTarget::Touch::Grip)
            return osg::Vec3f(7.5f, 2.6f, 0.f);
        return target.mTouch == HandTarget::Touch::Fingers ? fingertips(target, arm).value_or(palm) : palm;
    }

    std::optional<HandIkController::Wanted> HandIkController::inModel(
        const HandTarget& target, std::size_t side, const osg::Vec3f& shoulder, const Frame& frame)
    {
        const std::optional<osg::Matrix> toModel = frameToModel(target, side, frame);
        if (!toModel)
            return std::nullopt;
        const auto direction = [&](const std::optional<osg::Vec3f>& vector) -> std::optional<osg::Vec3f> {
            if (!vector)
                return std::nullopt;
            return HandIk::normalized(osg::Matrix::transform3x3(*vector, *toModel));
        };
        Wanted wanted;
        wanted.mToModel = *toModel;
        HandIk::Target& result = wanted.mTarget;
        result.mPosition = target.mPosition * *toModel;
        result.mNormal = direction(target.mNormal);
        result.mPalm = direction(target.mPalm);
        result.mFingers = direction(target.mFingers);
        result.mElbow = target.mElbow;
        result.mTouch = touchingPart(target, mArms[side]);
        if (target.mTouch == HandTarget::Touch::Palm)
            result.mFingertips = fingertips(target, mArms[side]);
        result.mTurn = target.mTurn;
        if (target.mToward && mEyes)
            result.mEye = FootIkController::modelMatrix(mEyes.get(), mModelRoot.get()).getTrans();

        const osg::Vec3f follow = shoulder + target.mFollow.value_or(osg::Vec3f(side == 0 ? -9.f : 9.f, 12.f, 0.f));
        if (target.mTo)
        {
            const osg::Vec3f line = *target.mTo * *toModel - result.mPosition;
            osg::Vec3f level(line.x(), line.y(), 0.f); // on a sloping rail, the place under the point
            if (level.length2() < 0.1f * line.length2())
                level = line; // a pole
            const float along = level * (follow - result.mPosition) / std::max(level.length2(), 1e-3f);
            const float nearest = line * (shoulder - result.mPosition) / std::max(line.length2(), 1e-3f);
            result.mNearest = result.mPosition + line * std::clamp(nearest, 0.f, 1.f);
            result.mPosition += line * std::clamp(along, 0.f, 1.f);
        }
        else if (target.mFollow && result.mNormal)
        {
            const float above = (follow - result.mPosition) * *result.mNormal;
            wanted.mMet = !target.mMeets || above <= 0.f;
            if (wanted.mMet)
                result.mNearest = shoulder - *result.mNormal * ((shoulder - result.mPosition) * *result.mNormal);
            result.mPosition = wanted.mMet ? follow - *result.mNormal * above : follow;
        }
        return wanted;
    }

    void HandIkController::plant(HandIkState::Hand& hand, Wanted& wanted, const Frame& frame) const
    {
        const HandTarget& target = *hand.mTarget;
        osg::Vec3f& point = wanted.mTarget.mPosition;
        if (frame.mLeads && hand.mWeight < 0.01f)
            hand.mPlanted.reset();
        if (hand.mPlanted)
        {
            const osg::Vec3f planted = *hand.mPlanted * wanted.mToModel;
            if (!frame.mLeads || hand.mReleased || (point - planted).length2() < target.mStick * target.mStick)
            {
                point = planted;
                wanted.mTarget.mNearest.reset();
                return;
            }
            // the step sets out from where the hand is
            hand.mOffset += planted - point;
            hand.mOffsetLead = hand.mOffset;
            hand.mPlanted.reset();
        }
        else if (frame.mLeads && target.mStick > 0.f && wanted.mMet && hand.mWeight > 0.9f
            && hand.mOffset.length2() < 2.f)
            hand.mPlanted = point * osg::Matrix::inverse(wanted.mToModel);
    }

    HandIk::Shape HandIkController::advance(HandIkState::Hand& hand, std::size_t side, const osg::Vec3f& collar,
        const HandIk::Arm& animated, const HandIk::Shape& from, const Frame& frame)
    {
        const Arm& arm = mArms[side];
        const HandTarget& target = *hand.mTarget;
        const osg::Vec3f x(1.f, 0.f, 0.f);

        if (frame.mLeads)
        {
            const float share = hand.mWeight < 0.01f ? 1.f : 1.f - std::exp(-frame.mDuration / 0.6f);
            hand.mLevel += (animated.mShoulder.z() - hand.mLevel) * share;
        }

        // where the last target would have the hand now
        std::optional<Wanted> previous;
        if (hand.mPrevious && frame.mLeads)
        {
            previous = inModel(*hand.mPrevious, side, followedFrom(animated, *hand.mPrevious, hand.mLevel), frame);
            if (previous && hand.mPlanted)
            {
                previous->mTarget.mPosition = *hand.mPlanted * previous->mToModel;
                previous->mTarget.mNearest.reset();
            }
            hand.mPlanted.reset();
        }

        std::optional<Wanted> wanted = inModel(target, side, followedFrom(animated, target, hand.mLevel), frame);
        if (wanted)
        {
            plant(hand, *wanted, frame);
            if (frame.mLeads)
            {
                osg::Vec3f way = wanted->mTarget.mPosition - animated.mShoulder;
                const float length
                    = (animated.mElbow - animated.mShoulder).length() + (animated.mWrist - animated.mElbow).length();
                const float stretch = (way.normalize() - wanted->mTarget.mTouch.length()) / length;
                const osg::Vec3f shrug = HandIk::shrug(collar, way, stretch);
                if (hand.mAimed && hand.mWeight >= 0.01f)
                    spring(
                        hand.mShrug, hand.mShrugSpeed, shrug, 7.5f / std::max(target.mSeconds, 1e-3f), frame.mDuration);
                else
                    hand.mShrug = shrug;
            }
        }
        const HandIk::Arm carried = HandIk::moved(animated, HandIk::turnOf(hand.mShrug) * collar - collar);
        const osg::Vec3f shoulder = carried.mShoulder;
        std::optional<HandIk::Goal> goal;
        if (wanted)
            goal = HandIk::aim(carried, from, wanted->mTarget);
        // A target gone from the world, or carried off at once (a teleport), leaves the hand where it was
        if (goal && hand.mAimed && hand.mWeight >= 0.01f && !hand.mPrevious
            && (goal->mShape.mWrist + hand.mOffset - hand.mGoal.mWrist).length2() > 40.f * 40.f)
            goal.reset();
        if (!goal && !hand.mAimed)
            return from;

        const auto eased = [&](HandIk::Shape shape) {
            const osg::Vec3f line = HandIk::normalized(shape.mWrist - shoulder);
            shape.mHinge = osg::Quat(hand.mSwivelOffset * hand.mTurnLeft, line) * shape.mHinge;
            shape.mForearmRoll += hand.mRollOffset * hand.mTurnLeft;
            shape.mHand = HandIk::shortestSlerp(hand.mTurnLeft, osg::Quat(), hand.mHandOffset) * shape.mHand;
            shape.mWrist += hand.mOffset;
            return shape;
        };
        if (!frame.mLeads)
            return goal ? eased(goal->mShape) : hand.mGoal;

        if (goal)
        {
            const HandIk::Shape& shape = goal->mShape;
            if (!hand.mAimed || hand.mWeight < 0.01f)
            {
                hand.mOffset = hand.mOffsetSpeed = hand.mOffsetLead = osg::Vec3f();
                hand.mTurnLeft = hand.mTurnLeftSpeed = hand.mTurnLead = 0.f;
                hand.mCurl = target.mCurl.value_or(0.f);
                hand.mCurlWeight = target.mCurl ? 1.f : 0.f;
                hand.mCurlSpeed = hand.mCurlWeightSpeed = 0.f;
            }
            else
            {
                // the way left from the last target, seen from this frame: the hand sets out from where it is
                if (hand.mPrevious)
                {
                    osg::Vec3f was = hand.mGoal.mWrist;
                    if (previous)
                    {
                        const osg::Vec3f before
                            = HandIk::aim(carried, from, previous->mTarget).mShape.mWrist + hand.mOffset;
                        if ((before - was).length2() < 40.f * 40.f)
                            was = before;
                    }
                    hand.mOffset = hand.mOffsetLead = was - shape.mWrist;
                }
                // a turn that jumps (a new target, or the wrist passing the point where it turns the other way round)
                // is eased like the place
                const HandIk::Shape last = hand.mGoal;
                const HandIk::Shape now = eased(shape);
                const float swivel = swivelBetween(shoulder, last, now);
                osg::Quat::value_type angle;
                osg::Vec3f axis;
                (last.mHand * now.mHand.inverse()).getRotate(angle, axis);
                if (hand.mPrevious || std::abs(swivel) > 25.f * HandIk::sDegree
                    || std::abs(HandIk::wrapAngle(static_cast<float>(angle))) > 25.f * HandIk::sDegree)
                {
                    hand.mSwivelOffset = swivelBetween(shoulder, last, shape);
                    hand.mRollOffset = HandIk::wrapAngle(last.mForearmRoll - shape.mForearmRoll);
                    hand.mHandOffset = last.mHand * shape.mHand.inverse();
                    hand.mTurnLeft = hand.mTurnLead = 1.f;
                    hand.mTurnLeftSpeed = 0.f;
                }
            }
            hand.mAimed = true;
            hand.mAt = goal->mPlace;
            hand.mStretch = goal->mStretch;

            // within what an arm reaches: not far behind the back nor far across the chest
            const float outward = goal->mDirection.x() * (side == 0 ? -1.f : 1.f);
            const float ahead = goal->mDirection.y();
            const bool reaches = hand.mLetGo
                ? (target.mToward || goal->mStretch < 1.02f) && ahead > -0.6f && outward > -0.6f
                : (target.mToward || goal->mStretch < 1.12f) && ahead > -0.75f && outward > -0.75f;
            hand.mLetGo = !reaches;
        }
        else
            hand.mLetGo = true;
        hand.mPrevious.reset();

        const bool yields = arm.mPriority >= target.mBelow || (!target.mGroup.empty() && arm.mGroup != target.mGroup);
        const float weight = hand.mReleased || hand.mLetGo || yields ? 0.f : target.mWeight;
        const float seconds = arm.mPriority >= target.mBelow ? std::min(0.08f, target.mRelease)
            : weight < hand.mWeight                          ? target.mRelease
                                                             : target.mSeconds;
        reach(hand.mWeight, hand.mWeightSpeed, hand.mWeightLead, weight, seconds, frame.mDuration);
        hand.mWeight = std::clamp(hand.mWeight, 0.f, 1.f);
        reach(hand.mOffset, hand.mOffsetSpeed, hand.mOffsetLead, osg::Vec3f(), target.mSeconds, frame.mDuration);
        reach(hand.mTurnLeft, hand.mTurnLeftSpeed, hand.mTurnLead, 0.f, target.mSeconds, frame.mDuration);
        const float curlRate = 5.8f / std::max(target.mSeconds, 1e-3f);
        spring(hand.mCurlWeight, hand.mCurlWeightSpeed, target.mCurl ? 1.f : 0.f, curlRate, frame.mDuration);
        if (target.mCurl)
            spring(hand.mCurl, hand.mCurlSpeed, *target.mCurl, curlRate, frame.mDuration);

        if (goal)
            hand.mGoal = eased(goal->mShape);

        // off the surface on the way to it, and on the way along it to the next place
        hand.mLift = osg::Vec3f();
        if (wanted && wanted->mTarget.mNormal && target.mTouch != HandTarget::Touch::Wrist)
        {
            const float speed
                = std::abs(hand.mWeightSpeed) * (hand.mGoal.mWrist - from.mWrist).length() + hand.mOffsetSpeed.length();
            hand.mLift = *wanted->mTarget.mNormal * (3.5f * (1.f - std::exp(-0.008f * speed)));
        }
        hand.mTouches = goal && wanted->mMet && !hand.mLetGo && goal->mStretch < 1.02f && hand.mWeight > 0.9f
            && hand.mOffset.length2() < 4.f;
        return hand.mGoal;
    }

    void HandIkController::solve(std::size_t side, Frame frame)
    {
        HandIkState::Hand& hand = mState->mHands[side];
        const Arm& arm = mArms[side];
        if (!hand.mTarget || !arm.mHand)
            return;
        frame.mLeads = frame.mTime != hand.mTime;
        if (frame.mLeads && hand.mTime >= 0.0)
            frame.mDuration = static_cast<float>(std::clamp(frame.mTime - hand.mTime, 0.0, 0.25));
        hand.mTime = frame.mTime;
        if (hand.mTarget->mPin)
            pin(*hand.mTarget, side, frame);

        // Bones between the joints ride as animated: the forearm is solved in the upper arm's frame, the hand in the
        // forearm's, through them
        const osg::Matrix parent = FootIkController::modelMatrix(arm.mUpperArm->getParent(0), mModelRoot.get());
        const osg::Matrix foreLinks = FootIkController::chainMatrix(arm.mForearm->getParent(0), arm.mUpperArm);
        const osg::Matrix handLinks = FootIkController::chainMatrix(arm.mHand->getParent(0), arm.mForearm);
        const osg::Matrix upperArm = arm.mUpperArm->getMatrix() * parent;
        const osg::Matrix forearm = arm.mForearm->getMatrix() * foreLinks * upperArm;
        const osg::Matrix wrist = arm.mHand->getMatrix() * handLinks * forearm;
        const HandIk::Arm animated{ upperArm.getTrans(), forearm.getTrans(), wrist.getTrans(), upperArm.getRotate(),
            forearm.getRotate(), wrist.getRotate(), side == 0 };
        const HandIk::Shape from = HandIk::shapeOf(animated);

        const osg::Vec3f collar = arm.mClavicle ? animated.mShoulder - parent.getTrans() : osg::Vec3f();
        HandIk::Shape to = advance(hand, side, collar, animated, from, frame);
        if (hand.mWeight < 1e-3f)
        {
            if (hand.mReleased)
                hand = HandIkState::Hand();
            return;
        }
        to.mWrist += hand.mLift;
        const osg::Quat shrug = HandIk::turnOf(hand.mShrug * hand.mWeight);
        const HandIk::Arm carried = HandIk::moved(animated, shrug * collar - collar);
        const HandIk::Arm posed = HandIk::build(carried, from, HandIk::mix(carried.mShoulder, from, to, hand.mWeight));

        const auto turned = [](const osg::Matrix& bone, const osg::Quat& turn) {
            return FootIk::rotateAboutOrigin(bone, bone.getRotate().inverse() * turn);
        };
        osg::Matrix newParent = parent;
        if (arm.mClavicle)
        {
            newParent = turned(parent, parent.getRotate() * shrug);
            mBones->write(*arm.mClavicle, newParent * osg::Matrix::inverse(parent) * arm.mClavicle->getMatrix());
        }
        const osg::Matrix newUpperArm = turned(arm.mUpperArm->getMatrix() * newParent, posed.mUpperArm);
        const osg::Matrix newForearm = turned(arm.mForearm->getMatrix() * foreLinks * newUpperArm, posed.mForearm);
        const osg::Matrix newHand = turned(arm.mHand->getMatrix() * handLinks * newForearm, posed.mHand);
        mBones->write(*arm.mUpperArm, newUpperArm * osg::Matrix::inverse(newParent));
        mBones->write(*arm.mForearm, newForearm * osg::Matrix::inverse(foreLinks * newUpperArm));
        mBones->write(*arm.mHand, newHand * osg::Matrix::inverse(handLinks * newForearm));
        poseFingers(hand, arm);
        if (frame.mLeads)
        {
            hand.mToWorld = newHand * frame.mToWorld;
            hand.mPlace = touchingPart(*hand.mTarget, arm) * hand.mToWorld;
        }

        // QA: how near the touching part of the hand is to its target, frame by frame
        static const bool log = std::getenv("OPENMW_HAND_IK_LOG") != nullptr;
        if (log && frame.mLeads)
        {
            const auto wanted = inModel(*hand.mTarget, side, followedFrom(animated, *hand.mTarget, hand.mLevel), frame);
            const osg::Vec3f miss = touchingPart(*hand.mTarget, arm) * newHand - hand.mAt;
            const HandIk::Shape shape = HandIk::shapeOf(posed);
            Log(Debug::Info) << "HandIk " << mActor << (side == 0 ? " left" : " right") << " t " << hand.mTime
                             << " weight " << hand.mWeight << " stretch " << hand.mStretch << " miss " << miss.length()
                             << " above " << (wanted && wanted->mTarget.mNormal ? miss * *wanted->mTarget.mNormal : 0.f)
                             << (hand.mPlanted                    ? " planted"
                                        : wanted && !wanted->mMet ? " waits"
                                                                  : " slides")
                             << " shoulder " << animated.mShoulder.x() << " " << animated.mShoulder.y() << " "
                             << animated.mShoulder.z() << " wrist " << posed.mWrist.x() << " " << posed.mWrist.y()
                             << " " << posed.mWrist.z() << " elbow " << posed.mElbow.x() << " " << posed.mElbow.y()
                             << " " << posed.mElbow.z() << " roll " << shape.mForearmRoll / HandIk::sDegree
                             << " priority " << arm.mPriority << " " << arm.mGroup;
        }
    }

    void HandIkController::poseFingers(const HandIkState::Hand& hand, const Arm& arm)
    {
        const float weight = hand.mWeight * hand.mCurlWeight;
        if (weight < 1e-3f)
            return;
        for (const Finger& finger : arm.mFingers)
        {
            if (finger.mDigit == 0)
                continue; // the thumb keeps the animation's place
            osg::Matrix matrix = finger.mNode->getMatrix();
            matrix.setRotate(HandIk::shortestSlerp(weight, matrix.getRotate(), fingerTurn(finger, hand.mCurl)));
            mBones->write(*finger.mNode, matrix);
        }
    }
}
