#include "actorutil.hpp"

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"

#include "../mwworld/class.hpp"
#include "../mwworld/player.hpp"

#include "../mwmechanics/creaturestats.hpp"
#include "../mwmechanics/magiceffects.hpp"

#include <components/esm3/loadmgef.hpp>
#include <components/settings/values.hpp>

#include <atomic>

namespace MWMechanics
{
    namespace
    {
        std::atomic<int> sActorsProcessingRange{ 0 };
    }

    int getActorsProcessingRange()
    {
        const int range = sActorsProcessingRange.load(std::memory_order_relaxed);
        return range > 0 ? range : Settings::game().mActorsProcessingRange.get();
    }

    void setActorsProcessingRange(int range)
    {
        sActorsProcessingRange.store(range, std::memory_order_relaxed);
    }

    MWWorld::Ptr getPlayer()
    {
        return MWBase::Environment::get().getWorld()->getPlayerPtr();
    }

    bool isPlayerInCombat()
    {
        return MWBase::Environment::get().getWorld()->getPlayer().isInCombat();
    }

    bool canActorMoveByZAxis(const MWWorld::Ptr& actor)
    {
        MWBase::World* world = MWBase::Environment::get().getWorld();
        // a land animal swimming paddles at the surface: it follows its target over the water, never down into it
        return (actor.getClass().canSwim(actor) && world->isSwimming(actor) && !actor.getClass().swimsAtSurface(actor))
            || world->isFlying(actor);
    }

    bool hasWaterWalking(const MWWorld::Ptr& actor)
    {
        const MWMechanics::MagicEffects& effects = actor.getClass().getCreatureStats(actor).getMagicEffects();
        return effects.getOrDefault(ESM::MagicEffect::WaterWalking).getMagnitude() > 0;
    }

    bool isTargetMagicallyHidden(const MWWorld::Ptr& actor)
    {
        const MagicEffects& magicEffects = actor.getClass().getCreatureStats(actor).getMagicEffects();
        return (magicEffects.getOrDefault(ESM::MagicEffect::Invisibility).getMagnitude() > 0)
            || (magicEffects.getOrDefault(ESM::MagicEffect::Chameleon).getMagnitude() >= 75);
    }
}
