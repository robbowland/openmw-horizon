#include "layers.hpp"

#include <cmath>

#include <components/debug/debuglog.hpp>
#include <components/myguiplatform/myguirendermanager.hpp>
#include <components/myguiplatform/rendertargetlayer.hpp>

namespace LuaUi
{
    size_t Layer::indexOf(std::string_view name)
    {
        for (size_t i = 0; i < count(); i++)
            if (at(i)->getName() == name)
                return i;
        return count();
    }

    void Layer::insert(size_t index, std::string_view name, Options options)
    {
        if (index > count())
            throw std::logic_error("Invalid layer index");
        if (indexOf(name) < count())
            Log(Debug::Error) << "Layer \"" << name << "\" already exists";
        else
        {
            auto layer = MyGUI::LayerManager::getInstance().createLayerAt(std::string(name), "OverlappedLayer", index);
            auto overlappedLayer = dynamic_cast<MyGUI::OverlappedLayer*>(layer);
            overlappedLayer->setPick(options.mInteractive);
        }
    }

    void Layer::insertRenderTarget(size_t index, std::string_view name, const osg::Vec2f& size, float texelScale)
    {
        if (index > count())
            throw std::logic_error("Invalid layer index");
        if (indexOf(name) < count())
            return; // MyGUI cannot destroy layers: a script that runs again keeps the first one
        auto layer = MyGUI::LayerManager::getInstance().createLayerAt(std::string(name), "RenderTargetLayer", index);
        auto targetLayer = dynamic_cast<MyGUIPlatform::RenderTargetLayer*>(layer);
        if (!targetLayer)
            throw std::logic_error("RenderTargetLayer is not registered");
        targetLayer->setPick(true);
        const MyGUI::IntSize units(static_cast<int>(std::lround(size.x())), static_cast<int>(std::lround(size.y())));
        MyGUIPlatform::RenderManager::getInstance().createLayerTarget(*targetLayer, units, texelScale);
    }
}
