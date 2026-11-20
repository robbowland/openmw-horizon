#include "myguirendermanager.hpp"

#include <MyGUI_Timer.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <functional>

#include <osg/BlendFunc>
#include <osg/Geometry>
#include <osgUtil/CullVisitor>
#include <osgUtil/IntersectionVisitor>
#include <osgUtil/LineSegmentIntersector>
#include <osg/Camera>
#include <osg/Drawable>
#include <osg/Texture2D>
#include <osg/Viewport>

#include <osgViewer/Viewer>

#include <osgGA/GUIEventHandler>

#include <components/misc/constants.hpp>
#include <components/resource/imagemanager.hpp>
#include <components/sceneutil/nodecallback.hpp>
#include <components/shader/shadermanager.hpp>

#include "myguitexture.hpp"
#include "rendertargetlayer.hpp"

#define MYGUI_PLATFORM_LOG_SECTION "Platform"
#define MYGUI_PLATFORM_LOG(level, text) MYGUI_LOGGING(MYGUI_PLATFORM_LOG_SECTION, level, text)

#define MYGUI_PLATFORM_EXCEPT(dest)                                                                                    \
    do                                                                                                                 \
    {                                                                                                                  \
        MYGUI_PLATFORM_LOG(Critical, dest);                                                                            \
        std::ostringstream stream;                                                                                     \
        stream << dest << "\n";                                                                                        \
        MYGUI_BASE_EXCEPT(stream.str().c_str(), "MyGUI");                                                              \
    } while (0)

#define MYGUI_PLATFORM_ASSERT(exp, dest)                                                                               \
    do                                                                                                                 \
    {                                                                                                                  \
        if (!(exp))                                                                                                    \
        {                                                                                                              \
            MYGUI_PLATFORM_LOG(Critical, dest);                                                                        \
            std::ostringstream stream;                                                                                 \
            stream << dest << "\n";                                                                                    \
            MYGUI_BASE_EXCEPT(stream.str().c_str(), "MyGUI");                                                          \
        }                                                                                                              \
    } while (0)

namespace MyGUIPlatform
{

    class Drawable : public osg::Drawable
    {
        std::function<void()> mCollect;
        MyGUIPlatform::RenderManager* mUpdater;
        osg::ref_ptr<osg::StateSet> mStateSet;

    public:
        // Stage 0: update widget animations and controllers. Run during the Update traversal.
        class FrameUpdate : public SceneUtil::NodeCallback<FrameUpdate>
        {
        public:
            FrameUpdate()
                : mRenderManager(nullptr)
            {
            }

            void setRenderManager(MyGUIPlatform::RenderManager* renderManager) { mRenderManager = renderManager; }

            void operator()(osg::Node*, osg::NodeVisitor*) { mRenderManager->update(); }

        private:
            MyGUIPlatform::RenderManager* mRenderManager;
        };

        // Stage 1: collect draw calls. Run during the Cull traversal.
        class CollectDrawCalls : public SceneUtil::NodeCallback<CollectDrawCalls>
        {
        public:
            explicit CollectDrawCalls(std::function<void()> collect)
                : mCollect(std::move(collect))
            {
            }

            void operator()(osg::Node*, osg::NodeVisitor*)
            {
                if (mCollect)
                    mCollect();
            }

        private:
            std::function<void()> mCollect;
        };

        // Stage 2: execute the draw calls. Run during the Draw traversal. May run in parallel with the update traversal
        // of the next frame.
        void drawImplementation(osg::RenderInfo& renderInfo) const override
        {
            osg::State* state = renderInfo.getState();

            state->pushStateSet(mStateSet);
            if (mOwnStateSet)
                state->pushStateSet(mOwnStateSet);
            state->apply();

            state->disableAllVertexArrays();
            state->setClientActiveTextureUnit(0);
            glEnableClientState(GL_VERTEX_ARRAY);
            glEnableClientState(GL_TEXTURE_COORD_ARRAY);
            glEnableClientState(GL_COLOR_ARRAY);

            mReadFrom = (mReadFrom + 1) % sNumBuffers;
            const std::vector<Batch>& vec = mBatchVector[mReadFrom];
            for (std::vector<Batch>::const_iterator it = vec.begin(); it != vec.end(); ++it)
            {
                const Batch& batch = *it;
                osg::VertexBufferObject* vbo = batch.mVertexBuffer;

                if (batch.mStateSet)
                {
                    state->pushStateSet(batch.mStateSet);
                    state->apply();
                }

                // A GUI element without an associated texture would be extremely rare.
                // It is worth it to use a dummy 1x1 black texture sampler instead of either adding a conditional or
                // relinking shaders.
                osg::Texture2D* texture = batch.mTexture;
                if (texture)
                    state->applyTextureAttribute(0, texture);
                else
                    state->applyTextureAttribute(0, mDummyTexture);

                osg::GLBufferObject* bufferobject = state->isVertexBufferObjectSupported()
                    ? vbo->getOrCreateGLBufferObject(state->getContextID())
                    : nullptr;
                if (bufferobject)
                {
                    state->bindVertexBufferObject(bufferobject);

                    glVertexPointer(3, GL_FLOAT, sizeof(MyGUI::Vertex), reinterpret_cast<char*>(0));
                    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(MyGUI::Vertex), reinterpret_cast<char*>(12));
                    glTexCoordPointer(2, GL_FLOAT, sizeof(MyGUI::Vertex), reinterpret_cast<char*>(16));
                }
                else
                {
                    glVertexPointer(3, GL_FLOAT, sizeof(MyGUI::Vertex),
                        reinterpret_cast<const char*>(vbo->getArray(0)->getDataPointer()));
                    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(MyGUI::Vertex),
                        reinterpret_cast<const char*>(vbo->getArray(0)->getDataPointer()) + 12);
                    glTexCoordPointer(2, GL_FLOAT, sizeof(MyGUI::Vertex),
                        reinterpret_cast<const char*>(vbo->getArray(0)->getDataPointer()) + 16);
                }

                glDrawArrays(GL_TRIANGLES, 0, static_cast<GLsizei>(batch.mVertexCount));

                if (batch.mStateSet)
                {
                    state->popStateSet();
                    state->apply();
                }
            }

            glDisableClientState(GL_VERTEX_ARRAY);
            glDisableClientState(GL_TEXTURE_COORD_ARRAY);
            glDisableClientState(GL_COLOR_ARRAY);

            if (mOwnStateSet)
                state->popStateSet();
            state->popStateSet();

            state->unbindVertexBufferObject();
            state->dirtyAllVertexArrays();
            state->disableAllVertexArrays();
        }

    public:
        /// @param collect Fills the draw calls, in the cull traversal.
        /// @param updater Runs MyGUI's frame update in the update traversal; only the screen's drawable has one.
        Drawable(std::function<void()> collect = {}, MyGUIPlatform::RenderManager* updater = nullptr)
            : mCollect(collect)
            , mUpdater(updater)
            , mWriteTo(0)
            , mReadFrom(0)
        {
            setSupportsDisplayList(false);

            setCullCallback(new CollectDrawCalls(std::move(collect)));

            if (mUpdater)
            {
                osg::ref_ptr<FrameUpdate> frameUpdate = new FrameUpdate;
                frameUpdate->setRenderManager(mUpdater);
                setUpdateCallback(frameUpdate);
            }

            mStateSet = new osg::StateSet;
            mStateSet->setMode(GL_DEPTH_TEST, osg::StateAttribute::OFF);
            mStateSet->setMode(GL_BLEND, osg::StateAttribute::ON);

            mDummyTexture = new osg::Texture2D;
            mDummyTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
            mDummyTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
            mDummyTexture->setInternalFormat(GL_RGB);
            mDummyTexture->setTextureSize(1, 1);
        }
        Drawable(const Drawable& copy, const osg::CopyOp& copyop = osg::CopyOp::SHALLOW_COPY)
            : osg::Drawable(copy, copyop)
            , mCollect(copy.mCollect)
            , mUpdater(copy.mUpdater)
            , mStateSet(copy.mStateSet)
            , mWriteTo(0)
            , mReadFrom(0)
            , mDummyTexture(copy.mDummyTexture)
            , mOwnStateSet(copy.mOwnStateSet)
        {
        }

        // Defines the necessary information for a draw call
        struct Batch
        {
            // May be empty
            osg::ref_ptr<osg::Texture2D> mTexture;

            osg::ref_ptr<osg::VertexBufferObject> mVertexBuffer;
            // need to hold on to this too as the mVertexBuffer does not hold a ref to its own array
            osg::ref_ptr<osg::Array> mArray;

            // optional
            osg::ref_ptr<osg::StateSet> mStateSet;

            size_t mVertexCount;
        };

        void addBatch(const Batch& batch) { mBatchVector[mWriteTo].push_back(batch); }

        void clear()
        {
            mWriteTo = (mWriteTo + 1) % sNumBuffers;
            mBatchVector[mWriteTo].clear();
        }

        osg::StateSet* getDrawableStateSet() { return mStateSet; }

        /// Draw with another drawable's state (the GUI program set on the screen's drawable).
        void shareDrawableStateSet(osg::StateSet* stateSet) { mStateSet = stateSet; }

        /// State applied over the shared state (a layer target's viewport: the GUI root's screen viewport would
        /// otherwise reach the draw calls).
        void setOwnStateSet(osg::StateSet* stateSet) { mOwnStateSet = stateSet; }

        META_Object(osgMyGUI, Drawable)

    private:
        // 2 would be enough in most cases, use 4 to get stereo working
        static const int sNumBuffers = 4;

        // double buffering approach, to avoid the need for synchronization with the draw thread
        std::vector<Batch> mBatchVector[sNumBuffers];

        int mWriteTo;
        mutable int mReadFrom;

        osg::ref_ptr<osg::Texture2D> mDummyTexture;
        osg::ref_ptr<osg::StateSet> mOwnStateSet;
    };

    class OSGVertexBuffer : public MyGUI::IVertexBuffer
    {
        osg::ref_ptr<osg::VertexBufferObject> mBuffer[2];
        osg::ref_ptr<osg::UByteArray> mVertexArray[2];

        size_t mNeedVertexCount;

        unsigned int mCurrentBuffer;
        bool mUsed; // has the mCurrentBuffer been submitted to the rendering thread

        void destroy();
        osg::UByteArray* create();

    public:
        OSGVertexBuffer();
        virtual ~OSGVertexBuffer() {}

        void markUsed();

        osg::Array* getVertexArray();
        osg::VertexBufferObject* getVertexBuffer();

        void setVertexCount(size_t count) override;
        size_t getVertexCount() const override;

        MyGUI::Vertex* lock() override;
        void unlock() override;
    };

    OSGVertexBuffer::OSGVertexBuffer()
        : mNeedVertexCount(0)
        , mCurrentBuffer(0)
        , mUsed(false)
    {
    }

    void OSGVertexBuffer::markUsed()
    {
        mUsed = true;
    }

    void OSGVertexBuffer::setVertexCount(size_t count)
    {
        if (count == mNeedVertexCount)
            return;

        mNeedVertexCount = count;
    }

    size_t OSGVertexBuffer::getVertexCount() const
    {
        return mNeedVertexCount;
    }

    MyGUI::Vertex* OSGVertexBuffer::lock()
    {
        if (mUsed)
        {
            mCurrentBuffer = (mCurrentBuffer + 1) % 2;
            mUsed = false;
        }
        osg::UByteArray* array = mVertexArray[mCurrentBuffer];
        if (!array)
        {
            array = create();
        }
        else if (array->size() != mNeedVertexCount * sizeof(MyGUI::Vertex))
        {
            array->resize(mNeedVertexCount * sizeof(MyGUI::Vertex));
        }

        return (MyGUI::Vertex*)&(*array)[0];
    }

    void OSGVertexBuffer::unlock()
    {
        mVertexArray[mCurrentBuffer]->dirty();
        mBuffer[mCurrentBuffer]->dirty();
    }

    osg::UByteArray* OSGVertexBuffer::create()
    {
        mVertexArray[mCurrentBuffer]
            = new osg::UByteArray(static_cast<unsigned int>(mNeedVertexCount * sizeof(MyGUI::Vertex)));

        mBuffer[mCurrentBuffer] = new osg::VertexBufferObject;
        mBuffer[mCurrentBuffer]->setDataVariance(osg::Object::DYNAMIC);
        mBuffer[mCurrentBuffer]->setUsage(GL_DYNAMIC_DRAW);
        // NB mBuffer does not own the array
        mBuffer[mCurrentBuffer]->setArray(0, mVertexArray[mCurrentBuffer].get());

        return mVertexArray[mCurrentBuffer];
    }

    osg::Array* OSGVertexBuffer::getVertexArray()
    {
        return mVertexArray[mCurrentBuffer];
    }

    osg::VertexBufferObject* OSGVertexBuffer::getVertexBuffer()
    {
        return mBuffer[mCurrentBuffer];
    }

    // ---------------------------------------------------------------------------

    RenderManager::RenderManager(
        osgViewer::Viewer* viewer, osg::Group* sceneroot, Resource::ImageManager* imageManager, float scalingFactor)
        : mViewer(viewer)
        , mSceneRoot(sceneroot)
        , mImageManager(imageManager)
        , mUpdate(false)
        , mIsInitialise(false)
        , mInvScalingFactor(1.f)
        , mInjectState(nullptr)
    {
        if (scalingFactor != 0.f)
            mInvScalingFactor = 1.f / scalingFactor;
    }

    RenderManager::~RenderManager()
    {
        MYGUI_PLATFORM_LOG(Info, "* Shutdown: " << getClassTypeName());

        mLayerTargets.clear();

        if (mGuiRoot.valid())
            mSceneRoot->removeChild(mGuiRoot.get());
        mGuiRoot = nullptr;
        mSceneRoot = nullptr;
        mViewer = nullptr;

        MYGUI_PLATFORM_LOG(Info, getClassTypeName() << " successfully shutdown");
        mIsInitialise = false;
    }

    void RenderManager::initialise()
    {
        MYGUI_PLATFORM_ASSERT(!mIsInitialise, getClassTypeName() << " initialised twice");
        MYGUI_PLATFORM_LOG(Info, "* Initialise: " << getClassTypeName());

        mVertexFormat = MyGUI::VertexColourType::ColourABGR;

        mUpdate = false;

        mDrawable = new Drawable([this] { collectDrawCalls(); }, this);

        osg::ref_ptr<osg::Camera> camera = new osg::Camera();
        camera->setReferenceFrame(osg::Transform::ABSOLUTE_RF);
        camera->setProjectionResizePolicy(osg::Camera::FIXED);
        camera->setProjectionMatrix(osg::Matrix::identity());
        camera->setViewMatrix(osg::Matrix::identity());
        camera->setRenderOrder(osg::Camera::POST_RENDER);
        camera->setClearMask(GL_NONE);
        mDrawable->setCullingActive(false);
        camera->addChild(mDrawable.get());

        mGuiRoot = camera;
        mSceneRoot->addChild(mGuiRoot.get());

        osg::ref_ptr<osg::Viewport> vp = mViewer->getCamera()->getViewport();
        setViewSize(static_cast<int>(vp->width()), static_cast<int>(vp->height()));

        MYGUI_PLATFORM_LOG(Info, getClassTypeName() << " successfully initialized");
        mIsInitialise = true;
    }

    void RenderManager::shutdown()
    {
        mLayerTargets.clear();
        mGuiRoot->removeChildren(0, mGuiRoot->getNumChildren());
        mSceneRoot->removeChild(mGuiRoot);
    }

    void RenderManager::enableShaders(Shader::ShaderManager& shaderManager)
    {
        auto program = shaderManager.getProgram("gui");

        mDrawable->getDrawableStateSet()->setAttributeAndModes(program, osg::StateAttribute::ON);
        mDrawable->getDrawableStateSet()->addUniform(new osg::Uniform("diffuseMap", 0));
    }

    MyGUI::IVertexBuffer* RenderManager::createVertexBuffer()
    {
        return new OSGVertexBuffer();
    }

    void RenderManager::destroyVertexBuffer(MyGUI::IVertexBuffer* buffer)
    {
        delete buffer;
    }

    void RenderManager::begin()
    {
        mDrawable->clear();
        // variance will be recomputed based on textures being rendered in this frame
        mDrawable->setDataVariance(osg::Object::STATIC);
    }

    void RenderManager::doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count)
    {
        addBatch(*mDrawable, buffer, texture, count);
    }

    void RenderManager::addBatch(Drawable& drawable, MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count)
    {
        Drawable::Batch batch;
        batch.mVertexCount = count;
        batch.mVertexBuffer = static_cast<OSGVertexBuffer*>(buffer)->getVertexBuffer();
        batch.mArray = static_cast<OSGVertexBuffer*>(buffer)->getVertexArray();
        static_cast<OSGVertexBuffer*>(buffer)->markUsed();

        if (OSGTexture* osgtexture = static_cast<OSGTexture*>(texture))
        {
            batch.mTexture = osgtexture->getTexture();
            if (batch.mTexture->getDataVariance() == osg::Object::DYNAMIC)
                drawable.setDataVariance(osg::Object::DYNAMIC); // only for this frame, reset in begin()
            if (!mInjectState && osgtexture->getInjectState())
                batch.mStateSet = osgtexture->getInjectState();
        }
        if (mInjectState)
            batch.mStateSet = mInjectState;

        drawable.addBatch(batch);
    }

    osg::StateSet* RenderManager::getDrawStateSet() const
    {
        return mDrawable->getDrawableStateSet();
    }

    LayerRenderTarget* RenderManager::createLayerTarget(
        RenderTargetLayer& layer, const MyGUI::IntSize& units, float texelScale)
    {
        const auto it = mLayerTargets.find(layer.getName());
        if (it != mLayerTargets.end())
            return it->second.get();
        auto target = std::make_unique<LayerRenderTarget>(*this, layer, units, texelScale);
        LayerRenderTarget* result = target.get();
        mLayerTargets.emplace(layer.getName(), std::move(target));
        registerTexture(result->getTextureName(), result->getTexture(), nullptr);
        return result;
    }

    bool RenderManager::hasInputTargets() const
    {
        for (const auto& [name, target] : mLayerTargets)
            if (target->getInputEnabled())
                return true;
        return false;
    }

    LayerRenderTarget* RenderManager::getLayerTarget(std::string_view layerName) const
    {
        const auto it = mLayerTargets.find(layerName);
        return it == mLayerTargets.end() ? nullptr : it->second.get();
    }

    // ---------------------------------------------------------------------------

    namespace
    {
        /// Records the surface's model-view and projection matrices in the scene camera's cull (first-person meshes
        /// have their own field of view and offset, so a world ray from the camera would miss them).
        class SurfaceCull : public osg::NodeCallback
        {
        public:
            void operator()(osg::Node* node, osg::NodeVisitor* nv) override
            {
                if (auto* cv = dynamic_cast<osgUtil::CullVisitor*>(nv))
                {
                    const osg::Camera* camera = cv->getCurrentCamera();
                    if (camera && camera->getName() == Constants::SceneCamera)
                    {
                        std::lock_guard lock(mMutex);
                        mModelView = *cv->getModelViewMatrix();
                        mProjection = *cv->getProjectionMatrix();
                        mValid = true;
                        mLastCull = std::chrono::steady_clock::now();
                    }
                }
                traverse(node, nv);
            }

            bool get(osg::Matrixd& modelView, osg::Matrixd& projection) const
            {
                std::lock_guard lock(mMutex);
                modelView = mModelView;
                projection = mProjection;
                return mValid;
            }

            /// When the scene camera last drew the surface.
            std::chrono::steady_clock::time_point lastCull() const
            {
                std::lock_guard lock(mMutex);
                return mLastCull;
            }

        private:
            mutable std::mutex mMutex;
            osg::Matrixd mModelView;
            osg::Matrixd mProjection;
            bool mValid = false;
            std::chrono::steady_clock::time_point mLastCull;
        };

        // Barycentric coordinates of `point` (on the triangle's plane) in triangle (a, b, c); may be outside it.
        osg::Vec3d barycentric(const osg::Vec3d& point, const osg::Vec3d& a, const osg::Vec3d& b, const osg::Vec3d& c)
        {
            const osg::Vec3d v0 = b - a, v1 = c - a, v2 = point - a;
            const double d00 = v0 * v0, d01 = v0 * v1, d11 = v1 * v1, d20 = v2 * v0, d21 = v2 * v1;
            const double denominator = d00 * d11 - d01 * d01;
            if (denominator == 0.0)
                return osg::Vec3d(1.0, 0.0, 0.0);
            const double v = (d11 * d20 - d01 * d21) / denominator;
            const double w = (d00 * d21 - d01 * d20) / denominator;
            return osg::Vec3d(1.0 - v - w, v, w);
        }
    }

    void LayerRenderTarget::setSurface(osg::Node* surface)
    {
        if (osg::ref_ptr<osg::Node> previous; mSurface.lock(previous) && mSurfaceCull)
            previous->removeCullCallback(mSurfaceCull);
        mSurface = surface;
        mSurfaceSet = std::chrono::steady_clock::now();
        mLastHit.reset();
        mSurfaceCull = new SurfaceCull;
        if (surface)
            surface->addCullCallback(mSurfaceCull);
    }

    std::optional<MyGUI::IntPoint> LayerRenderTarget::pick(int x, int y, bool extrapolate) const
    {
        osg::ref_ptr<osg::Node> surface;
        if (!mSurface.lock(surface) || !mSurfaceCull)
            return std::nullopt;
        osg::Group* group = surface->asGroup();
        if (!group)
            return std::nullopt;
        osg::Matrixd modelView, projection;
        if (!static_cast<const SurfaceCull*>(mSurfaceCull.get())->get(modelView, projection))
            return std::nullopt;
        osg::Matrixd inverseView, inverseProjection;
        if (!inverseView.invert(modelView) || !inverseProjection.invert(projection))
            return std::nullopt;

        // The ray from the eye through the cursor, in the surface's frame (any depth gives a point on it; the eye is
        // the view's origin, so reversed or infinite depth ranges do not matter).
        const MyGUI::IntSize& view = mParent.getViewSize();
        const double nx = 2.0 * (x + 0.5) / view.width - 1.0;
        const double ny = 1.0 - 2.0 * (y + 0.5) / view.height;
        const osg::Vec3d eyePoint = osg::Vec3d(nx, ny, 0.5) * inverseProjection;
        const osg::Vec3d origin = osg::Vec3d(0.0, 0.0, 0.0) * inverseView;
        osg::Vec3d direction = eyePoint * inverseView - origin;
        if (direction.normalize() == 0.0)
            return std::nullopt;

        const auto toLayer = [this](const osg::Vec2f& uv) {
            return MyGUI::IntPoint(static_cast<int>(std::floor(uv.x() * mUnits.width)),
                static_cast<int>(std::floor(uv.y() * mUnits.height)));
        };

        osg::ref_ptr<osgUtil::LineSegmentIntersector> intersector
            = new osgUtil::LineSegmentIntersector(osgUtil::Intersector::MODEL, origin, origin + direction * 1.0e5);
        osgUtil::IntersectionVisitor visitor(intersector.get());
        for (unsigned int i = 0; i < group->getNumChildren(); ++i)
            group->getChild(i)->accept(visitor);
        if (intersector->containsIntersections())
        {
            const osgUtil::LineSegmentIntersector::Intersection& hit = intersector->getFirstIntersection();
            const osg::Geometry* geometry = hit.drawable.valid() ? hit.drawable->asGeometry() : nullptr;
            const auto* vertices
                = geometry ? dynamic_cast<const osg::Vec3Array*>(geometry->getVertexArray()) : nullptr;
            const auto* uvs = geometry ? dynamic_cast<const osg::Vec2Array*>(geometry->getTexCoordArray(0)) : nullptr;
            if (vertices && uvs && hit.indexList.size() == 3 && hit.ratioList.size() == 3)
            {
                Triangle triangle;
                osg::Vec2f uv;
                for (size_t i = 0; i < 3; ++i)
                {
                    const unsigned int index = hit.indexList[i];
                    osg::Vec3d vertex = (*vertices)[index];
                    if (hit.matrix.valid())
                        vertex = vertex * (*hit.matrix);
                    triangle.mVertices[i] = vertex;
                    triangle.mUvs[i] = (*uvs)[index];
                    uv += (*uvs)[index] * static_cast<float>(hit.ratioList[i]);
                }
                mLastHit = triangle;
                return toLayer(uv);
            }
        }
        if (!extrapolate || !mLastHit)
            return std::nullopt;

        // Off the surface: the ray against the last hit's plane, with its texture mapping carried on.
        const Triangle& triangle = *mLastHit;
        osg::Vec3d normal = (triangle.mVertices[1] - triangle.mVertices[0]) ^ (triangle.mVertices[2] - triangle.mVertices[0]);
        const double facing = normal * direction;
        if (std::abs(facing) < 1.0e-9)
            return std::nullopt;
        const double distance = (normal * (triangle.mVertices[0] - origin)) / facing;
        if (distance <= 0.0)
            return std::nullopt;
        const osg::Vec3d weights
            = barycentric(origin + direction * distance, triangle.mVertices[0], triangle.mVertices[1], triangle.mVertices[2]);
        const osg::Vec2f uv = triangle.mUvs[0] * static_cast<float>(weights.x())
            + triangle.mUvs[1] * static_cast<float>(weights.y()) + triangle.mUvs[2] * static_cast<float>(weights.z());
        return toLayer(uv);
    }

    LayerRenderTarget::LayerRenderTarget(
        RenderManager& parent, RenderTargetLayer& layer, const MyGUI::IntSize& units, float texelScale)
        : mParent(parent)
        , mLayer(layer)
        , mUnits(std::max(units.width, 1), std::max(units.height, 1))
    {
        const int width = std::max(1, static_cast<int>(std::lround(mUnits.width * texelScale)));
        const int height = std::max(1, static_cast<int>(std::lround(mUnits.height * texelScale)));

        // MyGUI computes the vertices in normalised device coordinates from these (as for the screen, with the
        // layer's units as the view size), so the viewport alone scales them to the texture.
        mInfo.maximumDepth = 1;
        mInfo.hOffset = 0;
        mInfo.vOffset = 0;
        mInfo.aspectCoef = static_cast<float>(mUnits.height) / static_cast<float>(mUnits.width);
        mInfo.pixScaleX = 1.f / static_cast<float>(mUnits.width);
        mInfo.pixScaleY = 1.f / static_cast<float>(mUnits.height);

        std::string name = "rendertarget/" + layer.getName();
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
        mTextureName = std::move(name);

        mTexture = new osg::Texture2D;
        mTexture->setTextureSize(width, height);
        mTexture->setInternalFormat(GL_RGBA8);
        mTexture->setSourceFormat(GL_RGBA);
        mTexture->setSourceType(GL_UNSIGNED_BYTE);
        mTexture->setFilter(osg::Texture::MIN_FILTER, osg::Texture::LINEAR_MIPMAP_LINEAR);
        mTexture->setFilter(osg::Texture::MAG_FILTER, osg::Texture::LINEAR);
        mTexture->setWrap(osg::Texture::WRAP_S, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setWrap(osg::Texture::WRAP_T, osg::Texture::CLAMP_TO_EDGE);
        mTexture->setMaxAnisotropy(8.f);

        mDrawable = new Drawable([this] { collectDrawCalls(); }, nullptr);
        mDrawable->shareDrawableStateSet(parent.getDrawStateSet());
        mDrawable->setCullingActive(false);

        mCamera = new osg::Camera;
        mCamera->setName("GUI layer target " + layer.getName());
        mCamera->setReferenceFrame(osg::Transform::ABSOLUTE_RF);
        mCamera->setProjectionResizePolicy(osg::Camera::FIXED);
        // Row 0 of the texture is the layer's top (as an image's): MyGUI's vertices are flipped by the projection,
        // which gui.vert applies (the screen's GUI camera has identity matrices).
        mCamera->setProjectionMatrix(osg::Matrix::scale(1.0, -1.0, 1.0));
        mCamera->setViewMatrix(osg::Matrix::identity());
        mCamera->setRenderOrder(osg::Camera::PRE_RENDER);
        mCamera->setRenderTargetImplementation(osg::Camera::FRAME_BUFFER_OBJECT);
        mCamera->attach(osg::Camera::COLOR_BUFFER, mTexture.get(), 0, 0, true);
        mCamera->setImplicitBufferAttachmentMask(0, 0);
        mCamera->setClearMask(GL_COLOR_BUFFER_BIT);
        mCamera->setClearColor(osg::Vec4(0.f, 0.f, 0.f, 0.f));
        mCamera->setViewport(0, 0, width, height);
        osg::ref_ptr<osg::StateSet> drawState = new osg::StateSet;
        drawState->setAttribute(new osg::Viewport(0, 0, width, height),
            osg::StateAttribute::ON | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);
        mDrawable->setOwnStateSet(drawState);
        osg::StateSet* cameraState = mCamera->getOrCreateStateSet();
        // The flip reverses the quads' winding.
        cameraState->setMode(GL_CULL_FACE, osg::StateAttribute::OFF | osg::StateAttribute::OVERRIDE | osg::StateAttribute::PROTECTED);
        // Alpha is coverage: straight over-blending for colour, but the texture's alpha adds up as on paper.
        cameraState->setAttributeAndModes(
            new osg::BlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA),
            osg::StateAttribute::ON);
        mCamera->addChild(mDrawable.get());

        layer.setViewSize(mUnits);
        layer.setTarget(this);
        mParent.getSceneRoot()->addChild(mCamera.get());
    }

    LayerRenderTarget::~LayerRenderTarget()
    {
        setSurface(nullptr);
        mLayer.setTarget(nullptr);
        if (osg::Group* root = mParent.getSceneRoot())
            root->removeChild(mCamera.get());
    }

    osg::Texture2D* LayerRenderTarget::getTexture() const
    {
        return mTexture.get();
    }

    void LayerRenderTarget::setEnabled(bool enabled)
    {
        mCamera->setNodeMask(enabled ? ~0u : 0u);
    }

    void LayerRenderTarget::updateEnabled()
    {
        // drawn only while its surface is: attached just now, or drawn by the scene camera a moment ago (a surface out
        // of view, or none, costs nothing; coming back, the first frame shows the last image)
        const auto now = std::chrono::steady_clock::now();
        bool shown = false;
        if (osg::ref_ptr<osg::Node> surface; mSurface.lock(surface) && mSurfaceCull)
        {
            const auto last = std::max(static_cast<SurfaceCull*>(mSurfaceCull.get())->lastCull(), mSurfaceSet);
            shown = now - last < std::chrono::milliseconds(250);
        }
        if (shown == mEnabled)
            return;
        mEnabled = shown;
        setEnabled(shown);
        if (shown)
            mUpdate = true; // the layer changed unseen meanwhile: rebuild it whole
    }

    void LayerRenderTarget::begin()
    {
        mDrawable->clear();
        mDrawable->setDataVariance(osg::Object::STATIC);
    }

    void LayerRenderTarget::end() {}

    void LayerRenderTarget::doRender(MyGUI::IVertexBuffer* buffer, MyGUI::ITexture* texture, size_t count)
    {
        mParent.addBatch(*mDrawable, buffer, texture, count);
    }

    void LayerRenderTarget::collectDrawCalls()
    {
        begin();
        mLayer.renderOwn(this, mUpdate);
        end();
        mUpdate = false;
    }

    void RenderManager::setInjectState(osg::StateSet* stateSet)
    {
        mInjectState = stateSet;
    }

    void RenderManager::end() {}

    void RenderManager::update()
    {
        static MyGUI::Timer timer;
        static unsigned long lastLime = timer.getMilliseconds();
        unsigned long nowTime = timer.getMilliseconds();
        unsigned long time = nowTime - lastLime;

        onFrameEvent(static_cast<float>(static_cast<double>(time) / 1000));

        for (const auto& [name, target] : mLayerTargets)
            target->updateEnabled();

        lastLime = nowTime;
    }

    void RenderManager::collectDrawCalls()
    {
        begin();
        onRenderToTarget(this, mUpdate);
        end();

        mUpdate = false;
    }

    void RenderManager::setViewSize(int width, int height)
    {
        if (width < 1)
            width = 1;
        if (height < 1)
            height = 1;

        mGuiRoot->setViewport(0, 0, width, height);

        mViewSize.set(static_cast<int>(width * mInvScalingFactor), static_cast<int>(height * mInvScalingFactor));

        mInfo.maximumDepth = 1;
        mInfo.hOffset = 0;
        mInfo.vOffset = 0;
        mInfo.aspectCoef = float(mViewSize.height) / float(mViewSize.width);
        mInfo.pixScaleX = 1.0f / float(mViewSize.width);
        mInfo.pixScaleY = 1.0f / float(mViewSize.height);

        onResizeView(mViewSize);
        mUpdate = true;
    }

    bool RenderManager::isFormatSupported(MyGUI::PixelFormat /*format*/, MyGUI::TextureUsage /*usage*/)
    {
        return true;
    }

    MyGUI::ITexture* RenderManager::createTexture(const std::string& name)
    {
        const auto it = mTextures.insert_or_assign(name, OSGTexture(name, mImageManager)).first;
        return &it->second;
    }

    MyGUI::ITexture* RenderManager::registerTexture(
        const std::string& name, osg::Texture2D* texture, osg::StateSet* injectState)
    {
        const auto it = mTextures.insert_or_assign(name, OSGTexture(name, texture, injectState)).first;
        return &it->second;
    }

    void RenderManager::destroyTexture(MyGUI::ITexture* texture)
    {
        if (texture == nullptr)
            return;

        const auto item = mTextures.find(texture->getName());
        MYGUI_PLATFORM_ASSERT(item != mTextures.end(), "Texture '" << texture->getName() << "' not found");

        mTextures.erase(item);
    }

    MyGUI::ITexture* RenderManager::getTexture(const std::string& name)
    {
        if (name.empty())
            return nullptr;

        const auto item = mTextures.find(name);
        if (item == mTextures.end())
        {
            MyGUI::ITexture* tex = createTexture(name);
            tex->loadFromFile(name);
            return tex;
        }
        return &item->second;
    }

    bool RenderManager::checkTexture(MyGUI::ITexture* /*texture*/)
    {
        // We support external textures that aren't registered via this manager, so can't implement this method
        // sensibly.
        return true;
    }

    void RenderManager::registerShader(const std::string& /*shaderName*/, const std::string& /*vertexProgramFile*/,
        const std::string& /*fragmentProgramFile*/)
    {
        MYGUI_PLATFORM_LOG(Warning, "osgMyGUI::RenderManager::registerShader is not implemented");
    }

}
