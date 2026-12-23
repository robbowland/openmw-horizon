#ifndef OPENMW_MWRENDER_HANDIKSOLVER_H
#define OPENMW_MWRENDER_HANDIKSOLVER_H

#include <osg/Math>
#include <osg/Matrix>
#include <osg/Quat>
#include <osg/Vec3f>

#include <algorithm>
#include <cmath>
#include <optional>

/// Two-bone arm IK for a hand that must meet something in the world. All positions and turns are in the actor's model
/// space (x right, y ahead, z up); quaternions compose as OSG's do, the left one first.
///
/// The bones, alike on every NPC skeleton: upper arm, forearm and hand run along their +x; the elbow is a hinge that
/// bends by a negative turn about the upper arm's z; the palm faces the hand's +y. At rest the hand is turned a quarter
/// about the forearm, its palm to the thigh.
namespace MWRender::HandIk
{
    constexpr float sDegree = 0.0174532925f;

    /// One arm as the animation posed it.
    struct Arm
    {
        osg::Vec3f mShoulder;
        osg::Vec3f mElbow;
        osg::Vec3f mWrist;
        osg::Quat mUpperArm; // the bones' axes in model space
        osg::Quat mForearm;
        osg::Quat mHand;
        bool mLeft = true;
    };

    /// The same arm in the terms a reach is solved and eased in: between two of these the hand's path stays straight
    /// and the elbow stays a hinge.
    struct Shape
    {
        osg::Vec3f mWrist;
        osg::Vec3f mHinge; // the elbow's axis, across the plane of the arm
        float mUpperArmRoll = 0.f; // the bones' turns about their own length, from that axis
        float mForearmRoll = 0.f;
        osg::Quat mHand; // in the forearm's frame
    };

    struct Target
    {
        osg::Vec3f mPosition; // where the touching part of the hand goes
        osg::Vec3f mTouch; // that part, in the hand's frame
        std::optional<osg::Vec3f> mFingertips; // where a wrist can't lay the palm flat, these stay out of the surface
        std::optional<osg::Vec3f> mNormal; // out of the surface: the palm lies against it
        std::optional<osg::Vec3f> mPalm; // or faces this way, only its touching part on the surface
        std::optional<osg::Vec3f> mFingers; // where the fingers point; by default on from the forearm, and up a wall
        std::optional<osg::Vec3f> mElbow; // where the elbow points; by default down and a little out
        float mTurn = 1.f; // how much of the surface's wrist turn is taken
        std::optional<osg::Vec3f> mNearest; // out of reach, the hand slides towards here, on the same surface
        std::optional<osg::Vec3f> mEye; // or goes for the target along the line of sight from here
    };

    struct Goal
    {
        Shape mShape;
        osg::Vec3f mPlace; // of the touching part: the target's position, or how far towards it the hand slides
        osg::Vec3f mDirection; // from the shoulder to where the wrist should be
        float mStretch = 0.f; // that distance over the arm's length
    };

    /// The part of `v` across the unit vector `along`.
    inline osg::Vec3f across(const osg::Vec3f& v, const osg::Vec3f& along)
    {
        return v - along * (v * along);
    }

    inline osg::Vec3f normalized(osg::Vec3f v)
    {
        v.normalize();
        return v;
    }

    inline float smoothstep(float from, float to, float value)
    {
        const float t = std::clamp((value - from) / (to - from), 0.f, 1.f);
        return t * t * (3.f - 2.f * t);
    }

    inline float wrapAngle(float angle)
    {
        return std::remainder(angle, static_cast<float>(2.0 * osg::PI));
    }

    /// Unchanged up to 80% of the limit, then easing towards it and never past it.
    inline float easeLimit(float value, float limit)
    {
        const float knee = 0.8f * limit;
        const float over = std::abs(value) - knee;
        if (over <= 0.f)
            return value;
        const float room = limit - knee;
        return std::copysign(knee + room * (1.f - std::exp(-over / room)), value);
    }

    /// ozz-animation's softened reach (IKTwoBoneJob, MIT, Guillaume Blanc): past `straight` the distance eases towards
    /// `full` and never reaches it, so an elbow neither locks nor snaps out of a straight arm.
    inline float easeReach(float distance, float straight, float full)
    {
        if (distance <= straight)
            return distance;
        const float easing = full - straight;
        const float ratio = 81.f / std::pow((distance - straight) / easing + 3.f, 4.f);
        return full - easing * ratio;
    }

    /// The furthest point on the way `from` one `to` the other that is within `reach` of the origin, or the nearest to
    /// it: seen from the eye, a hand there covers what is out of its reach.
    inline osg::Vec3f furthestWithin(float reach, const osg::Vec3f& from, const osg::Vec3f& to)
    {
        const osg::Vec3f line = to - from;
        const float a = line.length2();
        const float b = from * line;
        const float root = b * b - a * (from.length2() - reach * reach);
        return from + line * std::clamp((std::sqrt(std::max(root, 0.f)) - b) / std::max(a, 1e-3f), 0.f, 1.f);
    }

    /// Signed turn about the unit vector `axis` that takes `from` to `to`.
    inline float angleAbout(const osg::Vec3f& axis, const osg::Vec3f& from, const osg::Vec3f& to)
    {
        return std::atan2((from ^ to) * axis, across(from, axis) * across(to, axis));
    }

    /// The turn that takes +x to the unit vector `x` and +z as near `z` as a right angle allows.
    inline osg::Quat axes(const osg::Vec3f& x, const osg::Vec3f& z)
    {
        const osg::Vec3f up = normalized(across(z, x));
        const osg::Vec3f y = up ^ x;
        return osg::Matrix(x.x(), x.y(), x.z(), 0, y.x(), y.y(), y.z(), 0, up.x(), up.y(), up.z(), 0, 0, 0, 0, 1)
            .getRotate();
    }

    inline osg::Quat shortestSlerp(float t, const osg::Quat& from, osg::Quat to)
    {
        if (from.asVec4() * to.asVec4() < 0.0)
            to = osg::Quat(-to.asVec4());
        osg::Quat result;
        result.slerp(t, from, to);
        return result;
    }

    inline Shape shapeOf(const Arm& arm)
    {
        const osg::Vec3f upper = normalized(arm.mElbow - arm.mShoulder);
        const osg::Vec3f fore = normalized(arm.mWrist - arm.mElbow);
        const osg::Vec3f line = normalized(arm.mWrist - arm.mShoulder);
        const osg::Vec3f z(0.f, 0.f, 1.f);
        Shape shape;
        shape.mWrist = arm.mWrist;
        // the plane of the arm where it is bent, the bone's own hinge where it is straight
        shape.mHinge = normalized(across(arm.mUpperArm * z * 0.15f - (upper ^ fore), line));
        shape.mUpperArmRoll = angleAbout(upper, shape.mHinge, arm.mUpperArm * z);
        shape.mForearmRoll = angleAbout(fore, shape.mHinge, arm.mForearm * z);
        shape.mHand = arm.mHand * arm.mForearm.inverse();
        return shape;
    }

    /// Where the elbow is with the wrist at `wrist` and the elbow's axis along `hinge`.
    inline osg::Vec3f placeElbow(
        const osg::Vec3f& shoulder, const osg::Vec3f& wrist, const osg::Vec3f& hinge, float upper, float lower)
    {
        osg::Vec3f line = wrist - shoulder;
        const float distance = line.normalize();
        const float cosine
            = std::clamp((upper * upper + distance * distance - lower * lower) / (2.f * upper * distance), -1.f, 1.f);
        return shoulder + line * (upper * cosine)
            + (normalized(across(hinge, line)) ^ line) * (upper * std::sqrt(1.f - cosine * cosine));
    }

    /// Poses the arm in a shape, given the shape it had.
    inline Arm build(const Arm& arm, const Shape& from, const Shape& to)
    {
        const osg::Vec3f x(1.f, 0.f, 0.f);
        Arm result = arm;
        result.mWrist = to.mWrist;
        result.mElbow = placeElbow(arm.mShoulder, to.mWrist, to.mHinge, (arm.mElbow - arm.mShoulder).length(),
            (arm.mWrist - arm.mElbow).length());
        const auto turned = [&](const osg::Quat& bone, const osg::Vec3f& was, const osg::Vec3f& is, float roll) {
            return bone * axes(normalized(was), from.mHinge).inverse() * osg::Quat(roll, x)
                * axes(normalized(is), to.mHinge);
        };
        result.mUpperArm = turned(arm.mUpperArm, arm.mElbow - arm.mShoulder, result.mElbow - arm.mShoulder,
            to.mUpperArmRoll - from.mUpperArmRoll);
        result.mForearm = turned(
            arm.mForearm, arm.mWrist - arm.mElbow, result.mWrist - result.mElbow, to.mForearmRoll - from.mForearmRoll);
        result.mHand = to.mHand * result.mForearm;
        return result;
    }

    /// Between two shapes of one arm: the wrist on a straight line, the elbow swinging round the arm's line.
    inline Shape mix(const osg::Vec3f& shoulder, const Shape& from, const Shape& to, float weight)
    {
        Shape shape;
        shape.mWrist = from.mWrist + (to.mWrist - from.mWrist) * weight;
        const osg::Vec3f line = normalized(shape.mWrist - shoulder);
        const auto carried = [&](const Shape& other) {
            osg::Quat turn;
            turn.makeRotate(normalized(other.mWrist - shoulder), line);
            return normalized(across(turn * other.mHinge, line));
        };
        const osg::Vec3f hinge = carried(from);
        shape.mHinge = osg::Quat(angleAbout(line, hinge, carried(to)) * weight, line) * hinge;
        shape.mUpperArmRoll = from.mUpperArmRoll + wrapAngle(to.mUpperArmRoll - from.mUpperArmRoll) * weight;
        shape.mForearmRoll = from.mForearmRoll + wrapAngle(to.mForearmRoll - from.mForearmRoll) * weight;
        shape.mHand = shortestSlerp(weight, from.mHand, to.mHand);
        return shape;
    }

    /// Which way the elbow points, across the unit vector `line` from shoulder to wrist: near the animation's own place
    /// the animation's way, further off as an elbow hangs from a reaching arm; and towards the line of the hand, which
    /// spares the wrist.
    inline osg::Vec3f elbowDirection(
        const Arm& arm, const Shape& animated, const Target& target, const osg::Vec3f& line, const osg::Vec3f& fingers)
    {
        const osg::Vec3f was = normalized(arm.mWrist - arm.mShoulder);
        osg::Quat carry;
        carry.makeRotate(was, line);
        osg::Vec3f direction = across(carry * (animated.mHinge ^ was), line);
        float spare = 1.2f * target.mTurn;
        if (target.mElbow)
        {
            direction = normalized(across(*target.mElbow, line));
            spare *= 0.3f;
        }
        else
        {
            const osg::Vec3f hanging = across(osg::Vec3f(arm.mLeft ? -0.45f : 0.45f, -0.3f, -1.f), line);
            const float away = 1.f - smoothstep(0.5f, 0.94f, was * line); // 20 to 60 degrees
            direction = direction * (1.f - away) + hanging / std::max(hanging.length(), 0.3f) * away;
        }
        if (target.mNormal)
            direction -= across(fingers, line) * spare;
        return normalized(direction);
    }

    /// How a far reach takes the shoulder along: the collarbone's turn, its axis times its angle, from its own line
    /// `collar` towards the unit vector `direction`. A shoulder comes forward and up; it hardly drops.
    inline osg::Vec3f shrug(const osg::Vec3f& collar, osg::Vec3f direction, float stretch)
    {
        if (direction.z() < 0.f)
            direction.z() *= 0.4f;
        return (normalized(collar) ^ direction) * (24.f * sDegree * smoothstep(0.7f, 1.05f, stretch));
    }

    /// The turn that `shrug` gives.
    inline osg::Quat turnOf(const osg::Vec3f& shrug)
    {
        const float angle = shrug.length();
        return angle > 1e-5f ? osg::Quat(angle, shrug / angle) : osg::Quat();
    }

    inline Arm moved(Arm arm, const osg::Vec3f& by)
    {
        arm.mShoulder += by;
        arm.mElbow += by;
        arm.mWrist += by;
        return arm;
    }

    /// The arm's shape with the touching part of the hand on the target, within what a shoulder, elbow and wrist do.
    /// The hand's place depends on its turn and its turn on the forearm, so they are settled in rounds.
    inline Goal aim(const Arm& arm, const Shape& animated, const Target& target)
    {
        const osg::Vec3f x(1.f, 0.f, 0.f);
        const osg::Vec3f up(0.f, 0.f, 1.f);
        const float upper = (arm.mElbow - arm.mShoulder).length();
        const float lower = (arm.mWrist - arm.mElbow).length();
        const float length = upper + lower;
        const float folded // the elbow bent 145 degrees
            = std::sqrt(upper * upper + lower * lower - 2.f * upper * lower * std::cos(35.f * sDegree));
        const osg::Quat neutral((arm.mLeft ? -90.f : 90.f) * sDegree, x);

        Goal goal;
        goal.mShape = animated;
        osg::Quat hand = arm.mHand;
        float swivel = 0.f;
        for (int round = 0; round < 6; ++round)
        {
            const osg::Vec3f wristFrom = arm.mShoulder + hand * target.mTouch;
            goal.mPlace = target.mPosition;
            if (target.mNearest)
                goal.mPlace = wristFrom
                    + furthestWithin(0.95f * length, *target.mNearest - wristFrom, target.mPosition - wristFrom);
            goal.mDirection = goal.mPlace - wristFrom;
            if (target.mNormal && target.mFingertips)
                goal.mDirection
                    += *target.mNormal * std::max(hand * (target.mTouch - *target.mFingertips) * *target.mNormal, 0.f);
            goal.mStretch = goal.mDirection.length() / length;
            if (target.mEye && goal.mStretch > 0.95f)
                goal.mDirection = furthestWithin(length * (0.85f + 0.1f * std::exp((0.95f - goal.mStretch) / 0.3f)),
                    *target.mEye - wristFrom, goal.mDirection);
            const float distance
                = std::max(easeReach(goal.mDirection.normalize(), 0.95f * length, 0.999f * length), folded);
            goal.mShape.mWrist = arm.mShoulder + goal.mDirection * distance;

            const osg::Vec3f elbow
                = osg::Quat(swivel, goal.mDirection) * elbowDirection(arm, animated, target, goal.mDirection, hand * x);
            goal.mShape.mHinge = goal.mDirection ^ elbow;
            const osg::Vec3f forearm = normalized(
                goal.mShape.mWrist - placeElbow(arm.mShoulder, goal.mShape.mWrist, goal.mShape.mHinge, upper, lower));
            const osg::Quat straight = axes(forearm, goal.mShape.mHinge);

            if (target.mNormal && target.mTurn > 0.f)
            {
                const osg::Vec3f palmFaces = target.mPalm.value_or(*target.mNormal * -1.f);
                osg::Vec3f fingers = across(target.mFingers ? *target.mFingers : forearm + up * 0.5f, palmFaces);
                if (fingers.normalize() < 1e-3f)
                    fingers = normalized(across(elbow * -1.f, palmFaces));
                const osg::Quat surface = axes(fingers, fingers ^ palmFaces);

                // the wrist's bend (side to side, and to the palm or the back) and the twist about the forearm
                const osg::Quat bend = surface * straight.inverse() * neutral.inverse();
                const float twist = wrapAngle(2.f * static_cast<float>(std::atan2(bend.x(), bend.w())));
                osg::Quat swing = bend * osg::Quat(-twist, x);
                osg::Quat::value_type angle;
                osg::Vec3f axis;
                swing.getRotate(angle, axis);
                const float turned = wrapAngle(static_cast<float>(angle));
                const float side = easeLimit(turned * axis.y(), 28.f * sDegree);
                const float bent = turned * axis.z();
                const float palm = easeLimit(bent, (bent < 0.f ? 78.f : 65.f) * sDegree);
                const osg::Vec3f limited(0.f, side, palm);
                swing = osg::Quat(limited.length(), limited.length() > 1e-4f ? normalized(limited) : up);

                // a twist past the wrist's ease is shared: the elbow swings out, the forearm rolls (it has no twist
                // bones, so not far), the hand takes the rest
                const float roll = easeLimit(0.4f * twist, 25.f * sDegree);
                goal.mShape.mUpperArmRoll = animated.mUpperArmRoll * (1.f - target.mTurn);
                goal.mShape.mForearmRoll = animated.mForearmRoll * (1.f - target.mTurn) + roll * target.mTurn;
                goal.mShape.mHand = shortestSlerp(target.mTurn, animated.mHand,
                    swing * osg::Quat(easeLimit(twist - roll, 50.f * sDegree), x) * neutral);
                swivel = std::clamp(0.35f * (twist + swivel), -35.f * sDegree, 35.f * sDegree) * target.mTurn;
            }
            hand = goal.mShape.mHand * osg::Quat(goal.mShape.mForearmRoll, x) * straight;
        }
        return goal;
    }
}

#endif
