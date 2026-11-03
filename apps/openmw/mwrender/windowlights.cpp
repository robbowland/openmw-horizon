#include "windowlights.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <tuple>
#include <vector>

#include <osg/MatrixTransform>
#include <osg/Switch>
#include <osg/Texture>
#include <osg/observer_ptr>

#include <components/debug/debuglog.hpp>
#include <components/esm3/loadligh.hpp>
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
}
