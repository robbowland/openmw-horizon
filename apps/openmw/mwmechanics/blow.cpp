#include "blow.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

#include <components/misc/strings/algorithm.hpp>

namespace MWMechanics
{
    namespace
    {
        // A weapon passes the thinnest limb in more than one step of this many units.
        constexpr float sStep = 4.f;

        osg::Vec3f between(const osg::Vec3f& from, const osg::Vec3f& to, float share)
        {
            return from + (to - from) * share;
        }

        /// Where two lines come closest, as shares of their lengths (Ericson, Real-Time Collision Detection, 5.1.9).
        std::pair<float, float> findClosest(
            const osg::Vec3f& from1, const osg::Vec3f& to1, const osg::Vec3f& from2, const osg::Vec3f& to2)
        {
            constexpr float tiny = 1e-6f;
            const osg::Vec3f line1 = to1 - from1;
            const osg::Vec3f line2 = to2 - from2;
            const osg::Vec3f apart = from1 - from2;
            const float length1 = line1.length2();
            const float length2 = line2.length2();
            if (length1 <= tiny)
                return { 0.f, length2 <= tiny ? 0.f : std::clamp(line2 * apart / length2, 0.f, 1.f) };
            const float along1 = line1 * apart;
            if (length2 <= tiny)
                return { std::clamp(-along1 / length1, 0.f, 1.f), 0.f };
            const float along2 = line2 * apart;
            const float dot = line1 * line2;
            const float spread = length1 * length2 - dot * dot;
            const float share1 = spread > tiny ? std::clamp((dot * along2 - along1 * length2) / spread, 0.f, 1.f) : 0.f;
            const float share2 = (dot * share1 + along2) / length2;
            if (share2 < 0.f)
                return { std::clamp(-along1 / length1, 0.f, 1.f), 0.f };
            if (share2 > 1.f)
                return { std::clamp((dot - along1) / length1, 0.f, 1.f), 1.f };
            return { share1, share2 };
        }

        struct Approach
        {
            const BodyPart* mPart = nullptr;
            float mGap = std::numeric_limits<float>::max(); // from the weapon to the skin, below zero inside it
            float mAlong = 0.f; // where on the weapon: 0 at the grip, 1 at the tip
            osg::Vec3f mOnBone;
            osg::Vec3f mOnWeapon;
        };

        Approach findNearestPart(const WeaponLine& weapon, std::span<const BodyPart> body)
        {
            Approach nearest;
            for (const BodyPart& part : body)
            {
                const auto [along, onPart] = findClosest(weapon.mGrip, weapon.mTip, part.mFrom, part.mTo);
                const osg::Vec3f onWeapon = between(weapon.mGrip, weapon.mTip, along);
                const osg::Vec3f onBone = between(part.mFrom, part.mTo, onPart);
                const float gap = (onWeapon - onBone).length() - part.mGirth;
                if (gap < nearest.mGap)
                    nearest = { &part, gap, along, onBone, onWeapon };
            }
            return nearest;
        }

        osg::Vec3f getMotion(const WeaponLine& from, const WeaponLine& to, float along)
        {
            osg::Vec3f motion = between(to.mGrip, to.mTip, along) - between(from.mGrip, from.mTip, along);
            motion.normalize();
            return motion;
        }

        struct Landing
        {
            Approach mSpot;
            osg::Vec3f mMotion;
        };

        /// The first touch, or if there is none, the closest approach.
        Landing findLanding(std::span<const WeaponLine> path, std::span<const BodyPart> body)
        {
            if (path.empty())
                return {};
            Approach best = findNearestPart(path.front(), body);
            osg::Vec3f motion = path.size() > 1 ? getMotion(path[0], path[1], best.mAlong) : osg::Vec3f();
            for (std::size_t i = 1; i < path.size() && best.mGap > 0.f; ++i)
            {
                const WeaponLine& from = path[i - 1];
                const WeaponLine& to = path[i];
                const float travel = std::max((to.mGrip - from.mGrip).length(), (to.mTip - from.mTip).length());
                const int steps = 1 + static_cast<int>(travel / sStep);
                for (int step = 1; step <= steps && best.mGap > 0.f; ++step)
                {
                    const float share = static_cast<float>(step) / steps;
                    const Approach here = findNearestPart(
                        { between(from.mGrip, to.mGrip, share), between(from.mTip, to.mTip, share) }, body);
                    if (here.mGap >= best.mGap)
                        continue;
                    best = here;
                    motion = getMotion(from, to, here.mAlong);
                }
            }
            return { best, motion };
        }

        /// The arms held out in a guard. They stop no weapon in this game: a blow through them lands behind them.
        bool isRaised(const BodyPart& part)
        {
            return Misc::StringUtils::ciEndsWith(part.mBone, "Hand")
                || Misc::StringUtils::ciEndsWith(part.mBone, "Forearm");
        }
    }

    std::optional<BlowSpot> findBlowSpot(std::span<const WeaponLine> path, std::span<const BodyPart> body)
    {
        std::vector<BodyPart> parts(body.begin(), body.end());
        const auto hands = std::ranges::stable_partition(parts, [](const BodyPart& part) { return !isRaised(part); });
        const Landing onBody = findLanding(path, std::span(parts.begin(), hands.begin()));
        const Landing onHand = findLanding(path, hands);
        const bool stopsAtHand = onHand.mSpot.mGap <= 0.f && onBody.mSpot.mGap > 0.f;
        const auto& [spot, motion] = stopsAtHand ? onHand : onBody;
        if (!spot.mPart)
            return std::nullopt;
        osg::Vec3f outward = spot.mOnWeapon - spot.mOnBone;
        if (outward.normalize() <= 0.f)
            outward = -motion;
        return BlowSpot{ spot.mOnBone + outward * spot.mPart->mGirth, motion, spot.mPart->mBone };
    }

    std::optional<WeaponLine> findStrikingLimb(std::span<const BodyPart> attacker, std::span<const BodyPart> victim)
    {
        if (attacker.empty() || victim.empty())
            return std::nullopt;
        osg::Vec3f middle;
        for (const BodyPart& part : victim)
            middle += (part.mFrom + part.mTo) / (2.f * victim.size());

        const auto canStrike = [](const BodyPart& part) {
            return Misc::StringUtils::ciEndsWith(part.mBone, "Hand")
                || Misc::StringUtils::ciEndsWith(part.mBone, "Head");
        };
        // A creature with bones of its own names strikes with whatever is nearest.
        const bool named = std::ranges::any_of(attacker, canStrike);
        const auto getDistance = [&](const BodyPart& part) {
            return named && !canStrike(part) ? std::numeric_limits<float>::max() : (part.mTo - middle).length();
        };
        const BodyPart& nearest = *std::ranges::min_element(attacker, {}, getDistance);
        return WeaponLine{ nearest.mFrom, nearest.mTo };
    }
}
