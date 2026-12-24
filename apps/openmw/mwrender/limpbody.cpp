#include "limpbody.hpp"

#include <algorithm>
#include <cmath>
#include <utility>

#include <components/misc/constants.hpp>

namespace MWRender
{
    namespace
    {
        constexpr float sGravity = Constants::GravityUnits;
        constexpr float sLongestStep = 1.f / 90.f; // seconds
        constexpr int sRounds = 8; // of corrections in a step; each spreads one rod further
        constexpr float sAirDrag = 0.4f; // of the speed, a second
        constexpr float sGrip = 0.9f; // flesh and cloth on earth
        constexpr float sRise = 60.f; // out of the ground; units a second
        constexpr float sFastest = 900.f; // units a second
        constexpr float sStill = 6.f; // slower than this it lies still; units a second
        constexpr float sLongestFall = 6.f; // then it stays as it is; seconds
        constexpr float sShare = 0.5f; // of a joint's excess goes in a round: the next joint wants its own
        constexpr float sStraight = -0.05f; // a knee or an elbow; radians
        constexpr float sFolded = -2.6f;
        constexpr float sSprain = 0.15f; // of a hinge, sideways; radians
        constexpr float sTwist = 0.5f; // of its limit goes about a bone's length
        constexpr float sTorn = 1.5f; // times its limit is as far as weight bends a joint for good
        constexpr float sEase = 6.f; // back to its limit from further; radians a second
        constexpr float sFlesh = 0.4f; // a limb's inertia about its bone, of its weight and girth squared (a ball's)
        constexpr float sSteepestFloor = 0.35f; // the normal's height; steeper is a wall

        float weigh(const LimpBody::Joint& joint)
        {
            return joint.mGirth * joint.mGirth;
        }

        /// Of the turning halves of two matrices.
        osg::Matrix add(osg::Matrix one, const osg::Matrix& other)
        {
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    one(i, j) += other(i, j);
            return one;
        }

        osg::Vec3f clampLength(const osg::Vec3f& vector, float most)
        {
            const float length = vector.length();
            return length > most ? vector * (most / length) : vector;
        }

        float angleOf(const osg::Quat& turn, osg::Vec3f& axis)
        {
            double angle, x, y, z;
            turn.getRotate(angle, x, y, z);
            axis.set(x, y, z);
            if (angle > osg::PI)
            {
                angle = 2 * osg::PI - angle;
                axis = -axis;
            }
            return static_cast<float>(angle);
        }

        /// How much of a turn is about this axis.
        float turnAbout(const osg::Quat& turn, const osg::Vec3f& axis)
        {
            const double about = turn.x() * axis.x() + turn.y() * axis.y() + turn.z() * axis.z();
            return static_cast<float>(std::remainder(2 * std::atan2(about, turn.w()), 2 * osg::PI));
        }

        /// The turn that takes `offsets`, once turned by `start`, closest to `targets` (M. Müller et al., "A Robust
        /// Method to Extract the Rotational Part of Deformations", 2016). A single offset is taken there the short way.
        osg::Quat align(osg::Quat start, std::span<const std::pair<osg::Vec3f, osg::Vec3f>> offsets)
        {
            for (int i = 0; i < 12; ++i)
            {
                osg::Vec3f wrong;
                float along = 1e-6f;
                for (const auto& [offset, target] : offsets)
                {
                    const osg::Vec3f turned = start * offset;
                    wrong += turned ^ target;
                    along += turned * target;
                }
                const osg::Vec3f turn = wrong / (std::abs(along) + 1e-6f);
                const float angle = turn.length();
                if (angle < 1e-4f)
                    break;
                start = start * osg::Quat(std::min(angle, 1.f), turn);
            }
            return start;
        }
    }

    LimpBody::LimpBody(std::vector<Joint> joints, FindGround findGround)
        : mJoints(std::move(joints))
        , mChildren(mJoints.size())
        , mFindGround(std::move(findGround))
        , mWeights(mJoints.size())
    {
        for (std::size_t i = 0; i < mJoints.size(); ++i)
            if (mJoints[i].mParent != sNone)
                mChildren[mJoints[i].mParent].push_back(i);
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            Lump lump{ { i }, { i } };
            lump.mPlaces.insert(lump.mPlaces.end(), mChildren[i].begin(), mChildren[i].end());
            mLumps.push_back(lump);
            for (const std::size_t child : mChildren[i])
            {
                lump.mBones.push_back(child);
                lump.mPlaces.insert(lump.mPlaces.end(), mChildren[child].begin(), mChildren[child].end());
            }
            mStiff.push_back(std::move(lump));
        }
    }

    void LimpBody::follow(std::span<const osg::Matrix> pose, float seconds)
    {
        if (isAtRest())
            return;
        const bool first = mPose.empty();
        mPose.assign(pose.begin(), pose.end());
        if (mLimp || (seconds <= 0.f && !first))
            return;
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            Weight& weight = mWeights[i];
            const osg::Vec3f place = mPose[i].getTrans();
            // A clip that takes over from another can jump in one frame; a limb that moves does so for several.
            const osg::Vec3f speed = first ? osg::Vec3f() : (place - weight.mPlace) / seconds;
            const osg::Vec3f steady = speed.length2() < weight.mSpeed.length2() ? speed : weight.mSpeed;
            weight.mSpeed = speed;
            weight.mPlace = place;
            weight.mBefore = place - steady * seconds;
        }
        mLastStep = seconds;
    }

    void LimpBody::letGo(float seconds)
    {
        if (mLimp || mPose.empty())
            return;
        mLimp = true;
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            mWeights[i].mGiven = mJoints[i].mHinge ? sSprain : mJoints[i].mBend;
            mWeights[i].mFolded = -mJoints[i].mBend;
        }
        mGiveWay = seconds > 0.f ? 1.f / seconds : std::numeric_limits<float>::max();
        // The rods: along the bones, and between all that hang from the same bone, which is as stiff as they are.
        const auto tie = [this](std::size_t from, std::size_t to) {
            const osg::Vec3f along = mPose[from].getTrans() - mPose[to].getTrans();
            mRods.push_back({ from, to, along.length() });
        };
        for (std::size_t i = 0; i < mJoints.size(); ++i)
            for (auto child = mChildren[i].begin(); child != mChildren[i].end(); ++child)
            {
                tie(i, *child);
                for (auto other = std::next(child); other != mChildren[i].end(); ++other)
                    tie(*child, *other);
            }
    }

    void LimpBody::carry(const osg::Vec3f& velocity)
    {
        for (Weight& weight : mWeights)
            weight.mBefore -= velocity * mLastStep;
        mStill = 0.f;
    }

    void LimpBody::push(const osg::Vec3f& velocity, const osg::Vec3f& at)
    {
        if (mWeights.empty() || mLastStep <= 0.f)
            return;
        // Only what is near the struck place; the rods share it out over the next steps.
        constexpr float reach = 24.f;
        for (Weight& weight : mWeights)
        {
            const float share = std::exp(-(weight.mPlace - at).length2() / (reach * reach));
            weight.mBefore -= velocity * (share * mLastStep);
        }
        mStill = 0.f;
    }

    void LimpBody::fall(float seconds)
    {
        if (!mLimp || isAtRest() || seconds <= 0.f)
            return;
        const int steps = static_cast<int>(std::ceil(seconds / sLongestStep));
        for (int i = 0; i < steps; ++i)
            step(seconds / steps);
        mAge += seconds;
        if (mAge > sLongestFall)
            mStill = 1.f;
    }

    void LimpBody::settle()
    {
        while (mLimp && !isAtRest())
            fall(sLongestStep);
    }

    void LimpBody::step(float seconds)
    {
        const float stretch = mLastStep > 0.f ? seconds / mLastStep : 0.f; // steps are not all as long
        const float drag = std::exp(-sAirDrag * seconds);
        const float swing = getSwing() * stretch * stretch, height = getHeight();
        for (Weight& weight : mWeights)
        {
            osg::Vec3f move = clampLength((weight.mPlace - weight.mBefore) * (stretch * drag), sFastest * seconds);
            move.z() -= sGravity * seconds * seconds;
            weight.mBefore = weight.mPlace;
            weight.mPlace += move;
        }
        mLastStep = seconds;
        mTone = std::max(mTone - mGiveWay * seconds, 0.f);

        feelGround();
        // The pull of the muscles in this step, whatever the number of rounds and the length of the step.
        const float pull = 1.f - std::pow(1.f - std::min(mTone, 0.98f), 60.f * seconds / sRounds);
        std::vector<float> pressed(mWeights.size(), 0.f);
        for (int round = 0; round < sRounds; ++round)
        {
            keepLengths();
            turnBones();
            bend(pull);
            stayAbove(pressed);
        }
        keepLengths();
        turnBones();
        rub(pressed);
        calm(swing + 2 * sGravity * seconds * seconds * (height - getHeight()));
        giveWay();

        float fastest = 0.f;
        for (const Weight& weight : mWeights)
            fastest = std::max(fastest, (weight.mPlace - weight.mBefore).length() / seconds);
        mStill = fastest < sStill ? mStill + seconds : 0.f;
    }

    osg::Vec3f LimpBody::getDrift() const
    {
        osg::Vec3f drift;
        float weight = 0.f;
        for (std::size_t i = 0; i < mWeights.size(); ++i)
        {
            drift += (mWeights[i].mPlace - mWeights[i].mBefore) * weigh(mJoints[i]);
            weight += weigh(mJoints[i]);
        }
        return drift / weight;
    }

    /// Twice the energy of its movement, as moves in this step.
    float LimpBody::getSwing() const
    {
        float swing = 0.f;
        for (std::size_t i = 0; i < mWeights.size(); ++i)
            swing += (mWeights[i].mPlace - mWeights[i].mBefore).length2() * weigh(mJoints[i]);
        return swing;
    }

    /// How high its weights are, together.
    float LimpBody::getHeight() const
    {
        float height = 0.f;
        for (std::size_t i = 0; i < mWeights.size(); ++i)
            height += mWeights[i].mPlace.z() * weigh(mJoints[i]);
        return height;
    }

    /// Nothing in a dead body drives it: rods, joints and the ground only take from what its fall gives, and what
    /// comes up again slows down. What they added by being put right one after the other goes, first from the limbs,
    /// so that the body as a whole falls on.
    void LimpBody::calm(float most)
    {
        const float swing = getSwing();
        if (swing <= most)
            return;
        const osg::Vec3f drift = getDrift();
        float weight = 0.f;
        for (const Joint& joint : mJoints)
            weight += weigh(joint);
        const float whole = drift.length2() * weight;
        const float limbs = whole < most ? std::sqrt((most - whole) / (swing - whole)) : 0.f;
        const float body = whole < most ? 1.f : std::sqrt(std::max(most, 0.f) / whole);
        for (Weight& joint : mWeights)
        {
            const osg::Vec3f own = joint.mPlace - joint.mBefore - drift;
            joint.mBefore = joint.mPlace - drift * body - own * limbs;
        }
    }

    void LimpBody::feelGround()
    {
        for (std::size_t i = 0; i < mWeights.size(); ++i)
        {
            Weight& weight = mWeights[i];
            const float girth = mJoints[i].mGirth;
            // From above where it was: a limb that sank in a little comes up again.
            const osg::Vec3f above(
                weight.mPlace.x(), weight.mPlace.y(), std::max(weight.mBefore.z(), weight.mPlace.z()));
            std::optional<Ground> floor = mFindGround(
                above + osg::Vec3f(0.f, 0.f, 12.f), osg::Vec3f(above.x(), above.y(), weight.mPlace.z() - girth - 2.f));
            if (floor && floor->mNormal.z() < sSteepestFloor)
                floor.reset();
            meet(i, weight.mFloor, floor);

            osg::Vec3f way = weight.mPlace - weight.mBefore;
            way.z() = std::max(way.z(), 0.f); // the floor is felt above
            if (way.normalize() > 0.02f)
                if (const auto wall = mFindGround(weight.mBefore, weight.mPlace + way * girth))
                    meet(i, weight.mWall, wall);
            // It goes on leaning there until it has moved off.
            if (weight.mWall && getDepth(i, weight.mWall->mGround, weight.mPlace) < -4.f)
                weight.mWall.reset();
            if (weight.mWall && (weight.mPlace - weight.mWall->mGround.mPlace).length() > 4.f * girth)
                weight.mWall.reset();
        }
    }

    /// What is in the ground when they meet, as under the edge of a step, comes out of it by and by. Nothing presses it
    /// in further: a leg under the trunk would go through.
    void LimpBody::meet(std::size_t joint, std::optional<Contact>& contact, const std::optional<Ground>& ground) const
    {
        if (!ground)
        {
            contact.reset();
            return;
        }
        const osg::Vec3f& before = mWeights[joint].mBefore;
        const float depth = getDepth(joint, *ground, before);
        const float known = contact ? std::max(getDepth(joint, contact->mGround, before), 0.f) - contact->mSunk : 0.f;
        contact = Contact{ *ground, std::max(depth - std::max(known, 0.f) - sRise * mLastStep, 0.f) };
    }

    /// Two weights share a correction, the lighter one gives way more.
    void LimpBody::move(std::size_t joint, std::size_t against, const osg::Vec3f& change)
    {
        const float mine = weigh(mJoints[joint]), other = weigh(mJoints[against]);
        mWeights[joint].mPlace += change * (other / (mine + other));
        mWeights[against].mPlace -= change * (mine / (mine + other));
    }

    void LimpBody::keepLengths()
    {
        for (const Rod& rod : mRods)
        {
            osg::Vec3f along = mWeights[rod.mTo].mPlace - mWeights[rod.mFrom].mPlace;
            const float length = along.normalize();
            if (length > 0.f)
                move(rod.mTo, rod.mFrom, along * (rod.mLength - length));
        }
    }

    osg::Quat LimpBody::getCarried(std::size_t joint) const
    {
        const std::size_t parent = mJoints[joint].mParent;
        return parent == sNone ? mWeights[joint].mTurn : mWeights[parent].mTurn;
    }

    /// Bones go where their joints went, the short way, and keep their twist: only another joint takes that away. One
    /// without a next joint goes with the bone it hangs from.
    void LimpBody::turnBones()
    {
        std::vector<std::pair<osg::Vec3f, osg::Vec3f>> offsets;
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            offsets.clear();
            for (const std::size_t child : mChildren[i])
                offsets.emplace_back(
                    mPose[child].getTrans() - mPose[i].getTrans(), mWeights[child].mPlace - mWeights[i].mPlace);
            mWeights[i].mTurn = offsets.empty() ? getCarried(i) : align(mWeights[i].mTurn, offsets);
            if (isLoose(i))
            {
                const auto [about, aside] = split(i, getBent(i));
                const auto [least, most] = getRange(i);
                mWeights[i].mTurn = aside * osg::Quat(std::clamp(about, least, most), getAxis(i)) * getCarried(i);
            }
        }
    }

    /// Joints pull back towards the clip's pose as strongly as the muscles still do, and never go past their limits.
    void LimpBody::bend(float tone)
    {
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            const Joint& joint = mJoints[i];
            if (joint.mParent == sNone || mChildren[i].empty())
                continue;
            const auto [least, most] = getRange(i);
            const osg::Quat bent = getBent(i);
            const auto [about, aside] = split(i, bent);
            osg::Vec3f axis;
            const float angle = angleOf(aside, axis);
            const float furthest = std::max(mWeights[i].mGiven, mWeights[i].mAside - sEase * mLastStep);
            const osg::Quat wantedAside(std::min(angle * (1.f - tone), furthest), axis);
            const bool held = isHeldByHinge(i), loose = isLoose(i);
            const float turn = held || loose ? about : std::clamp(about * (1.f - tone), least, most);
            osg::Quat wanted = wantedAside * osg::Quat(turn, getAxis(i));
            wanted.slerp(sShare, bent, wanted);
            twist(mLumps[i], mLumps[joint.mParent], mWeights[i].mTurn.inverse() * wanted * getCarried(i));
            if (!held)
                continue;
            const osg::Quat now = getBent(i);
            const auto [twisted, rest] = split(i, now);
            wanted.slerp(sShare, now, rest * osg::Quat(std::clamp(twisted, least, most), getAxis(i)));
            twist(mStiff[i], mLumps[joint.mParent], mWeights[i].mTurn.inverse() * wanted * getCarried(i));
        }
    }

    /// How far a joint may turn about its own axis in this step. One that a blow of the ground has taken further goes
    /// back by and by: at once it would throw the body.
    std::pair<float, float> LimpBody::getRange(std::size_t joint) const
    {
        const Joint& own = mJoints[joint];
        const Weight& weight = mWeights[joint];
        float most = isHeldByHinge(joint) ? own.mBend : sTwist * own.mBend;
        float least = -most;
        if (own.mHinge)
        {
            // The clip turns it about the same axis: what it has drawn counts too.
            const float drawn
                = turnAbout(mPose[joint].getRotate() * mPose[own.mParent].getRotate().inverse(), osg::Vec3f(0, 0, 1));
            least = std::min(std::max(weight.mFolded, sFolded - drawn), 0.f);
            most = std::max(std::min(own.mBend, sStraight - drawn), 0.f);
        }
        const float ease = sEase * mLastStep;
        return { std::min(least, weight.mAbout + ease), std::max(most, weight.mAbout - ease) };
    }

    /// Dead flesh is no spring: what the body's weight has bent further than a joint goes stays so, or a leg under the
    /// trunk would throw it off again.
    void LimpBody::giveWay()
    {
        for (std::size_t i = 0; i < mJoints.size(); ++i)
        {
            if (mJoints[i].mParent == sNone || mChildren[i].empty())
                continue;
            const auto [about, aside] = split(i, getBent(i));
            osg::Vec3f axis;
            const float most = sTorn * (mJoints[i].mHinge ? sSprain : mJoints[i].mBend);
            mWeights[i].mAside = angleOf(aside, axis);
            mWeights[i].mAbout = about;
            mWeights[i].mGiven = std::max(mWeights[i].mGiven, std::min(mWeights[i].mAside, most));
            mWeights[i].mFolded = std::min(mWeights[i].mFolded, about);
        }
    }

    /// A thigh or an upper arm: which way the knee or the elbow folds says how far it is twisted.
    bool LimpBody::isHeldByHinge(std::size_t joint) const
    {
        return mChildren[joint].size() == 1 && mJoints[mChildren[joint][0]].mHinge;
    }

    /// A bone of a tail or a neck: nothing but the skin holds its twist, and past its limit it goes with the bone
    /// before. A collarbone passes on what twists the arm.
    bool LimpBody::isLoose(std::size_t joint) const
    {
        return mChildren[joint].size() == 1 && !mJoints[joint].mHinge && !isHeldByHinge(joint)
            && !isHeldByHinge(mChildren[joint][0]);
    }

    osg::Quat LimpBody::getBent(std::size_t joint) const
    {
        return mWeights[joint].mTurn * getCarried(joint).inverse();
    }

    /// A hinge's, or along a bone to the only joint after it; none for a trunk, which several joints hold.
    osg::Vec3f LimpBody::getAxis(std::size_t joint) const
    {
        if (mJoints[joint].mHinge)
            return osg::Matrix::transform3x3(osg::Vec3f(0, 0, 1), mPose[joint]);
        if (mChildren[joint].size() != 1)
            return {};
        osg::Vec3f along = mPose[mChildren[joint][0]].getTrans() - mPose[joint].getTrans();
        along.normalize();
        return along;
    }

    /// How far a joint has turned about its axis, and the rest of the turn.
    std::pair<float, osg::Quat> LimpBody::split(std::size_t joint, const osg::Quat& bent) const
    {
        const osg::Vec3f axis = getAxis(joint);
        // From where it was: half a turn one way is no half turn the other way.
        const float before = mWeights[joint].mAbout;
        const float about = before + std::remainder(turnAbout(bent, axis) - before, 2 * osg::PIf);
        return { about, bent * osg::Quat(-about, axis) };
    }

    /// A joint turns what hangs from it one way and what it hangs from the other way, as a muscle does: neither the
    /// body's movement nor its spin changes.
    void LimpBody::twist(const Lump& lump, const Lump& against, const osg::Quat& turn)
    {
        osg::Vec3f axis;
        const float angle = angleOf(turn, axis);
        if (angle < 1e-5f)
            return;
        const osg::Matrix mine = getLooseness(lump), other = getLooseness(against);
        const osg::Vec3f spin = osg::Matrix::transform3x3(axis * angle, osg::Matrix::inverse(add(mine, other)));
        rotateLump(lump, osg::Matrix::transform3x3(spin, mine));
        rotateLump(against, osg::Matrix::transform3x3(-spin, other));
    }

    osg::Vec3f LimpBody::getMiddle(const Lump& lump) const
    {
        osg::Vec3f middle;
        float weight = 0.f;
        for (const std::size_t place : lump.mPlaces)
        {
            middle += mWeights[place].mPlace * weigh(mJoints[place]);
            weight += weigh(mJoints[place]);
        }
        return middle / weight;
    }

    osg::Matrix LimpBody::getLooseness(const Lump& lump) const
    {
        const osg::Vec3f middle = getMiddle(lump);
        // Points on a line have none about it, but the flesh round them has.
        osg::Matrix inertia;
        for (int i = 0; i < 3; ++i)
            inertia(i, i) = 0.f;
        for (const std::size_t place : lump.mPlaces)
        {
            const osg::Vec3f arm = mWeights[place].mPlace - middle;
            const float weight = weigh(mJoints[place]), girth = mJoints[place].mGirth;
            for (int i = 0; i < 3; ++i)
                for (int j = 0; j < 3; ++j)
                    inertia(i, j)
                        += weight * ((i == j ? arm.length2() + sFlesh * girth * girth : 0.f) - arm[i] * arm[j]);
        }
        return osg::Matrix::inverse(inertia);
    }

    void LimpBody::rotateLump(const Lump& lump, const osg::Vec3f& turn)
    {
        const osg::Vec3f middle = getMiddle(lump);
        const osg::Quat by(turn.length(), turn);
        for (const std::size_t bone : lump.mBones)
            mWeights[bone].mTurn = mWeights[bone].mTurn * by;
        for (const std::size_t place : lump.mPlaces)
            mWeights[place].mPlace = middle + by * (mWeights[place].mPlace - middle);
    }

    float LimpBody::getDepth(std::size_t joint, const Ground& ground, const osg::Vec3f& place) const
    {
        return mJoints[joint].mGirth - (place - ground.mPlace) * ground.mNormal;
    }

    void LimpBody::stayAbove(std::vector<float>& pressed)
    {
        for (std::size_t i = 0; i < mWeights.size(); ++i)
            for (const std::optional<Contact>* contact : { &mWeights[i].mFloor, &mWeights[i].mWall })
            {
                if (!*contact)
                    continue;
                const Ground& ground = (*contact)->mGround;
                const float depth = getDepth(i, ground, mWeights[i].mPlace) - (*contact)->mSunk;
                if (depth <= 0.f)
                    continue;
                mWeights[i].mPlace += ground.mNormal * depth;
                pressed[i] += depth;
            }
    }

    /// What presses on the ground is held back along it (Coulomb's law).
    void LimpBody::rub(std::span<const float> pressed)
    {
        for (std::size_t i = 0; i < mWeights.size(); ++i)
        {
            Weight& weight = mWeights[i];
            const std::optional<Contact>& contact = weight.mFloor ? weight.mFloor : weight.mWall;
            if (pressed[i] <= 0.f || !contact)
                continue;
            const osg::Vec3f& normal = contact->mGround.mNormal;
            osg::Vec3f slide = weight.mPlace - weight.mBefore;
            slide -= normal * (slide * normal);
            weight.mPlace -= clampLength(slide, sGrip * pressed[i]);
        }
    }
}
