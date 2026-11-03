#include "windowlights.hpp"

#include <cmath>
#include <map>
#include <tuple>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/Switch>
#include <osg/observer_ptr>

#include <components/debug/debuglog.hpp>
#include <components/esm3/loadligh.hpp>
#include <components/misc/constants.hpp>
#include <components/misc/strings/algorithm.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/lightcontroller.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/lightutil.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/sceneutil/visitor.hpp>

#include "vismask.hpp"

namespace MWRender
{
    namespace
    {
        osg::Vec4f sDaylight;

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
                const bool on = sDaylight.r() + sDaylight.g() + sDaylight.b() > 0.003f && firstAtPlace(mKey, mLight);
                mLight->setNodeMask(on ? Mask_Lighting : 0);
                if (on && mController != nullptr)
                {
                    mController->setDiffuse(sDaylight);
                    mController->setSpecular(sDaylight);
                }
                traverse(node, nv);
            }

        private:
            SceneUtil::LightSource* mLight;
            SceneUtil::LightController* mController = nullptr;
            PlaceKey mKey;
        };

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

    void WindowLights::setDaylight(const osg::Vec4f& colour)
    {
        sDaylight = colour;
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
        Log(Debug::Verbose) << "Window light for " << label << (findAttach.mFoundNode ? " at its AttachLight" : "");
    }
}
