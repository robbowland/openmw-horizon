#include "fallenbodies.hpp"

#include <string_view>

#include <osg/Transform>

#include "../mwbase/environment.hpp"
#include "../mwbase/mechanicsmanager.hpp"
#include "../mwbase/world.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/ptr.hpp"

#include "animation.hpp"

namespace MWRender
{
    namespace
    {
        struct Limb
        {
            std::string_view mFrom;
            std::string_view mTo;
            float mRadius;
        };

        // half as thick as flesh and light clothes lying down
        constexpr Limb sLimbs[] = {
            { "bip01 pelvis", "bip01 spine2", 7.f },
            { "bip01 spine2", "bip01 neck", 7.f },
            { "bip01 head", "bip01 head", 5.f },
            { "bip01 l thigh", "bip01 l calf", 5.f },
            { "bip01 r thigh", "bip01 r calf", 5.f },
            { "bip01 l calf", "bip01 l foot", 3.5f },
            { "bip01 r calf", "bip01 r foot", 3.5f },
            { "bip01 l upperarm", "bip01 l forearm", 3.f },
            { "bip01 r upperarm", "bip01 r forearm", 3.f },
            { "bip01 l forearm", "bip01 l hand", 2.5f },
            { "bip01 r forearm", "bip01 r hand", 2.5f },
        };

        std::optional<osg::Vec3f> placeOf(const Animation& animation, std::string_view bone)
        {
            const osg::Node* node = animation.getNode(bone);
            if (node == nullptr)
                return std::nullopt;
            const osg::NodePathList paths = node->getParentalNodePaths();
            if (paths.empty())
                return std::nullopt;
            return osg::computeLocalToWorld(paths[0]).getTrans();
        }
    }

    void FallenBodies::update(const osg::Vec3f& position, float duration)
    {
        mWait -= duration;
        if (mWait > 0.f)
            return;
        mWait = 0.25f;
        mRods.clear();
        std::vector<MWWorld::Ptr> actors;
        MWBase::Environment::get().getMechanicsManager()->getActorsInRange(position, 200.f, actors);
        for (const MWWorld::Ptr& actor : actors)
        {
            const MWMechanics::CreatureStats& stats = actor.getClass().getCreatureStats(actor);
            if (!stats.isDead() || !stats.isDeathAnimationFinished())
                continue;
            const Animation* animation = MWBase::Environment::get().getWorld()->getAnimation(actor);
            if (animation == nullptr)
                continue;
            for (const Limb& limb : sLimbs)
            {
                const auto from = placeOf(*animation, limb.mFrom);
                const auto to = placeOf(*animation, limb.mTo);
                if (from && to)
                    mRods.push_back({ *from, *to, limb.mRadius });
            }
        }
    }
}
