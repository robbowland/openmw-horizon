#include "rendertargetlayer.hpp"

namespace MyGUIPlatform
{
    void RenderTargetLayer::renderToTarget(MyGUI::IRenderTarget* /*target*/, bool /*update*/) {}

    void RenderTargetLayer::renderOwn(MyGUI::IRenderTarget* target, bool update)
    {
        MyGUI::OverlappedLayer::renderToTarget(target, update);
    }

    MyGUI::ILayerItem* RenderTargetLayer::getLayerItemByPoint(int /*left*/, int /*top*/) const
    {
        // Screen points do not map to the layer until its surface can be picked.
        return nullptr;
    }

    void RenderTargetLayer::resizeView(const MyGUI::IntSize& /*viewSize*/)
    {
        // The layer keeps its own size: it is the texture's, not the screen's.
    }
}
