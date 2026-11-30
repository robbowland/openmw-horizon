#ifndef OPENMW_COMPONENTS_MYGUIPLATFORM_MYGUIRENDERMANAGER_H
#define OPENMW_COMPONENTS_MYGUIPLATFORM_MYGUIRENDERMANAGER_H

#include <MyGUI_RenderManager.h>

#include <osg/Matrixd>
#include <osg/Vec2f>
#include <osg/Vec3d>
#include <osg/observer_ptr>
#include <osg/NodeCallback>
#include <osg/ref_ptr>

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace Resource
{
    class ImageManager;
}

namespace Shader
{
    class ShaderManager;
}

namespace osgViewer
{
    class Viewer;
}

namespace osg
{
    class Node;
    class Group;
    class Camera;
    class RenderInfo;
    class StateSet;
    class Texture2D;
}

namespace MyGUIPlatform
{

    class Drawable;
    class OSGTexture;
    class RenderManager;
    class RenderTargetLayer;

    /// Draws one RenderTargetLayer into a texture, with its own pre-render camera and draw calls, instead of the
    /// screen; the texture is registered as a GUI texture named `rendertarget/<layer name>` (lower case).
    class LayerRenderTarget : public MyGUI::IRenderTarget
    {
    public:
        /// @param units The layer's size in layer units.
        /// @param texelScale Texture pixels per layer unit.
        LayerRenderTarget(
            RenderManager& parent, RenderTargetLayer& layer, const MyGUI::IntSize& units, float texelScale);
        ~LayerRenderTarget();

        void begin() override;
        void end() override;
        void doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count) override;
        const MyGUI::RenderTargetInfo& getInfo() const override { return mInfo; }

        osg::Texture2D* getTexture() const;
        const MyGUI::IntSize& getUnits() const { return mUnits; }
        const std::string& getTextureName() const { return mTextureName; }

        /// Stops drawing (and so costs nothing) while disabled; the texture keeps its last image.
        void setEnabled(bool enabled);

        /// The mesh the layer is shown on (addVfx renderTarget): the screen's points are traced onto it.
        void setSurface(osg::Node* surface);
        /// Screen input reaches the layer's widgets where the surface is under the cursor.
        void setInputEnabled(bool enabled) { mInputEnabled = enabled; }
        bool getInputEnabled() const { return mInputEnabled; }
        /// The layer point under the GUI point (x, y) when the surface is under it; with `extrapolate` also off it,
        /// on the plane of the last hit (a drag carried past the edge).
        std::optional<MyGUI::IntPoint> pick(int x, int y, bool extrapolate) const;

        /*internal:*/
        void collectDrawCalls();
        /// Drawn only while its surface is shown (see the definition); once a frame.
        void updateEnabled();

    private:
        RenderManager& mParent;
        RenderTargetLayer& mLayer;
        MyGUI::IntSize mUnits;
        MyGUI::RenderTargetInfo mInfo;
        std::string mTextureName;
        osg::ref_ptr<Drawable> mDrawable;
        osg::ref_ptr<osg::Camera> mCamera;
        osg::ref_ptr<osg::Texture2D> mTexture;
        bool mUpdate = true;

        bool mInputEnabled = false;
        bool mEnabled = true;
        std::chrono::steady_clock::time_point mSurfaceSet;
        osg::observer_ptr<osg::Node> mSurface;
        osg::ref_ptr<osg::NodeCallback> mSurfaceCull;
        // the last triangle hit, in the surface's frame, with its texture coordinates
        struct Triangle
        {
            std::array<osg::Vec3d, 3> mVertices;
            std::array<osg::Vec2f, 3> mUvs;
        };
        mutable std::optional<Triangle> mLastHit;
    };

    class RenderManager : public MyGUI::RenderManager, public MyGUI::IRenderTarget
    {
        osg::ref_ptr<osgViewer::Viewer> mViewer;
        osg::ref_ptr<osg::Group> mSceneRoot;
        osg::ref_ptr<Drawable> mDrawable;
        Resource::ImageManager* mImageManager;

        MyGUI::IntSize mViewSize;
        bool mUpdate;
        MyGUI::VertexColourType mVertexFormat;
        MyGUI::RenderTargetInfo mInfo;

        std::map<std::string, OSGTexture> mTextures;

        bool mIsInitialise;

        osg::ref_ptr<osg::Camera> mGuiRoot;

        float mInvScalingFactor;

        osg::StateSet* mInjectState;

        std::map<std::string, std::unique_ptr<LayerRenderTarget>, std::less<>> mLayerTargets;

    public:
        RenderManager(osgViewer::Viewer* viewer, osg::Group* sceneroot, Resource::ImageManager* imageManager,
            float scalingFactor);
        virtual ~RenderManager();

        void initialise();
        void shutdown();

        void enableShaders(Shader::ShaderManager& shaderManager);

        osg::Camera* getCamera() const { return mGuiRoot.get(); }

        static RenderManager& getInstance() { return *getInstancePtr(); }
        static RenderManager* getInstancePtr()
        {
            return static_cast<RenderManager*>(MyGUI::RenderManager::getInstancePtr());
        }

        bool checkTexture(MyGUI::ITexture* texture) override;

        /** @see RenderManager::getViewSize */
        const MyGUI::IntSize& getViewSize() const override { return mViewSize; }

        /** @see RenderManager::getVertexFormat */
        MyGUI::VertexColourType getVertexFormat() const override { return mVertexFormat; }

        /** @see RenderManager::isFormatSupported */
        bool isFormatSupported(MyGUI::PixelFormat format, MyGUI::TextureUsage usage) override;

        /** @see RenderManager::createVertexBuffer */
        MyGUI::IVertexBuffer* createVertexBuffer() override;
        /** @see RenderManager::destroyVertexBuffer */
        void destroyVertexBuffer(MyGUI::IVertexBuffer* buffer) override;

        /** @see RenderManager::createTexture */
        MyGUI::ITexture* createTexture(const std::string& name) override;
        /** @see RenderManager::destroyTexture */
        void destroyTexture(MyGUI::ITexture* texture) override;
        /** @see RenderManager::getTexture */
        MyGUI::ITexture* getTexture(const std::string& name) override;
        /// Registers an existing texture (a render target) under a name, so that widgets can refer to it by name.
        MyGUI::ITexture* registerTexture(const std::string& name, osg::Texture2D* texture, osg::StateSet* injectState);

        // Called by the update traversal
        void update();

        // Called by the cull traversal
        /** @see IRenderTarget::begin */
        void begin() override;
        /** @see IRenderTarget::end */
        void end() override;
        /** @see IRenderTarget::doRender */
        void doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count) override;

        /** specify a StateSet to inject for rendering. The StateSet will be used by future doRender calls until you
         * reset it to nullptr again. */
        void setInjectState(osg::StateSet* stateSet);

        /** @see IRenderTarget::getInfo */
        const MyGUI::RenderTargetInfo& getInfo() const override { return mInfo; }

        void setViewSize(int width, int height) override;

        void registerShader(const std::string& shaderName, const std::string& vertexProgramFile,
            const std::string& fragmentProgramFile) override;

        /// Draws `layer` into a texture from now on (see LayerRenderTarget). One target per layer: a second call for
        /// the same layer returns the first target.
        LayerRenderTarget* createLayerTarget(RenderTargetLayer& layer, const MyGUI::IntSize& units, float texelScale);
        /// The target drawing the layer named `layerName`, or nullptr.
        LayerRenderTarget* getLayerTarget(std::string_view layerName) const;
        /// Whether any layer target takes screen input (through the mesh showing it).
        bool hasInputTargets() const;

        /*internal:*/

        void collectDrawCalls();

        /// Adds a draw call for `buffer` to `drawable` (the screen's or a layer target's).
        void addBatch(Drawable& drawable, MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count);

        /// The GUI program and its uniforms, shared by the layer targets' draw calls.
        osg::StateSet* getDrawStateSet() const;

        osg::Group* getSceneRoot() const { return mSceneRoot.get(); }
    };

}

#endif
