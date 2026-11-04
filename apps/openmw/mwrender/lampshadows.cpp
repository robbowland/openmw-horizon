#include "lampshadows.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
#include <set>
#include <cstdlib>
#include <sstream>

#include <osg/Group>
#include <osg/NodeCallback>

#include <components/debug/debuglog.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>
#include <components/sceneutil/shadow.hpp>
#include <components/settings/values.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/mechanicsmanager.hpp"
#include "../mwbase/world.hpp"
#include "../mwmechanics/actorutil.hpp"
#include "../mwworld/class.hpp"

#include "vismask.hpp"
#include "windowlights.hpp"

namespace MWRender
{
    namespace
    {
        // Actors further than this from the player get no lamp shadow.
        constexpr float sActorRange = 2048.f;
        // A rival lamp must be this much stronger to take an actor over from its current one.
        constexpr float sHysteresis = 1.3f;
        // Light gathered at the chest, not the feet.
        constexpr float sChestHeight = 90.f;
        // How far below the lowest actor's feet a tile still shadows (steps, a ramp).
        constexpr float sFloorMargin = 64.f;
        // An actor also casts into the tile of another lamp lighting it at least this share as strongly as its own:
        // between two lamps both shadows show, each fading with its light, rather than one snapping to the other.
        constexpr float sSecondaryShare = 0.25f;

        // Frames a lamp that leaves its static slot keeps it while its shadows fade out (MWShadowTechnique fades them
        // over the same frames): 30 for a fixed lamp, 8 for a moving light (its maps stay where it left them).
        constexpr unsigned int sStaticFadeFrames = 30;
        constexpr unsigned int sMovingFadeFrames = 8;

        class LampShadowsUpdateCallback : public osg::NodeCallback
        {
        public:
            explicit LampShadowsUpdateCallback(LampShadows* lampShadows)
                : mLampShadows(lampShadows)
            {
            }

            void operator()(osg::Node* node, osg::NodeVisitor* nv) override
            {
                // the lights add themselves to the light manager while the scene below is traversed
                traverse(node, nv);
                mLampShadows->update();
            }

        private:
            LampShadows* mLampShadows;
        };

        float luminance(const osg::Vec4f& colour)
        {
            return 0.2126f * colour.r() + 0.7152f * colour.g() + 0.0722f * colour.b();
        }

        // The object a light belongs to: its node below a cell's root (a lamp's model, an invisible light, an actor
        // carrying a torch), or the player's (RenderingManager's "Player Root", below the scene root). Null for lights
        // outside the cells.
        osg::Node* owningObject(SceneUtil::LightSource* light)
        {
            osg::Node* node = light;
            for (int depth = 0; depth < 64 && node && node->getNumParents() > 0; ++depth)
            {
                if (node->getName() == "Player Root")
                    return node;
                osg::Node* parent = node->getParent(0);
                if (parent->getName() == "Cell Root")
                    return node;
                node = parent;
            }
            return nullptr;
        }

        // Whether the light hangs below the actor's node: its torch or a Light spell, which shadow nothing of it.
        bool carriedBy(const SceneUtil::LightSource* light, const osg::Node* actorNode)
        {
            const osg::Node* node = light;
            // a torch hangs in the hand, under the whole skeleton
            for (int depth = 0; depth < 64 && node && node->getNumParents() > 0; ++depth)
            {
                node = node->getParent(0);
                if (node == actorNode)
                    return true;
            }
            return false;
        }
    }

    LampShadows::LampShadows(
        osg::Group* rootNode, SceneUtil::LightManager* lightRoot, SceneUtil::ShadowManager* shadowManager)
        : mRootNode(rootNode)
        , mLightRoot(lightRoot)
        , mShadowManager(shadowManager)
        , mCallback(new LampShadowsUpdateCallback(this))
    {
        mRootNode->addUpdateCallback(mCallback);
        // no tile or static slot for any light, for objects drawn without a light list of their own
        osg::ref_ptr<osg::Uniform> noSlots
            = new osg::Uniform(osg::Uniform::FLOAT, "PointLightLampSlots", mLightRoot->getMaxLights());
        for (unsigned int i = 0; i < noSlots->getNumElements(); ++i)
            noSlots->setElement(i, 0.f);
        mLightRoot->getOrCreateStateSet()->addUniform(noSlots);
    }

    LampShadows::~LampShadows()
    {
        mRootNode->removeUpdateCallback(mCallback);
    }

    void LampShadows::update()
    {
        const bool hadTiles = !mTiles.empty();
        mTiles.clear();
        if (!mEnabled)
        {
            mChoices.clear();
            if (hadTiles || mWasEnabled)
            {
                mShadowManager->setLampTiles({});
                mShadowManager->setLampStatics({});
                mLightRoot->setLampShadowSlots({}, {}, {}, false);
            }
            mWasEnabled = false;
            mStaticSlots.clear();
            return;
        }

        mWasEnabled = true;
        const MWWorld::Ptr player = MWMechanics::getPlayer();
        if (player.isEmpty() || !player.isInCell())
        {
            mShadowManager->setLampTiles({});
            mShadowManager->setLampStatics({});
            mStaticSlots.clear();
            mLightRoot->setLampShadowSlots({}, {}, {}, true);
            return;
        }

        std::vector<MWWorld::Ptr> actors;
        MWBase::Environment::get().getMechanicsManager()->getActorsInRange(
            player.getRefData().getPosition().asVec3(), sActorRange, actors);
        if (std::find(actors.begin(), actors.end(), player) == actors.end())
            actors.push_back(player);

        const auto& lights = mLightRoot->getLights();
        const float radiusMultiplier = mLightRoot->getPointLightRadiusMultiplier();

        std::map<const MWWorld::LiveCellRefBase*, int> choices;
        std::map<int, Tile> byLight;
        // each lamp's other actors (by light id), lit by it well enough to cast its shadow too
        std::map<int, std::vector<MWWorld::Ptr>> secondary;
        std::vector<std::pair<const SceneUtil::LightManager::LightSourceTransform*, float>> scores;
        for (const MWWorld::Ptr& actor : actors)
        {
            const osg::Node* actorNode = actor.getRefData().getBaseNode();
            if (!actorNode || !actor.getClass().isActor())
                continue;
            const osg::Vec3f chest = actor.getRefData().getPosition().asVec3() + osg::Vec3f(0.f, 0.f, sChestHeight);

            const SceneUtil::LightManager::LightSourceTransform* best = nullptr;
            const SceneUtil::LightManager::LightSourceTransform* previous = nullptr;
            float bestScore = 0.f;
            float previousScore = 0.f;
            const auto found = mChoices.find(actor.getBase());
            const int previousId = found == mChoices.end() ? -1 : found->second;
            scores.clear();
            for (const auto& transform : lights)
            {
                const SceneUtil::LightSource* source = transform.mLightSource;
                if (source->getEmpty())
                    continue;
                const float radius = source->getRadius() * radiusMultiplier;
                const float distance = (transform.mWorldMatrix.getTrans() - chest).length();
                if (radius <= 0.f || distance >= radius || carriedBy(source, actorNode))
                    continue;
                const SceneUtil::Light* light = const_cast<SceneUtil::LightSource*>(source)->getLight(0);
                const float attenuation = 1.f
                    / std::max(1e-4f,
                        light->getConstantAttenuation() + light->getLinearAttenuation() * distance
                            + light->getQuadraticAttenuation() * distance * distance);
                const float fade = 1.f - (distance / radius) * (distance / radius);
                const float score = luminance(light->getDiffuse()) * attenuation * fade;
                scores.emplace_back(&transform, score);
                if (score > bestScore)
                {
                    bestScore = score;
                    best = &transform;
                }
                if (source->getId() == previousId)
                {
                    previousScore = score;
                    previous = &transform;
                }
            }
            if (previous && previousScore * sHysteresis >= bestScore)
            {
                best = previous;
                bestScore = previousScore;
            }
            if (!best)
                continue;

            const int id = best->mLightSource->getId();
            choices[actor.getBase()] = id;
            Tile& tile = byLight[id];
            tile.mLight = best->mLightSource;
            tile.mLightId = id;
            tile.mLightPosition = best->mWorldMatrix.getTrans();
            tile.mLightRadius = best->mLightSource->getRadius() * radiusMultiplier;
            tile.mActors.push_back(actor);
            tile.mScore = std::max(tile.mScore, bestScore);
            for (const auto& [transform, score] : scores)
            {
                const int lightId = transform->mLightSource->getId();
                if (lightId == id || score < sSecondaryShare * bestScore)
                    continue;
                secondary[lightId].push_back(actor);
                // a lamp no actor chose still gets a tile (when there is room) for the actors it lights this well
                Tile& other = byLight[lightId];
                if (!other.mLight)
                {
                    other.mLight = transform->mLightSource;
                    other.mLightId = lightId;
                    other.mLightPosition = transform->mWorldMatrix.getTrans();
                    other.mLightRadius = transform->mLightSource->getRadius() * radiusMultiplier;
                }
                other.mScore = std::max(other.mScore, score);
            }
        }
        mChoices = std::move(choices);

        // the player's lamp first, then the lamps actors chose, closest to the player first, then the rest
        const osg::Vec3f playerPosition = player.getRefData().getPosition().asVec3();
        for (auto& [id, tile] : byLight)
            mTiles.push_back(std::move(tile));
        std::sort(mTiles.begin(), mTiles.end(), [&](const Tile& a, const Tile& b) {
            const bool aPlayer = std::find(a.mActors.begin(), a.mActors.end(), player) != a.mActors.end();
            const bool bPlayer = std::find(b.mActors.begin(), b.mActors.end(), player) != b.mActors.end();
            if (aPlayer != bPlayer)
                return aPlayer;
            // some actor's own lamp before a lamp that only adds second shadows
            if (a.mActors.empty() != b.mActors.empty())
                return !a.mActors.empty();
            return (a.mLightPosition - playerPosition).length2() < (b.mLightPosition - playerPosition).length2();
        });
        if (mTiles.size() > getMaxTiles())
            mTiles.resize(getMaxTiles());

        // What the shadow technique draws: from each lamp, the view onto its actors; nothing below their feet.
        struct Caster
        {
            osg::Node* mNode;
            osg::Vec3f mCenter;
            float mRadius;
            float mFeet;
            float mWeight;
        };
        // The view from a lamp: towards its actors (its own count twice), as wide as they need up to 80 degrees; an
        // actor whose centre is further round than 75 degrees (the lamp among them) is left for a second view.
        const auto fit = [&](const Tile& tile, const std::vector<Caster>& casters, std::vector<Caster>& leftOut,
                             SceneUtil::MWShadowTechnique::LampTileSpec& spec) {
            const osg::Vec3f eye = tile.mLightPosition;
            osg::Vec3f direction;
            for (const Caster& caster : casters)
            {
                osg::Vec3f toCaster = caster.mCenter - eye;
                if (toCaster.normalize() > 0.f)
                    direction += toCaster * caster.mWeight;
            }
            if (direction.normalize() <= 0.f)
                direction = osg::Vec3f(0.f, 0.f, -1.f);
            const float maxHalfAngle = osg::DegreesToRadians(80.f);
            float halfAngle = 0.f;
            float nearest = std::numeric_limits<float>::max();
            float furthest = 0.f;
            float floor = std::numeric_limits<float>::max();
            osg::BoundingSphere bound;
            for (const Caster& caster : casters)
            {
                osg::Vec3f toCaster = caster.mCenter - eye;
                const float distance = toCaster.normalize();
                const float spread = distance > caster.mRadius * 1.05f
                    ? std::asin(std::min(0.98f, caster.mRadius * 1.1f / distance))
                    : osg::PI_2f;
                // a caster whose centre is in view, partly if it is near the lamp
                const float centreAngle = std::acos(std::clamp(toCaster * direction, -1.f, 1.f));
                if (centreAngle > maxHalfAngle - osg::DegreesToRadians(5.f))
                {
                    leftOut.push_back(caster);
                    continue;
                }
                halfAngle = std::max(halfAngle, std::min(maxHalfAngle, centreAngle + spread));
                nearest = std::min(nearest, distance - caster.mRadius * 1.2f);
                furthest = std::max(furthest, distance + caster.mRadius + 64.f);
                floor = std::min(floor, caster.mFeet);
                bound.expandBy(osg::BoundingSphere(caster.mCenter, caster.mRadius));
                spec.mCasters.emplace_back(caster.mNode);
            }
            if (spec.mCasters.empty())
                return false;
            spec.mHalfAngle = std::max(halfAngle, osg::DegreesToRadians(5.f));
            spec.mNear = nearest;
            spec.mFar = furthest;
            spec.mEye = eye;
            spec.mCenter = eye + direction * 100.f;
            spec.mRadius = bound.radius();
            // Rafael's lighting reaches twice the light's radius
            spec.mReach = 2.f * tile.mLightRadius;
            spec.mFloor = floor - sFloorMargin;
            return true;
        };
        std::vector<SceneUtil::MWShadowTechnique::LampTileSpec> specs;
        std::map<int, int> slots;
        std::map<int, int> secondSlots;
        // actors on the far side of their lamps, for a second view of it while tiles remain: after the chosen lamps'
        // views, before the lamps that only add second shadows
        std::vector<std::pair<const Tile*, std::vector<Caster>>> farSides;
        const auto addFarSides = [&]() {
            for (const auto& [tile, casters] : farSides)
            {
                if (specs.size() >= getMaxTiles())
                    break;
                SceneUtil::MWShadowTechnique::LampTileSpec spec;
                std::vector<Caster> leftOut;
                if (!fit(*tile, casters, leftOut, spec))
                    continue;
                secondSlots[tile->mLightId] = static_cast<int>(specs.size());
                specs.push_back(std::move(spec));
            }
            farSides.clear();
        };
        for (const Tile& tile : mTiles)
        {
            if (tile.mActors.empty() && !farSides.empty())
                addFarSides();
            if (specs.size() >= getMaxTiles())
                break;
            std::vector<Caster> casters;
            const auto addCaster = [&](const MWWorld::Ptr& actor, float weight) {
                if (osg::Node* node = actor.getRefData().getBaseNode())
                {
                    const osg::BoundingSphere& b = node->getBound();
                    if (b.valid())
                        casters.push_back({ node, b.center(), b.radius(), actor.getRefData().getPosition().pos[2], weight });
                }
            };
            for (const MWWorld::Ptr& actor : tile.mActors)
                addCaster(actor, 2.f);
            if (const auto others = secondary.find(tile.mLightId); others != secondary.end())
                for (const MWWorld::Ptr& actor : others->second)
                    addCaster(actor, 1.f);
            if (casters.empty())
                continue;
            SceneUtil::MWShadowTechnique::LampTileSpec spec;
            std::vector<Caster> leftOut;
            if (!fit(tile, casters, leftOut, spec))
                continue;
            slots[tile.mLightId] = static_cast<int>(specs.size());
            specs.push_back(std::move(spec));
            if (!leftOut.empty() && !tile.mActors.empty())
                farSides.emplace_back(&tile, std::move(leftOut));
        }
        addFarSides();
        static const bool log = std::getenv("OPENMW_LAMP_SHADOW_LOG") != nullptr;
        std::vector<std::size_t> specsLog;
        if (log)
            for (const auto& spec : specs)
                specsLog.push_back(spec.mCasters.size());
        mShadowManager->setLampTiles(std::move(specs));
        std::map<int, int> staticSlots;
        updateStatics(playerPosition, staticSlots);
        mLightRoot->setLampShadowSlots(std::move(slots), std::move(secondSlots), std::move(staticSlots), true);

        const auto now = std::chrono::steady_clock::now();
        if (!log || now < mNextLog)
            return;
        mNextLog = now + std::chrono::seconds(2);
        for (std::size_t i = 0; i < mTiles.size(); ++i)
        {
            const Tile& tile = mTiles[i];
            std::ostringstream actorsText;
            for (const MWWorld::Ptr& actor : tile.mActors)
                actorsText << ' ' << actor.getCellRef().getRefId();
            Log(Debug::Info) << "LAMP_TILE " << i << " light=" << tile.mLightId << " at " << tile.mLightPosition.x()
                             << ',' << tile.mLightPosition.y() << ',' << tile.mLightPosition.z()
                             << " radius=" << tile.mLightRadius << " score=" << tile.mScore << " actors" << actorsText.str()
                             << " casters=" << (i < specsLog.size() ? specsLog[i] : 0);
        }
        Log(Debug::Info) << "LAMP_TILES " << mTiles.size() << " of " << byLight.size() << " lamps, " << actors.size()
                         << " actors in range; static slots "
                         << std::count_if(mStaticSlots.begin(), mStaticSlots.end(), [](int id) { return id >= 0; })
                         << "; carried lights " << mCarriedChosen << " of " << mCarriedSeen;
    }

    void LampShadows::updateStatics(const osg::Vec3f& playerPosition, std::map<int, int>& staticSlots)
    {
        using Spec = SceneUtil::MWShadowTechnique::LampStaticSpec;
        constexpr unsigned int maxSlots = SceneUtil::MWShadowTechnique::sMaxLampStatics;
        if (!mShadowManager->isLampStaticMode())
        {
            if (!mStaticSlots.empty())
            {
                mStaticSlots.clear();
                mMotion.clear();
                mShadowManager->setLampStatics({});
            }
            return;
        }

        // Fixed lamps (not carried by an actor, not moving), nearest the player first by the edge of their light; before
        // them the lights carried by the player and the actors nearest the player, whose maps follow them.
        ++mFrame;
        std::map<int, LightMotion> motion;
        struct Candidate
        {
            const SceneUtil::LightManager::LightSourceTransform* mTransform;
            osg::Node* mObject;
            float mReach;
            float mDistance;
            bool mDynamic = false;
            bool mPlayer = false;
        };
        std::vector<Candidate> candidates;
        // the player's torch, with [Shadows] player light shadows: its maps follow it (the brightest the player carries)
        const bool playerLight = Settings::shadows().mPlayerLightShadows;
        std::optional<Candidate> carried;
        // the lights actors carry, with [Shadows] carried light shadows: each actor's brightest
        const unsigned int carriedCount = Settings::shadows().mCarriedLightShadows;
        std::map<osg::Node*, Candidate> carriedByActors;
        // the lights of this frame: a slot whose light is gone (another cell) is free at once, without fading
        std::set<int> live;
        const float radiusMultiplier = mLightRoot->getPointLightRadiusMultiplier();
        for (const auto& transform : mLightRoot->getLights())
        {
            SceneUtil::LightSource* source = transform.mLightSource;
            live.insert(source->getId());
            if (source->getLight(0)->getDiffuse().x() < 0.f) // a negative light darkens; nothing to shadow
                continue;
            if (source->getName() == WindowLights::sNightWindowLightName) // a window's glow on the street
                continue;
            osg::Node* object = owningObject(source);
            if (object && playerLight && (object->getNodeMask() & Mask_Player))
            {
                const float reach = 2.f * source->getRadius() * radiusMultiplier;
                if (!carried || reach > carried->mReach)
                    carried = Candidate{ &transform, object, reach, -1e9f, true, true };
                continue;
            }
            if (object && carriedCount > 0 && (object->getNodeMask() & Mask_Actor)
                && !(object->getNodeMask() & Mask_Player))
            {
                const float reach = 2.f * source->getRadius() * radiusMultiplier;
                float distance = (transform.mWorldMatrix.getTrans() - playerPosition).length() - reach;
                // as a lamp, a carried light with a slot keeps it until clearly further than the others
                if (std::find(mStaticSlots.begin(), mStaticSlots.end(), source->getId()) != mStaticSlots.end())
                    distance -= 256.f;
                const auto [it, added]
                    = carriedByActors.try_emplace(object, Candidate{ &transform, object, reach, distance, true });
                if (!added && reach > it->second.mReach)
                    it->second = Candidate{ &transform, object, reach, distance, true };
                continue;
            }
            if (!object || (object->getNodeMask() & (Mask_Actor | Mask_Player)))
                continue;
            const osg::Vec3f position = transform.mWorldMatrix.getTrans();
            LightMotion& moved = motion[source->getId()];
            moved.mPosition = position;
            if (const auto last = mMotion.find(source->getId()); last != mMotion.end())
            {
                moved.mStillFrom = last->second.mStillFrom;
                // a lantern swinging on its chain moves a little and keeps its maps (MWShadowTechnique redraws them
                // only past 24 units); carried about, it goes for two seconds or so
                if ((position - last->second.mPosition).length2() > 4.f * 4.f)
                    moved.mStillFrom = mFrame + 120;
            }
            if (mFrame < moved.mStillFrom)
                continue;
            // Rafael's lighting reaches twice the light's radius
            const float reach = 2.f * source->getRadius() * radiusMultiplier;
            float distance = (transform.mWorldMatrix.getTrans() - playerPosition).length() - reach;
            // a lamp with a slot keeps it until clearly further than the others (new maps cost six draws)
            if (std::find(mStaticSlots.begin(), mStaticSlots.end(), source->getId()) != mStaticSlots.end())
                distance -= 512.f;
            candidates.push_back({ &transform, object, reach, distance });
        }
        mMotion = std::move(motion);
        std::sort(candidates.begin(), candidates.end(),
            [](const Candidate& a, const Candidate& b) { return a.mDistance < b.mDistance; });
        std::vector<Candidate> carriedByOthers;
        for (const auto& [actor, candidate] : carriedByActors)
            carriedByOthers.push_back(candidate);
        std::sort(carriedByOthers.begin(), carriedByOthers.end(),
            [](const Candidate& a, const Candidate& b) { return a.mDistance < b.mDistance; });
        if (carriedByOthers.size() > carriedCount)
            carriedByOthers.resize(carriedCount);
        mCarriedSeen = carriedByActors.size();
        mCarriedChosen = carriedByOthers.size();
        candidates.insert(candidates.begin(), carriedByOthers.begin(), carriedByOthers.end());
        if (carried)
            candidates.insert(candidates.begin(), *carried);
        if (candidates.size() > maxSlots)
            candidates.resize(maxSlots);

        // A chosen lamp keeps its slot; one no longer chosen keeps it while its shadows fade out (MWShadowTechnique),
        // then the slot is free; the others take the free ones, the nearest first (when every slot is taken, a new
        // lamp waits for one to fade out).
        if (mStaticSlots.empty())
        {
            mStaticLeaving.clear();
            mStaticSpecs.clear();
        }
        mStaticSlots.resize(maxSlots, -1);
        mStaticLeaving.resize(maxSlots, 0);
        mStaticSpecs.resize(maxSlots);
        std::map<int, const Candidate*> chosen;
        for (const Candidate& candidate : candidates)
            chosen[candidate.mTransform->mLightSource->getId()] = &candidate;
        for (unsigned int slot = 0; slot < maxSlots; ++slot)
        {
            int& id = mStaticSlots[slot];
            if (id < 0 || chosen.contains(id))
                mStaticLeaving[slot] = 0;
            else if (!live.contains(id))
            {
                id = -1;
                mStaticLeaving[slot] = 0;
            }
            else if (mStaticLeaving[slot] == 0)
                mStaticLeaving[slot] = mStaticSpecs[slot].mDynamic ? sMovingFadeFrames : sStaticFadeFrames;
            else if (--mStaticLeaving[slot] == 0)
                id = -1;
        }
        for (const Candidate& candidate : candidates)
        {
            const int id = candidate.mTransform->mLightSource->getId();
            if (std::find(mStaticSlots.begin(), mStaticSlots.end(), id) != mStaticSlots.end())
                continue;
            const auto free = std::find(mStaticSlots.begin(), mStaticSlots.end(), -1);
            if (free == mStaticSlots.end())
                break;
            *free = id;
        }

        std::vector<Spec> statics(maxSlots);
        for (unsigned int slot = 0; slot < maxSlots; ++slot)
        {
            const int id = mStaticSlots[slot];
            if (id < 0)
                continue;
            Spec& spec = statics[slot];
            staticSlots[id] = static_cast<int>(slot);
            const auto found = chosen.find(id);
            if (found == chosen.end())
            {
                spec = mStaticSpecs[slot];
                spec.mLeaving = true;
                continue;
            }
            const Candidate& candidate = *found->second;
            spec.mLightId = id;
            spec.mPosition = candidate.mTransform->mWorldMatrix.getTrans();
            spec.mReach = candidate.mReach;
            spec.mExclude = candidate.mObject;
            spec.mRank = static_cast<int>(&candidate - candidates.data());
            spec.mDynamic = candidate.mDynamic;
            spec.mPlayer = candidate.mPlayer;
            mStaticSpecs[slot] = spec;
        }
        mShadowManager->setLampStatics(std::move(statics));
    }
}
