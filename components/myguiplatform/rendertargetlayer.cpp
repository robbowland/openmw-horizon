#include "rendertargetlayer.hpp"

#include "myguirendermanager.hpp"

namespace MyGUIPlatform
{
    void RenderTargetLayer::renderToTarget(MyGUI::IRenderTarget* /*target*/, bool /*update*/) {}

    void RenderTargetLayer::renderOwn(MyGUI::IRenderTarget* target, bool update)
    {
        MyGUI::OverlappedLayer::renderToTarget(target, update);
    }

    MyGUI::ILayerItem* RenderTargetLayer::getLayerItemByPoint(int left, int top) const
    {
        if (!mTarget || !mTarget->getInputEnabled())
            return nullptr;
        const std::optional<MyGUI::IntPoint> point = mTarget->pick(left, top, false);
        if (!point)
            return nullptr;
        return MyGUI::OverlappedLayer::getLayerItemByPoint(point->left, point->top);
    }

    MyGUI::IntPoint RenderTargetLayer::getPosition(int left, int top) const
    {
        if (mTarget)
            if (const std::optional<MyGUI::IntPoint> point = mTarget->pick(left, top, true))
                return *point;
        return MyGUI::IntPoint(-100000, -100000);
    }

    void RenderTargetLayer::resizeView(const MyGUI::IntSize& /*viewSize*/)
    {
        // The layer keeps its own size: it is the texture's, not the screen's.
    }
}
