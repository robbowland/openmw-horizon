#ifndef OPENMW_MWRENDER_LIMPBODY_H
#define OPENMW_MWRENDER_LIMPBODY_H

#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <vector>

#include <osg/Matrix>
#include <osg/Quat>
#include <osg/Vec3f>

namespace MWRender
{
    /// How a body whose muscles let go falls and comes to rest: a weight at every joint, rods between them, after
    /// T. Jakobsen, "Advanced Character Physics" (2001). A clip goes on underneath. Each joint bends only so far from
    /// the clip's pose, so a body never folds in a way its animator would not have drawn, whatever its skeleton. World
    /// space, game units.
    class LimpBody
    {
    public:
        static constexpr std::size_t sNone = std::numeric_limits<std::size_t>::max();

        struct Joint
        {
            std::size_t mParent = sNone; // comes before this one
            float mGirth = 5.f; // from the bone to the skin
            float mBend = 0.6f; // how far the bone may turn from the clip's pose against its parent; radians
            bool mHinge = false; // a knee or an elbow: turns about its own z axis, and never past straight
        };

        struct Ground
        {
            osg::Vec3f mPlace;
            osg::Vec3f mNormal;
        };
        /// What something that goes from one place to the other runs into.
        using FindGround = std::function<std::optional<Ground>(const osg::Vec3f& from, const osg::Vec3f& to)>;

        LimpBody(std::vector<Joint> joints, FindGround findGround);

        /// The clip's pose of this frame. Until let go, the body follows it.
        void follow(std::span<const osg::Matrix> pose, float seconds);

        /// The muscles give way over `seconds`.
        void letGo(float seconds);
        bool isLimp() const { return mLimp; }

        /// The struck place starts to move with this velocity; the rest of the body is dragged along by its rods.
        void push(const osg::Vec3f& velocity, const osg::Vec3f& at);

        void fall(float seconds);
        /// Falls until it lies still, at once.
        void settle();
        bool isAtRest() const { return mStill >= 0.5f; }

        const osg::Vec3f& getPlace(std::size_t joint) const { return mWeights[joint].mPlace; }
        /// How the bone of this joint has turned from the clip's pose.
        const osg::Quat& getTurn(std::size_t joint) const { return mWeights[joint].mTurn; }

    private:
        struct Weight
        {
            osg::Vec3f mPlace;
            osg::Vec3f mBefore; // a step ago
            osg::Quat mTurn; // of its bone, from the clip's pose
            std::optional<Ground> mFloor;
            std::optional<Ground> mWall;
        };

        struct Rod
        {
            std::size_t mFrom;
            std::size_t mTo;
            float mLength;
        };

        void step(float seconds);
        void feelGround();
        void keepLengths();
        void bend(float tone);
        void twist(std::size_t joint, const osg::Quat& turn);
        // A joint and those that hang from it move as one lump: the middle of its weight, how far a given spin turns it
        // (the inverse of its inertia), and turning it.
        osg::Vec3f getMiddle(std::size_t joint) const;
        osg::Matrix getLooseness(std::size_t joint) const;
        void rotateLump(std::size_t joint, const osg::Vec3f& turn);
        void turnBones();
        void stayAbove(std::vector<float>& pressed);
        void rub(std::span<const float> pressed);
        osg::Quat getCarried(std::size_t joint) const;
        void move(std::size_t joint, std::size_t against, const osg::Vec3f& change);

        std::vector<Joint> mJoints;
        std::vector<std::vector<std::size_t>> mChildren;
        FindGround mFindGround;
        std::vector<osg::Matrix> mPose; // the clip's
        std::vector<Weight> mWeights;
        std::vector<Rod> mRods;
        float mLastStep = 0.f; // seconds
        float mTone = 1.f; // of the muscles: 1 holds the clip's pose, 0 lets go
        float mGiveWay = 0.f; // of the tone, a second
        float mAge = 0.f;
        float mStill = 0.f; // seconds it has lain still
        bool mLimp = false;
    };
}

#endif
