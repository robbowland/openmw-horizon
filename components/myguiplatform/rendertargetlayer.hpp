#ifndef OPENMW_COMPONENTS_MYGUIPLATFORM_RENDERTARGETLAYER
#define OPENMW_COMPONENTS_MYGUIPLATFORM_RENDERTARGETLAYER

#include <MyGUI_OverlappedLayer.h>

namespace MyGUIPlatform
{
    class LayerRenderTarget;

    /// @brief A layer drawn into a texture (LayerRenderTarget) instead of the screen, for UI shown on a mesh in the
    /// world (a held map's paper). Its size is fixed in layer units: screen resizes do not change it. It is never drawn
    /// in the screen pass, and it takes no screen input until the surface it is shown on can be picked.
    class RenderTargetLayer final : public MyGUI::OverlappedLayer
    {
    public:
        MYGUI_RTTI_DERIVED(RenderTargetLayer)

        /// The screen pass: nothing, the layer is drawn by its own target.
        void renderToTarget(MyGUI::IRenderTarget* target, bool update) override;

        /// Draws the layer's widgets into `target`, its LayerRenderTarget.
        void renderOwn(MyGUI::IRenderTarget* target, bool update);

        /// The widget under a screen point: the point traced onto the surface showing the layer (none off it, or
        /// while the target takes no input).
        MyGUI::ILayerItem* getLayerItemByPoint(int left, int top) const override;
        /// A screen point in layer coordinates, carried past the surface's edge (a drag).
        MyGUI::IntPoint getPosition(int left, int top) const override;

        void resizeView(const MyGUI::IntSize& viewSize) override;

        void setViewSize(const MyGUI::IntSize& size) { mViewSize = size; }
        void setTarget(const LayerRenderTarget* target) { mTarget = target; }

    private:
        const LayerRenderTarget* mTarget = nullptr;
    };
}

#endif
