#ifndef OPENMW_MWRENDER_LIMPBODY_H
#define OPENMW_MWRENDER_LIMPBODY_H

#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <span>
#include <utility>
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
            // radians the bone may turn from the clip's pose against its parent, half as far about its own length
            float mBend = 0.6f;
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

        /// The whole body goes on with this velocity, on top of its own.
        void carry(const osg::Vec3f& velocity);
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
        struct Contact
        {
            Ground mGround;
            float mSunk = 0.f; // how deep in it the flesh was when they met, less what has come out since
        };

        struct Weight
        {
            osg::Vec3f mPlace;
            osg::Vec3f mBefore; // a step ago
            osg::Vec3f mSpeed; // in the clip, over its last frame
            float mGiven = 0.f; // how far the joint may turn, but for its own axis; radians
            float mFolded = 0.f; // and a hinge about it, in from the clip's pose
            float mAbout = 0.f; // how far it had turned about its own axis after the last step; radians
            float mAside = 0.f; // and otherwise
            osg::Quat mTurn; // of its bone, from the clip's pose
            std::optional<Contact> mFloor;
            std::optional<Contact> mWall;
        };

        /// What moves as one: the middle of its weight, how far a given spin turns it (the inverse of its inertia), and
        /// turning it.
        struct Lump
        {
            std::vector<std::size_t> mBones;
            std::vector<std::size_t> mPlaces;
        };

        struct Rod
        {
            std::size_t mFrom;
            std::size_t mTo;
            float mLength;
        };

        void step(float seconds);
        osg::Vec3f getDrift() const;
        float getSwing() const;
        float getHeight() const;
        void calm(float most);
        void giveWay();
        std::pair<float, float> getRange(std::size_t joint) const;
        osg::Quat getBent(std::size_t joint) const;
        osg::Vec3f getAxis(std::size_t joint) const;
        std::pair<float, osg::Quat> split(std::size_t joint, const osg::Quat& bent) const;
        void feelGround();
        void meet(std::size_t joint, std::optional<Contact>& contact, const std::optional<Ground>& ground) const;
        void keepLengths();
        void bend(float tone);
        void twist(const Lump& lump, const Lump& against, const osg::Quat& turn);
        osg::Vec3f getMiddle(const Lump& lump) const;
        osg::Matrix getLooseness(const Lump& lump) const;
        void rotateLump(const Lump& lump, const osg::Vec3f& turn);
        bool isHeldByHinge(std::size_t joint) const;
        bool isLoose(std::size_t joint) const;
        void turnBones();
        float getDepth(std::size_t joint, const Ground& ground, const osg::Vec3f& place) const;
        void stayAbove(std::vector<float>& pressed);
        void rub(std::span<const float> pressed);
        osg::Quat getCarried(std::size_t joint) const;
        void move(std::size_t joint, std::size_t against, const osg::Vec3f& change);

        std::vector<Joint> mJoints;
        std::vector<std::vector<std::size_t>> mChildren;
        std::vector<Lump> mLumps; // of each joint: its bone, and those that hang from it
        std::vector<Lump> mStiff; // and with the shin, for a thigh: a knee lets it turn no other way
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
