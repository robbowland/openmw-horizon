#include "lampshadows.hpp"

#include <algorithm>
#include <chrono>
#include <limits>
#include <optional>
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
                mLightRoot->setLampShadowSlots({}, {}, false);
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
            mLightRoot->setLampShadowSlots({}, {}, true);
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
        }
        mChoices = std::move(choices);

        // the player's lamp first, then the lamps closest to the player
        const osg::Vec3f playerPosition = player.getRefData().getPosition().asVec3();
        for (auto& [id, tile] : byLight)
            mTiles.push_back(std::move(tile));
        std::sort(mTiles.begin(), mTiles.end(), [&](const Tile& a, const Tile& b) {
            const bool aPlayer = std::find(a.mActors.begin(), a.mActors.end(), player) != a.mActors.end();
            const bool bPlayer = std::find(b.mActors.begin(), b.mActors.end(), player) != b.mActors.end();
            if (aPlayer != bPlayer)
                return aPlayer;
            return (a.mLightPosition - playerPosition).length2() < (b.mLightPosition - playerPosition).length2();
        });
        if (mTiles.size() > getMaxTiles())
            mTiles.resize(getMaxTiles());

        // What the shadow technique draws: from each lamp, the actors' bounding sphere; nothing below their feet.
        std::vector<SceneUtil::MWShadowTechnique::LampTileSpec> specs;
        std::map<int, int> slots;
        for (const Tile& tile : mTiles)
        {
            osg::BoundingSphere bound;
            float floor = std::numeric_limits<float>::max();
            SceneUtil::MWShadowTechnique::LampTileSpec spec;
            for (const MWWorld::Ptr& actor : tile.mActors)
            {
                if (osg::Node* node = actor.getRefData().getBaseNode())
                {
                    bound.expandBy(node->getBound());
                    spec.mCasters.emplace_back(node);
                }
                floor = std::min(floor, actor.getRefData().getPosition().pos[2]);
            }
            if (!bound.valid())
                continue;
            spec.mEye = tile.mLightPosition;
            spec.mCenter = bound.center();
            spec.mRadius = bound.radius();
            // Rafael's lighting reaches twice the light's radius
            spec.mReach = 2.f * tile.mLightRadius;
            spec.mFloor = floor - sFloorMargin;
            slots[tile.mLightId] = static_cast<int>(specs.size());
            specs.push_back(spec);
        }
        mShadowManager->setLampTiles(std::move(specs));
        std::map<int, int> staticSlots;
        updateStatics(playerPosition, staticSlots);
        mLightRoot->setLampShadowSlots(std::move(slots), std::move(staticSlots), true);

        static const bool log = std::getenv("OPENMW_LAMP_SHADOW_LOG") != nullptr;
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
                             << " radius=" << tile.mLightRadius << " score=" << tile.mScore << " actors" << actorsText.str();
        }
        Log(Debug::Info) << "LAMP_TILES " << mTiles.size() << " of " << byLight.size() << " lamps, " << actors.size()
                         << " actors in range; static slots "
                         << std::count_if(mStaticSlots.begin(), mStaticSlots.end(), [](int id) { return id >= 0; });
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

        // Fixed lamps (not carried by an actor, not moving), nearest the player first by the edge of their light.
        ++mFrame;
        std::map<int, LightMotion> motion;
        struct Candidate
        {
            const SceneUtil::LightManager::LightSourceTransform* mTransform;
            osg::Node* mObject;
            float mReach;
            float mDistance;
            bool mDynamic = false;
        };
        std::vector<Candidate> candidates;
        // the player's torch, with [Shadows] player light shadows: its maps follow it (the brightest the player carries)
        const bool playerLight = Settings::shadows().mPlayerLightShadows;
        std::optional<Candidate> carried;
        const float radiusMultiplier = mLightRoot->getPointLightRadiusMultiplier();
        for (const auto& transform : mLightRoot->getLights())
        {
            SceneUtil::LightSource* source = transform.mLightSource;
            if (source->getLight(0)->getDiffuse().x() < 0.f) // a negative light darkens; nothing to shadow
                continue;
            osg::Node* object = owningObject(source);
            if (object && playerLight && (object->getNodeMask() & Mask_Player))
            {
                const float reach = 2.f * source->getRadius() * radiusMultiplier;
                if (!carried || reach > carried->mReach)
                    carried = Candidate{ &transform, object, reach, -1e9f, true };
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
        if (carried)
            candidates.insert(candidates.begin(), *carried);
        if (candidates.size() > maxSlots)
            candidates.resize(maxSlots);

        // A chosen lamp keeps its slot; the others take the free ones.
        mStaticSlots.resize(maxSlots, -1);
        std::map<int, const Candidate*> chosen;
        for (const Candidate& candidate : candidates)
            chosen[candidate.mTransform->mLightSource->getId()] = &candidate;
        for (int& id : mStaticSlots)
            if (id >= 0 && !chosen.contains(id))
                id = -1;
        for (const auto& [id, candidate] : chosen)
        {
            if (std::find(mStaticSlots.begin(), mStaticSlots.end(), id) != mStaticSlots.end())
                continue;
            *std::find(mStaticSlots.begin(), mStaticSlots.end(), -1) = id;
        }

        std::vector<Spec> statics(maxSlots);
        for (unsigned int slot = 0; slot < maxSlots; ++slot)
        {
            const int id = mStaticSlots[slot];
            if (id < 0)
                continue;
            const Candidate& candidate = *chosen.at(id);
            Spec& spec = statics[slot];
            spec.mLightId = id;
            spec.mPosition = candidate.mTransform->mWorldMatrix.getTrans();
            spec.mReach = candidate.mReach;
            spec.mExclude = candidate.mObject;
            spec.mRank = static_cast<int>(&candidate - candidates.data());
            spec.mDynamic = candidate.mDynamic;
            staticSlots[id] = static_cast<int>(slot);
        }
        mShadowManager->setLampStatics(std::move(statics));
    }
}
