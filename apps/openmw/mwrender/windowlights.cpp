#include "windowlights.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <cctype>
#include <set>
#include <string>
#include <functional>
#include <cstdlib>
#include <deque>
#include <tuple>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/TriangleFunctor>
#include <osgUtil/CullVisitor>
#include <osg/Switch>
#include <osg/Texture>
#include <osg/observer_ptr>

#include <components/debug/debuglog.hpp>
#include <components/esm/util.hpp>
#include <components/esm3/loaddoor.hpp>
#include <components/esm3/loadligh.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/misc/constants.hpp>
#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/lightcontroller.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/lightutil.hpp>
#include <components/sceneutil/material.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/statesetupdater.hpp>
#include <components/sceneutil/visitor.hpp>
#include <components/settings/values.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/worldmodel.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwworld/timestamp.hpp"

#include "vismask.hpp"

namespace MWRender
{
    namespace
    {
        osg::Vec3f sSun;
        float sDimmer = 0.f;
        float sStrength = 0.f;

        // the window lights by their object's position (whole units): a script's copy of a window at the same place
        // adds a second light, of which only the first still alive shines
        using PlaceKey = std::tuple<int, int, int>;
        std::map<PlaceKey, std::vector<osg::observer_ptr<SceneUtil::LightSource>>> sPlaces;

        bool firstAtPlace(const PlaceKey& key, const SceneUtil::LightSource* light)
        {
            auto found = sPlaces.find(key);
            if (found == sPlaces.end())
                return true;
            auto& lights = found->second;
            std::erase_if(lights, [](const osg::observer_ptr<SceneUtil::LightSource>& l) { return !l.valid(); });
            return lights.empty() || lights.front().get() == light;
        }

        // Glow in the Dahrk's default interior light (interop.getDefaultLight): white, radius 200
        constexpr float sWindowLightRadius = 200.f;

        // Turns its light on while the daylight is not black and gives it the daylight's colour.
        class WindowLightCallback : public SceneUtil::NodeCallback<WindowLightCallback, osg::Group*>
        {
        public:
            WindowLightCallback(SceneUtil::LightSource* light, const PlaceKey& key)
                : mLight(light)
                , mKey(key)
            {
                // the light's own controller sets its colour each frame: the daylight goes through it
                for (osg::Callback* callback = light->getUpdateCallback(); callback != nullptr;
                     callback = callback->getNestedCallback())
                    if (auto* controller = dynamic_cast<SceneUtil::LightController*>(callback))
                        mController = controller;
            }

            void operator()(osg::Group* node, osg::NodeVisitor* nv)
            {
                const osg::Vec4f colour(sSun * (sDimmer * sStrength), 1.f);
                const bool on = colour.r() + colour.g() + colour.b() > 0.003f && firstAtPlace(mKey, mLight);
                mLight->setNodeMask(on ? Mask_Lighting : 0);
                if (on && mController != nullptr)
                {
                    mController->setDiffuse(colour);
                    mController->setSpecular(colour);
                }
                traverse(node, nv);
            }

        private:
            SceneUtil::LightSource* mLight;
            SceneUtil::LightController* mController = nullptr;
            PlaceKey mKey;
        };

        const SceneUtil::Material* getMaterial(const osg::Node& node)
        {
            const osg::StateSet* stateset = node.getStateSet();
            if (stateset == nullptr)
                return nullptr;
            return dynamic_cast<const SceneUtil::Material*>(stateset->getAttribute(osg::StateAttribute::MATERIAL));
        }

        // a shape's base texture: its own, else the first below it
        const osg::Image* getBaseImage(const osg::Node& node)
        {
            if (const osg::StateSet* stateset = node.getStateSet())
                if (const auto* texture
                    = dynamic_cast<const osg::Texture*>(stateset->getTextureAttribute(0, osg::StateAttribute::TEXTURE)))
                    return texture->getImage(0);
            if (const osg::Group* group = node.asGroup())
                for (unsigned int i = 0; i < group->getNumChildren(); ++i)
                    if (const osg::Image* image = getBaseImage(*group->getChild(i)))
                        return image;
            return nullptr;
        }

        // The shapes of a switch child that carry a material, those under its "rays" group marked.
        class MaterialFinder : public osg::NodeVisitor
        {
        public:
            struct Shape
            {
                osg::Node* mNode;
                const SceneUtil::Material* mMaterial;
                const osg::Image* mImage;
                bool mRays;
            };

            MaterialFinder()
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            {
            }

            void apply(osg::Node& node) override
            {
                const bool rays = Misc::StringUtils::ciEqual(node.getName(), "rays");
                mInRays += rays;
                if (const SceneUtil::Material* material = getMaterial(node))
                    mShapes.push_back({ &node, material, getBaseImage(node), mInRays > 0 });
                traverse(node);
                mInRays -= rays;
            }

            std::vector<Shape> mShapes;

        private:
            int mInRays = 0;
        };

        constexpr std::array<const char*, 8> sMaterialUniforms = { "material.diffuse", "material.ambient",
            "material.specular", "material.emission", "material.shininess", "material.emissiveMult",
            "material.specStrength", "material.vertexColorMode" };

        // Tints a window's lit glass or rays with the daylight (Glow in the Dahrk's MWSE rules): the rays take the sun
        // colour and fade with the dimmer; the glass takes the sun colour, never below its unlit look (the material of
        // the shape with the same texture in the switch's off child, else its own).
        class WindowGlowUpdater : public SceneUtil::StateSetUpdater
        {
        public:
            WindowGlowUpdater(const SceneUtil::Material* base, const SceneUtil::Material* minimum, bool rays)
                : mBase(base)
                , mMinimum(minimum)
                , mRays(rays)
            {
            }

            void setDefaults(osg::StateSet* stateset) override
            {
                // its own material and uniforms: the shape's are shared by every copy of the mesh
                osg::ref_ptr<SceneUtil::Material> material = osg::clone(mBase.get(), osg::CopyOp::DEEP_COPY_ALL);
                for (const char* name : sMaterialUniforms)
                    stateset->removeUniform(name);
                stateset->setAttribute(material, osg::StateAttribute::ON);
                material->setStateSet(stateset);
            }

            void apply(osg::StateSet* stateset, osg::NodeVisitor* nv) override
            {
                auto* material = static_cast<SceneUtil::Material*>(stateset->getAttribute(osg::StateAttribute::MATERIAL));
                const osg::Vec3f glow = sSun * sDimmer;
                if (mRays)
                {
                    material->setAmbient(osg::Vec4f(sSun, 1.f));
                    material->setDiffuse(osg::Vec4f(sSun, sDimmer));
                    material->setEmission(osg::Vec4f(glow, 1.f));
                }
                else
                {
                    const auto atLeast = [](const osg::Vec4f& minimum, const osg::Vec3f& colour, float alpha) {
                        return osg::Vec4f(std::max(minimum.r(), colour.x()), std::max(minimum.g(), colour.y()),
                            std::max(minimum.b(), colour.z()), alpha);
                    };
                    material->setAmbient(atLeast(mMinimum->getAmbient(), sSun, mBase->getAmbient().a()));
                    material->setDiffuse(atLeast(mMinimum->getDiffuse(), sSun, mBase->getDiffuse().a()));
                    material->setEmission(atLeast(mMinimum->getEmission(), glow, 1.f));
                }
                material->updateStateSet(stateset);
            }

        private:
            osg::ref_ptr<const SceneUtil::Material> mBase;
            osg::ref_ptr<const SceneUtil::Material> mMinimum;
            bool mRays;
        };

        // Adds the tint to a shape, inside its own state controllers if it has them; false if another controller
        // already swaps its state.
        bool addGlow(osg::Node& node, WindowGlowUpdater* glow)
        {
            for (osg::Callback* callback = node.getUpdateCallback(); callback != nullptr;
                 callback = callback->getNestedCallback())
            {
                if (auto* composite = dynamic_cast<SceneUtil::CompositeStateSetUpdater*>(callback))
                {
                    composite->addController(glow);
                    composite->reset();
                    return true;
                }
                if (dynamic_cast<SceneUtil::StateSetUpdater*>(callback) != nullptr)
                    return false;
            }
            node.addUpdateCallback(glow);
            return true;
        }

        // The object's bounds and its window glass (the last shape of the interior-day child, not its rays), in the
        // object root's own frame.
        class WindowFinder : public osg::NodeVisitor
        {
        public:
            explicit WindowFinder(const osg::Node* daylight)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , mDaylight(daylight)
            {
            }

            void apply(osg::Group& group) override
            {
                const bool daylight = &group == mDaylight;
                const bool rays = mInDaylight > 0 && Misc::StringUtils::ciEqual(group.getName(), "rays");
                mInDaylight += daylight;
                mInRays += rays;
                traverse(group);
                mInDaylight -= daylight;
                mInRays -= rays;
            }

            void apply(osg::Drawable& drawable) override
            {
                // the path below the object root: the root's own transform is the light's parent frame
                osg::NodePath path(getNodePath().begin() + 1, getNodePath().end());
                const osg::Matrix toRoot = osg::computeLocalToWorld(path);
                osg::BoundingBox box;
                const osg::BoundingBox local = drawable.getBoundingBox();
                if (!local.valid())
                    return;
                for (unsigned int i = 0; i < 8; ++i)
                    box.expandBy(local.corner(i) * toRoot);
                mAll.expandBy(box);
                if (mInDaylight > 0 && mInRays == 0)
                    mGlass = box;
            }

            osg::BoundingBox mAll;
            osg::BoundingBox mGlass;

        private:
            const osg::Node* mDaylight;
            int mInDaylight = 0;
            int mInRays = 0;
        };

        // Night window lights: a warm light (Morrowind's candle light) this far outside each group of panes this close
        // together, up to four an object, used within this distance of the camera.
        constexpr float sNightWindowRadius = 320.f;
        constexpr float sNightWindowOutside = 80.f;
        constexpr float sNightWindowGroup = 300.f;
        constexpr std::size_t sNightWindowMaxLights = 4;
        constexpr float sNightWindowReach = 3000.f;
        const osg::Vec3f sNightWindowColour(1.f, 0.72f, 0.42f);
        // World::getNightDayMode() at night outdoors (MWWorld::WeatherManager::ExteriorNight)
        constexpr unsigned int sExteriorNight = 1;

        // A pane lights the street only if it glows at night (Glow in the Dahrk's lit glass is emissive) and no unlit
        // shape of the night child covers half of it this close in front or behind (Nords shut your windows closes a
        // shutter over the lit glass).
        constexpr float sNightPaneGlow = 0.1f;
        constexpr float sNightPaneCovered = 0.5f;
        constexpr float sNightCoverDepth = 40.f;

        struct TriangleCollector
        {
            std::vector<osg::Vec3f>* mOut = nullptr;
            osg::Matrix mToRoot;

            void operator()(const osg::Vec3& a, const osg::Vec3& b, const osg::Vec3& c,
                bool /*temp*/ = false) // for OSG versions less than 3.5.6
            {
                mOut->push_back(a * mToRoot);
                mOut->push_back(b * mToRoot);
                mOut->push_back(c * mToRoot);
            }
        };

        // The share of a pane's face that triangles cover, on a grid of points across it.
        float coveredShare(const osg::BoundingBox& pane, const std::vector<osg::Vec3f>& triangles)
        {
            const osg::Vec3f extent = pane._max - pane._min;
            const int depth = extent.x() <= extent.y() && extent.x() <= extent.z() ? 0 : (extent.y() <= extent.z() ? 1 : 2);
            const int u = (depth + 1) % 3;
            const int v = (depth + 2) % 3;
            const auto inside = [&](float pu, float pv, const osg::Vec3f& a, const osg::Vec3f& b, const osg::Vec3f& c) {
                const auto side = [&](const osg::Vec3f& p, const osg::Vec3f& q) {
                    return (q[u] - p[u]) * (pv - p[v]) - (q[v] - p[v]) * (pu - p[u]);
                };
                const float ab = side(a, b);
                const float bc = side(b, c);
                const float ca = side(c, a);
                return (ab >= 0.f && bc >= 0.f && ca >= 0.f) || (ab <= 0.f && bc <= 0.f && ca <= 0.f);
            };
            constexpr int grid = 6;
            int covered = 0;
            for (int i = 0; i < grid; ++i)
                for (int j = 0; j < grid; ++j)
                {
                    const float pu = pane._min[u] + extent[u] * (i + 0.5f) / grid;
                    const float pv = pane._min[v] + extent[v] * (j + 0.5f) / grid;
                    for (std::size_t t = 0; t + 2 < triangles.size(); t += 3)
                    {
                        const float middle = (triangles[t][depth] + triangles[t + 1][depth] + triangles[t + 2][depth]) / 3.f;
                        if (std::abs(middle - pane.center()[depth]) <= sNightCoverDepth
                            && inside(pu, pv, triangles[t], triangles[t + 1], triangles[t + 2]))
                        {
                            ++covered;
                            break;
                        }
                    }
                }
            return static_cast<float>(covered) / (grid * grid);
        }

        // The boxes of the shapes under a switch child (not its rays) that glow, the triangles of those that do not
        // and the box of the whole object, in the object root's frame.
        class PaneFinder : public osg::NodeVisitor
        {
        public:
            explicit PaneFinder(const osg::Node* lit)
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
                , mLit(lit)
            {
            }

            void apply(osg::Group& group) override
            {
                const bool lit = &group == mLit;
                const bool rays = mInLit > 0 && Misc::StringUtils::ciEqual(group.getName(), "rays");
                mInLit += lit;
                mInRays += rays;
                traverse(group);
                mInLit -= lit;
                mInRays -= rays;
            }

            void apply(osg::Drawable& drawable) override
            {
                osg::NodePath path(getNodePath().begin() + 1, getNodePath().end());
                const osg::Matrix toRoot = osg::computeLocalToWorld(path);
                const osg::BoundingBox local = drawable.getBoundingBox();
                if (!local.valid())
                    return;
                osg::BoundingBox box;
                for (unsigned int i = 0; i < 8; ++i)
                    box.expandBy(local.corner(i) * toRoot);
                mAll.expandBy(box);
                if (mInLit == 0 || mInRays > 0)
                    return;
                // the material nearest the shape
                const SceneUtil::Material* material = getMaterial(drawable);
                for (auto it = getNodePath().rbegin(); material == nullptr && it != getNodePath().rend(); ++it)
                    material = getMaterial(**it);
                const osg::Vec4f emission = material != nullptr ? material->getEmission() : osg::Vec4f();
                const float glow = std::max({ emission.r(), emission.g(), emission.b() });
                mBrightest = std::max(mBrightest, glow);
                if (glow >= sNightPaneGlow)
                {
                    mPanes.push_back(box);
                    const osg::Image* image = getBaseImage(drawable);
                    for (auto it = getNodePath().rbegin(); image == nullptr && it != getNodePath().rend(); ++it)
                        image = getBaseImage(**it);
                    if (image != nullptr)
                        mGlassImages.push_back(image);
                }
                else
                {
                    ++mDark;
                    osg::TriangleFunctor<TriangleCollector> collector;
                    collector.mOut = &mUnlit;
                    collector.mToRoot = toRoot;
                    drawable.accept(collector);
                }
            }

            osg::BoundingBox mAll;
            std::vector<osg::BoundingBox> mPanes;
            std::vector<const osg::Image*> mGlassImages;
            std::vector<osg::Vec3f> mUnlit;
            int mDark = 0;
            float mBrightest = 0.f;

        private:
            const osg::Node* mLit;
            int mInLit = 0;
            int mInRays = 0;
        };

        // A night window light is drawn only at night while its window is lit and within reach of the camera.
        class NightWindowCull : public SceneUtil::NodeCallback<NightWindowCull, osg::Node*, osgUtil::CullVisitor*>
        {
        public:
            explicit NightWindowCull(const WindowLights::NightHours& hours)
                : mHours(hours)
            {
            }

            void operator()(osg::Node* node, osgUtil::CullVisitor* cv)
            {
                const MWBase::World& world = *MWBase::Environment::get().getWorld();
                if (world.getNightDayMode() != sExteriorNight || !mHours.lit(world.getTimeStamp().getHour()))
                    return;
                if ((node->getBound().center() - cv->getEyeLocal()).length2() > sNightWindowReach * sNightWindowReach)
                    return;
                traverse(node, cv);
            }

        private:
            WindowLights::NightHours mHours;
        };

        class FindNightDaySwitch : public osg::NodeVisitor
        {
        public:
            FindNightDaySwitch()
                : osg::NodeVisitor(TRAVERSE_ALL_CHILDREN)
            {
            }

            void apply(osg::Switch& node) override
            {
                if (!mFound && node.getName() == Constants::NightDayLabel)
                    mFound = &node;
                traverse(node);
            }

            osg::Switch* mFound = nullptr;
        };
    }

    namespace
    {
        // a number in [0, 1) from a seed, the seed moved on
        float nextUnit(std::uint32_t& seed)
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            return static_cast<float>(seed % 10000u) / 10000.f;
        }

        std::uint32_t placeSeed(const osg::Vec3f& position)
        {
            std::uint32_t seed = static_cast<std::uint32_t>(std::lround(position.x())) * 73856093u
                ^ static_cast<std::uint32_t>(std::lround(position.y())) * 19349663u
                ^ static_cast<std::uint32_t>(std::lround(position.z())) * 83492791u;
            nextUnit(seed);
            return seed;
        }

        // hours past noon of the night's first day: 21:00 is 21, 2:00 is 26; 48 never
        constexpr float sNever = 48.f;
        // a window's door: the nearest leading inside within this distance
        constexpr float sDoorReach = 1600.f;
        // people disabled this close to a building's door count as home (NPC Schedule sends them home at night by
        // walking them to their door and disabling them there)
        constexpr float sHomeReach = 500.f;

        // The people behind a building's door and what the building is.
        struct Household
        {
            enum class Kind
            {
                Unknown,
                Empty,
                AllNight,
                Lit, // until mBedtime, and again from mRising
            };
            ESM::RefId mCell;
            osg::Vec3f mDoor; // outside: the door the first window found
            ESM::RefId mWorldspace;
            Kind mKind = Kind::Unknown;
            float mBedtime = sNever;
            float mRising = sNever;
        };

        std::map<ESM::RefId, std::shared_ptr<Household>> sHouseholds;
        std::deque<std::weak_ptr<WindowLights::WindowSchedule>> sWaiting;
        std::deque<std::weak_ptr<Household>> sToCount;
        int sCountedHour = -1;

        bool containsAny(std::string_view name, std::initializer_list<std::string_view> words)
        {
            for (std::string_view word : words)
                if (name.find(word) != std::string_view::npos)
                    return true;
            return false;
        }

        // A sewer, a cave, a mine or a tomb: a word of the last part of the cell's name ("Balmora, Labor Town Sewers",
        // not "Shulk Egg Mine, Miner's Shack").
        bool isUnderground(std::string_view cellName)
        {
            static const std::set<std::string, std::less<>> words = { "sewer", "sewers", "cave", "caves", "grotto",
                "mine", "tomb", "crypt", "barrow", "ruin", "ruins", "catacomb", "catacombs", "underworks", "canalworks",
                "cistern", "waterworks", "dungeon" };
            const std::size_t comma = cellName.rfind(',');
            const std::string last
                = Misc::StringUtils::lowerCase(comma == std::string_view::npos ? cellName : cellName.substr(comma + 1));
            std::string word;
            for (char c : last + ' ')
            {
                if (std::isalnum(static_cast<unsigned char>(c)) || c == '\'')
                    word += c;
                else
                {
                    if (words.contains(word))
                        return true;
                    word.clear();
                }
            }
            return false;
        }

        // Counts who is in the interior now (its own people and anyone moved in, alive and enabled) and what they do.
        void count(Household& household)
        {
            MWWorld::CellStore* cell = MWBase::Environment::get().getWorldModel()->findCell(household.mCell, false);
            if (cell == nullptr)
                return;
            if (cell->getState() != MWWorld::CellStore::State_Loaded)
                cell->load();
            int people = 0;
            bool publican = false;
            bool trader = false;
            cell->forEachType<ESM::NPC>([&](const MWWorld::Ptr& npc) {
                if (!npc.getRefData().isEnabled())
                    return true;
                // an NPC never met has no stats yet: alive
                if (npc.getRefData().getCustomData() != nullptr && npc.getClass().getCreatureStats(npc).isDead())
                    return true;
                ++people;
                const ESM::NPC* record = npc.get<ESM::NPC>()->mBase;
                if (record->mClass == ESM::RefId::stringRefId("publican"))
                    publican = true;
                if (record->mAiData.mServices & ESM::NPC::AllItems)
                    trader = true;
                return true;
            });
            // and those sent home at their door
            const ESM::ExteriorCellLocation outside
                = ESM::positionToExteriorCellLocation(household.mDoor.x(), household.mDoor.y(), household.mWorldspace);
            MWWorld::WorldModel& model = *MWBase::Environment::get().getWorldModel();
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                {
                    MWWorld::CellStore& near = model.getExterior(
                        ESM::ExteriorCellLocation(outside.mX + dx, outside.mY + dy, household.mWorldspace), false);
                    if (near.getState() != MWWorld::CellStore::State_Loaded)
                        continue;
                    near.forEachType<ESM::NPC>([&](const MWWorld::Ptr& npc) {
                        if (npc.getRefData().isEnabled()
                            || (npc.getRefData().getPosition().asVec3() - household.mDoor).length2()
                                > sHomeReach * sHomeReach)
                            return true;
                        if (npc.getRefData().getCustomData() != nullptr
                            && npc.getClass().getCreatureStats(npc).isDead())
                            return true;
                        ++people;
                        return true;
                    });
                }
            const std::string name = Misc::StringUtils::lowerCase(cell->getCell()->getNameId());
            std::uint32_t seed = static_cast<std::uint32_t>(std::hash<std::string>()(name)) | 1u;
            const float bed = nextUnit(seed);
            const float rise = nextUnit(seed);
            household.mBedtime = sNever;
            household.mRising = sNever;
            using Kind = Household::Kind;
            if (containsAny(name, { "temple", "shrine", "chapel", "cathedral", "fane" }))
                household.mKind = Kind::AllNight;
            else if (people == 0)
                household.mKind = Kind::Empty;
            else if (containsAny(name, { "fort", "barracks", "garrison", "watch", "guard" }))
                household.mKind = Kind::AllNight;
            else
            {
                household.mKind = Kind::Lit;
                if (publican || containsAny(name, { "tavern", " inn", "cornerclub", "club", "tradehouse" }))
                    household.mBedtime = 25.f + 1.5f * bed;
                else if (containsAny(name, { "guild", "college", "library", "office", "census" }))
                    household.mBedtime = 23.f + 1.5f * bed;
                else if (trader)
                {
                    household.mBedtime = 21.5f + 1.5f * bed;
                    if (rise < 0.3f)
                        household.mRising = 28.5f + rise / 0.3f;
                }
                else if (bed >= 0.1f)
                {
                    household.mBedtime = 21.f + 4.f * (bed - 0.1f) / 0.9f;
                    if (rise < 0.3f)
                        household.mRising = 28.f + 1.5f * rise / 0.3f;
                }
            }
            static const bool log = std::getenv("OPENMW_WINDOW_LOG") != nullptr;
            if (log)
                Log(Debug::Info) << "Windows of " << cell->getCell()->getNameId() << ": " << people << " inside"
                                 << (publican ? ", publican" : "") << (trader ? ", trader" : "") << ", kind "
                                 << static_cast<int>(household.mKind) << ", dark from " << household.mBedtime
                                 << ", lit again from " << household.mRising;
        }

        // The building behind the door nearest the window that leads inside.
        std::shared_ptr<Household> findHousehold(const osg::Vec3f& position, ESM::RefId worldspace)
        {
            MWWorld::WorldModel& model = *MWBase::Environment::get().getWorldModel();
            const ESM::ExteriorCellLocation centre
                = ESM::positionToExteriorCellLocation(position.x(), position.y(), worldspace);
            float nearest = sDoorReach * sDoorReach;
            ESM::RefId destination;
            osg::Vec3f doorPosition;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                {
                    MWWorld::CellStore& cell = model.getExterior(
                        ESM::ExteriorCellLocation(centre.mX + dx, centre.mY + dy, worldspace), false);
                    if (cell.getState() != MWWorld::CellStore::State_Loaded)
                        continue;
                    cell.forEachType<ESM::Door>([&](const MWWorld::Ptr& door) {
                        const MWWorld::CellRef& ref = door.getCellRef();
                        if (!ref.getTeleport() || ref.getDestCell().empty())
                            return true;
                        osg::Vec3f offset = door.getRefData().getPosition().asVec3() - position;
                        offset.z() = 0.f;
                        if (offset.length2() >= nearest)
                            return true;
                        const MWWorld::CellStore* inside = model.findCell(ref.getDestCell(), false);
                        if (inside == nullptr || inside->getCell()->isExterior())
                            return true;
                        // not a building with windows: a sewer, a cave or a tomb whose door is by a house
                        if (isUnderground(inside->getCell()->getNameId()))
                            return true;
                        nearest = offset.length2();
                        destination = ref.getDestCell();
                        doorPosition = door.getRefData().getPosition().asVec3();
                        return true;
                    });
                }
            if (destination.empty())
                return nullptr;
            std::shared_ptr<Household>& household = sHouseholds[destination];
            if (!household)
            {
                household = std::make_shared<Household>();
                household->mCell = destination;
                household->mDoor = doorPosition;
                household->mWorldspace = worldspace;
                sToCount.push_back(household);
            }
            return household;
        }
    }

    struct WindowLights::WindowSchedule
    {
        osg::Vec3f mPosition;
        ESM::RefId mWorldspace;
        // the window's own hours from its place, until its building is known
        float mBedtime = sNever;
        float mRising = sNever;
        // its room's share of the household's hours
        float mOffset = 0.f;
        std::shared_ptr<Household> mHousehold;
    };

    WindowLights::NightHours::NightHours(std::shared_ptr<WindowSchedule> schedule)
        : mSchedule(std::move(schedule))
    {
    }

    bool WindowLights::NightHours::lit(float hour) const
    {
        if (!mSchedule)
            return true;
        const float night = hour < 12.f ? hour + 24.f : hour;
        float bedtime = mSchedule->mBedtime;
        float rising = mSchedule->mRising;
        if (const Household* household = mSchedule->mHousehold.get(); household && household->mKind != Household::Kind::Unknown)
        {
            if (household->mKind == Household::Kind::Empty)
                return false;
            if (household->mKind == Household::Kind::AllNight)
                return true;
            bedtime = household->mBedtime + mSchedule->mOffset;
            rising = household->mRising + mSchedule->mOffset;
        }
        return night < bedtime || night >= rising;
    }

    float WindowLights::NightHours::bedtime() const
    {
        return mSchedule ? mSchedule->mBedtime : sNever;
    }

    std::pair<float, float> WindowLights::placeHours(const osg::Vec3f& position)
    {
        if (!Settings::game().mWindowBedtimes)
            return { sNever, sNever };
        std::uint32_t seed = placeSeed(position);
        const float bed = nextUnit(seed);
        const float rise = nextUnit(seed);
        return { bed >= 0.1f ? 21.f + 5.f * (bed - 0.1f) / 0.9f : sNever,
            rise < 0.3f ? 28.f + 1.5f * rise / 0.3f : sNever };
    }

    WindowLights::NightHours WindowLights::nightHours(const osg::Vec3f& position, ESM::RefId worldspace)
    {
        if (!Settings::game().mWindowBedtimes)
            return NightHours();
        auto schedule = std::make_shared<WindowSchedule>();
        schedule->mPosition = position;
        schedule->mWorldspace = worldspace;
        std::uint32_t seed = placeSeed(position);
        const float bed = nextUnit(seed);
        const float rise = nextUnit(seed);
        if (bed >= 0.1f)
            schedule->mBedtime = 21.f + 5.f * (bed - 0.1f) / 0.9f;
        if (rise < 0.3f)
            schedule->mRising = 28.f + 1.5f * rise / 0.3f;
        // rooms of a building go dark within forty minutes of one another
        schedule->mOffset = (nextUnit(seed) - 0.5f) * (2.f / 3.f);
        sWaiting.push_back(schedule);
        return NightHours(std::move(schedule));
    }

    void WindowLights::update()
    {
        if (!Settings::game().mWindowBedtimes)
            return;
        const MWWorld::TimeStamp now = MWBase::Environment::get().getWorld()->getTimeStamp();
        const int hour = now.getDay() * 24 + static_cast<int>(now.getHour());
        if (hour != sCountedHour)
        {
            sCountedHour = hour;
            for (const auto& [cell, household] : sHouseholds)
                sToCount.push_back(household);
        }
        while (!sWaiting.empty())
        {
            std::shared_ptr<WindowSchedule> schedule = sWaiting.front().lock();
            sWaiting.pop_front();
            if (!schedule)
                continue;
            schedule->mHousehold = findHousehold(schedule->mPosition, schedule->mWorldspace);
            break;
        }
        while (!sToCount.empty())
        {
            std::shared_ptr<Household> household = sToCount.front().lock();
            sToCount.pop_front();
            if (!household)
                continue;
            count(*household);
            break;
        }
    }

    void WindowLights::setDaylight(const osg::Vec3f& sun, float dimmer, float strength)
    {
        sSun = sun;
        sDimmer = dimmer;
        sStrength = strength;
    }

    void WindowLights::addWindowLight(osg::Group* objectRoot, const osg::Vec3f& position, std::string_view label)
    {
        FindNightDaySwitch findSwitch;
        objectRoot->accept(findSwitch);
        osg::Switch* nightDay = findSwitch.mFound;
        if (!nightDay)
            return;
        // the interior-day child: by name, else the third (Glow in the Dahrk's off, on, int-day)
        osg::Node* daylight = nullptr;
        for (unsigned int i = 0; i < nightDay->getNumChildren(); ++i)
            if (Misc::StringUtils::ciEqual(nightDay->getChild(i)->getName(), "int-day"))
                daylight = nightDay->getChild(i);
        if (!daylight && nightDay->getNumChildren() > 2)
            daylight = nightDay->getChild(2);
        if (!daylight)
            return;

        // the lit glass and rays: tinted by the daylight, the glass never below the off child's look of its texture
        osg::Node* unlit = nullptr;
        for (unsigned int i = 0; i < nightDay->getNumChildren(); ++i)
            if (Misc::StringUtils::ciEqual(nightDay->getChild(i)->getName(), "off"))
                unlit = nightDay->getChild(i);
        if (!unlit && nightDay->getNumChildren() > 0)
            unlit = nightDay->getChild(0);
        std::map<const osg::Image*, const SceneUtil::Material*> unlitByImage;
        if (unlit && unlit != daylight)
        {
            MaterialFinder unlitShapes;
            unlit->accept(unlitShapes);
            for (const MaterialFinder::Shape& shape : unlitShapes.mShapes)
                if (shape.mImage != nullptr)
                    unlitByImage[shape.mImage] = shape.mMaterial;
        }
        MaterialFinder litShapes;
        daylight->accept(litShapes);
        int tinted = 0;
        for (const MaterialFinder::Shape& shape : litShapes.mShapes)
        {
            const SceneUtil::Material* minimum = shape.mMaterial;
            if (auto found = unlitByImage.find(shape.mImage); shape.mImage != nullptr && found != unlitByImage.end())
                minimum = found->second;
            osg::ref_ptr<WindowGlowUpdater> glow = new WindowGlowUpdater(shape.mMaterial, minimum, shape.mRays);
            tinted += addGlow(*shape.mNode, glow);
        }

        osg::Group* parent = nullptr;
        SceneUtil::FindByNameVisitor findAttach("AttachLight");
        objectRoot->accept(findAttach);
        if (findAttach.mFoundNode)
            parent = findAttach.mFoundNode;
        else
        {
            WindowFinder finder(daylight);
            objectRoot->accept(finder);
            if (!finder.mAll.valid() || !finder.mGlass.valid())
                return;
            // Glow in the Dahrk's placement: 25% of the way from the object's centre towards the window
            const osg::Vec3f centre = finder.mAll.center();
            osg::ref_ptr<osg::MatrixTransform> attach
                = new osg::MatrixTransform(osg::Matrix::translate(centre + (finder.mGlass.center() - centre) * 0.25f));
            attach->setName("WindowLight");
            objectRoot->addChild(attach);
            parent = attach;
        }

        ESM::Light record;
        record.mData.mRadius = static_cast<int>(sWindowLightRadius);
        record.mData.mColor = 0xffffffff;
        record.mData.mFlags = 0;
        osg::ref_ptr<SceneUtil::LightSource> light
            = SceneUtil::createLightSource(SceneUtil::LightCommon(record), Mask_Lighting, false, osg::Vec4f(0, 0, 0, 1));
        light->setNodeMask(0);
        parent->addChild(light);
        const PlaceKey key{ static_cast<int>(std::lround(position.x())), static_cast<int>(std::lround(position.y())),
            static_cast<int>(std::lround(position.z())) };
        sPlaces[key].emplace_back(light.get());
        parent->addUpdateCallback(new WindowLightCallback(light, key));
        Log(Debug::Verbose) << "Window light for " << label << (findAttach.mFoundNode ? " at its AttachLight" : "")
                            << ", " << tinted << " of " << litShapes.mShapes.size() << " lit shapes tinted";
    }

    WindowLights::NightPanes WindowLights::findNightPanes(osg::Node& objectRoot)
    {
        NightPanes result;
        FindNightDaySwitch findSwitch;
        objectRoot.accept(findSwitch);
        osg::Switch* nightDay = findSwitch.mFound;
        if (!nightDay)
            return result;
        // the night child: by name, else the second (Glow in the Dahrk's off, on, int-day)
        osg::Node* night = nullptr;
        for (unsigned int i = 0; i < nightDay->getNumChildren(); ++i)
            if (Misc::StringUtils::ciEqual(nightDay->getChild(i)->getName(), "on"))
                night = nightDay->getChild(i);
        if (!night && nightDay->getNumChildren() > 1)
            night = nightDay->getChild(1);
        if (!night)
            return result;
        PaneFinder finder(night);
        objectRoot.accept(finder);
        if (!finder.mUnlit.empty())
        {
            const auto end = std::remove_if(finder.mPanes.begin(), finder.mPanes.end(),
                [&](const osg::BoundingBox& pane) { return coveredShare(pane, finder.mUnlit) >= sNightPaneCovered; });
            result.mShuttered = static_cast<int>(finder.mPanes.end() - end);
            finder.mPanes.erase(end, finder.mPanes.end());
        }
        result.mObject = finder.mAll;
        result.mPanes = static_cast<int>(finder.mPanes.size());
        result.mUnlitShapes = finder.mDark;
        result.mBrightest = finder.mBrightest;
        if (!finder.mAll.valid())
            return result;

        // panes close together share a light; the biggest groups first
        std::vector<int> counts;
        for (const osg::BoundingBox& pane : finder.mPanes)
        {
            auto near = std::find_if(result.mGroups.begin(), result.mGroups.end(),
                [&](const osg::BoundingBox& group) { return (group.center() - pane.center()).length() < sNightWindowGroup; });
            if (near == result.mGroups.end())
            {
                result.mGroups.push_back(pane);
                counts.push_back(1);
            }
            else
            {
                near->expandBy(pane);
                ++counts[near - result.mGroups.begin()];
            }
        }
        std::vector<std::size_t> order(result.mGroups.size());
        for (std::size_t k = 0; k < order.size(); ++k)
            order[k] = k;
        std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) { return counts[a] > counts[b]; });
        std::vector<osg::BoundingBox> sorted;
        for (std::size_t k : order)
            sorted.push_back(result.mGroups[k]);
        result.mGroups = std::move(sorted);

        // the lit glass's colour: its textures, sampled across, at full brightness (the glow sets how bright)
        osg::Vec3f sum;
        int samples = 0;
        for (const osg::Image* image : finder.mGlassImages)
        {
            if (image->data() == nullptr || image->s() == 0 || image->t() == 0)
                continue;
            for (int u = 1; u <= 3; ++u)
                for (int v = 1; v <= 3; ++v)
                {
                    const osg::Vec4f colour = image->getColor(osg::Vec2f(u / 4.f, v / 4.f));
                    sum += osg::Vec3f(colour.r(), colour.g(), colour.b());
                    ++samples;
                }
        }
        // candlelight through glass of that hue (grey glass: candlelight), at full brightness
        osg::Vec3f colour = sNightWindowColour;
        if (samples > 0)
        {
            const float glassBrightest = std::max({ sum.x(), sum.y(), sum.z() });
            if (glassBrightest > 0.f)
            {
                const osg::Vec3f glass = sum / glassBrightest;
                colour = osg::Vec3f(colour.x() * glass.x(), colour.y() * glass.y(), colour.z() * glass.z());
            }
        }
        const float brightest = std::max({ colour.x(), colour.y(), colour.z() });
        result.mColour = brightest > 0.f ? colour / brightest : sNightWindowColour;
        return result;
    }

    void WindowLights::addNightWindowLights(osg::Group* objectRoot, std::string_view label, const NightHours& hours)
    {
        NightPanes panes = findNightPanes(*objectRoot);
        if (!panes.mObject.valid() || panes.mGroups.empty())
        {
            if (panes.mUnlitShapes > 0)
                Log(Debug::Verbose) << "No night window light for " << label << ": " << panes.mShuttered
                                    << " glowing panes shuttered, " << panes.mUnlitShapes
                                    << " unlit shapes (brightest emission " << panes.mBrightest << ")";
            return;
        }
        if (panes.mGroups.size() > sNightWindowMaxLights)
            panes.mGroups.resize(sNightWindowMaxLights);
        struct Group
        {
            osg::BoundingBox mBox;
        };
        std::vector<Group> groups;
        for (const osg::BoundingBox& box : panes.mGroups)
            groups.push_back({ box });
        const osg::Vec3f centre = panes.mObject.center();
        const float strength = Settings::shaders().mNightWindowLight;
        for (const Group& group : groups)
        {
            // outside the glass, away from the object's centre, a little below the window's middle
            osg::Vec3f outward = group.mBox.center() - centre;
            outward.z() = 0.f;
            if (outward.length2() > 1.f)
                outward.normalize();
            const osg::Vec3f position = group.mBox.center() + outward * sNightWindowOutside
                - osg::Vec3f(0.f, 0.f, group.mBox.zMax() - group.mBox.zMin()) * 0.25f;
            osg::ref_ptr<osg::MatrixTransform> attach = new osg::MatrixTransform(osg::Matrix::translate(position));
            attach->setName("NightWindowLight");
            attach->addCullCallback(new NightWindowCull(hours));
            objectRoot->addChild(attach);

            ESM::Light record;
            record.mData.mRadius = static_cast<int>(sNightWindowRadius);
            record.mData.mColor = 0xffffffff;
            record.mData.mFlags = 0;
            osg::ref_ptr<SceneUtil::LightSource> light = SceneUtil::createLightSource(
                SceneUtil::LightCommon(record), Mask_Lighting, false, osg::Vec4f(0, 0, 0, 1));
            light->setName(std::string(sNightWindowLightName));
            for (osg::Callback* callback = light->getUpdateCallback(); callback != nullptr;
                 callback = callback->getNestedCallback())
                if (auto* controller = dynamic_cast<SceneUtil::LightController*>(callback))
                {
                    const osg::Vec4f colour(sNightWindowColour * strength, 1.f);
                    controller->setDiffuse(colour);
                    controller->setSpecular(colour);
                }
            attach->addChild(light);
        }
        Log(Debug::Verbose) << "Night window lights for " << label << ": " << groups.size() << " from "
                            << panes.mPanes << " glowing panes (" << panes.mShuttered << " shuttered, "
                            << panes.mUnlitShapes << " unlit shapes), lit until " << hours.bedtime();
    }
}
