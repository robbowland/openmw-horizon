#include "riggeometry.hpp"

#include <osg/GLExtensions>
#include <osg/MatrixTransform>

#include <osgUtil/CullVisitor>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <vector>

#include <components/debug/debuglog.hpp>
#include <components/misc/strings/algorithm.hpp>

#include "skeleton.hpp"
#include "util.hpp"

namespace SceneUtil
{
    namespace
    {
        // The product as osg::Matrixf gives it, by rows, which the compiler turns into vector instructions. OSG
        // multiplies element by element in a function of its library, and every bone of every skin needs it.
        osg::Matrixf multiply(const osg::Matrixf& left, const osg::Matrixf& right)
        {
            const float* a = left.ptr();
            const float* b = right.ptr();
            float result[16];
            for (int row = 0; row < 16; row += 4)
                for (int column = 0; column < 4; ++column)
                    result[row + column] = a[row] * b[column] + a[row + 1] * b[4 + column] + a[row + 2] * b[8 + column]
                        + a[row + 3] * b[12 + column];
            return osg::Matrixf(result);
        }

        // QA only, both off when unset: OPENMW_SKIN_STATS=1 logs skinned and reused rigs, vertices and CPU time per
        // frame every 300 frames; OPENMW_SKIN_PREUPLOAD=1 uploads every rig skinned so far from an initial draw
        // callback on the scene camera, before its pre-render stages, instead of one by one as each rig is drawn.
        // QA only (with OPENMW_SKIN_STATS): logs once which buffer, uniform and feedback extensions the context has.
        class GLCapabilityReport : public osg::Camera::DrawCallback
        {
        public:
            void operator()(osg::RenderInfo& renderInfo) const override
            {
                if (mDone.exchange(true))
                    return;
                const unsigned int contextID = renderInfo.getState()->getContextID();
                for (const char* name : { "GL_APPLE_flush_buffer_range", "GL_ARB_map_buffer_range",
                         "GL_ARB_uniform_buffer_object", "GL_EXT_transform_feedback", "GL_ARB_transform_feedback2",
                         "GL_ARB_vertex_array_object", "GL_APPLE_vertex_array_object", "GL_ARB_texture_buffer_object",
                         "GL_EXT_texture_buffer_object", "GL_ARB_draw_instanced", "GL_ARB_instanced_arrays",
                         "GL_EXT_gpu_shader4", "GL_ARB_copy_buffer", "GL_APPLE_client_storage" })
                    Log(Debug::Info) << "GL_CAPS " << name << " " << osg::isGLExtensionSupported(contextID, name);
                GLint maxVertexUniforms = 0;
                glGetIntegerv(GL_MAX_VERTEX_UNIFORM_COMPONENTS, &maxVertexUniforms);
                Log(Debug::Info) << "GL_CAPS max vertex uniform components " << maxVertexUniforms;
            }

        private:
            mutable std::atomic<bool> mDone{ false };
        };

        bool skinStatsEnabled()
        {
            static const bool value = std::getenv("OPENMW_SKIN_STATS") != nullptr;
            return value;
        }

        // QA only: OPENMW_SKIN_SHARE_OFF=1 gives every GPU-skinned copy its own palette, as before shared palettes.
        bool skinShareOff()
        {
            static const bool value = std::getenv("OPENMW_SKIN_SHARE_OFF") != nullptr;
            return value;
        }

        osg::ref_ptr<osg::StateSet> makePaletteState(const osg::Geometry& source, std::size_t boneCount)
        {
            osg::ref_ptr<osg::StateSet> stateSet = source.getStateSet() != nullptr
                ? new osg::StateSet(*source.getStateSet(), osg::CopyOp::SHALLOW_COPY)
                : new osg::StateSet;
            stateSet->addUniform(
                new osg::Uniform(osg::Uniform::FLOAT_MAT4, "bonePalette", static_cast<int>(boneCount)));
            stateSet->addUniform(new osg::Uniform("skinned", true));
            return stateSet;
        }

        void writePalette(osg::StateSet& stateSet, const std::vector<osg::Matrixf>& palette)
        {
            osg::Uniform* uniform = stateSet.getUniform("bonePalette");
            for (std::size_t i = 0; i < palette.size(); ++i)
                uniform->setElement(static_cast<unsigned int>(i), palette[i]);
        }

        // QA only: OPENMW_SKIN_RESPECIFY=1 gives each skinned array its own GL_STATIC_DRAW buffer and replaces the
        // whole store with glBufferData just before the copy is drawn, instead of letting OSG update it in place with
        // glBufferSubData. Apple's OpenGL-on-Metal driver waits for (or copies around) queued draws that may still read
        // a store updated in place, but hands a replaced store's old memory to those draws (see AlchemyViewer PR #494).
        bool skinRespecify()
        {
            static const bool value = std::getenv("OPENMW_SKIN_RESPECIFY") != nullptr;
            return value;
        }

        // QA only: OPENMW_SKIN_APPLEMAP=1 rotates four skinned copies, turns off the driver's serialisation of
        // their buffers (APPLE_flush_buffer_range) and writes each new skin through glMapBuffer. A copy is rewritten
        // only four skins after it was last drawn, so no queued draw can still read it, and the driver neither waits
        // nor copies (Apple's guide: double-buffer dynamic data and manage synchronisation with that extension).
        bool skinAppleMap()
        {
            static const bool value = std::getenv("OPENMW_SKIN_APPLEMAP") != nullptr;
            return value;
        }

        unsigned int skinBufferCount()
        {
            return skinAppleMap() ? 4 : 2;
        }

        constexpr GLenum sBufferSerializedModifyApple = 0x8A12;
        using BufferParameteriApple = void(GL_APIENTRY*)(GLenum, GLenum, GLint);

        class RespecifyUploadCallback : public osg::Drawable::DrawCallback
        {
        public:
            void markPending() { mPending = true; }

            void drawImplementation(osg::RenderInfo& renderInfo, const osg::Drawable* drawable) const override
            {
                if (mPending.exchange(false))
                {
                    const osg::Geometry& geom = static_cast<const osg::Geometry&>(*drawable);
                    osg::State& state = *renderInfo.getState();
                    osg::GLExtensions* ext = state.get<osg::GLExtensions>();
                    state.unbindVertexBufferObject();
                    for (const osg::Array* array : { geom.getVertexArray(), geom.getNormalArray(), geom.getTexCoordArray(7) })
                    {
                        if (array == nullptr || array->getVertexBufferObject() == nullptr)
                            continue;
                        osg::GLBufferObject* glbo = const_cast<osg::VertexBufferObject*>(array->getVertexBufferObject())
                                                        ->getOrCreateGLBufferObject(state.getContextID());
                        // Not created or not compiled yet: OSG uploads the current data when it first binds it.
                        if (glbo == nullptr || glbo->getGLObjectID() == 0 || glbo->isDirty())
                            continue;
                        ext->glBindBuffer(GL_ARRAY_BUFFER_ARB, glbo->getGLObjectID());
                        if (skinAppleMap())
                            writeMapped(*ext, glbo->getGLObjectID(), *array);
                        else
                            ext->glBufferData(GL_ARRAY_BUFFER_ARB, array->getTotalDataSize(), array->getDataPointer(),
                                GL_STATIC_DRAW_ARB);
                    }
                    ext->glBindBuffer(GL_ARRAY_BUFFER_ARB, 0);
                }
                drawable->drawImplementation(renderInfo);
            }

        private:
            void writeMapped(osg::GLExtensions& ext, GLuint id, const osg::Array& array) const
            {
                static const auto bufferParameteri
                    = reinterpret_cast<BufferParameteriApple>(osg::getGLExtensionFuncPtr("glBufferParameteriAPPLE"));
                if (std::find(mUnserialized.begin(), mUnserialized.end(), id) == mUnserialized.end())
                {
                    if (bufferParameteri != nullptr)
                        bufferParameteri(GL_ARRAY_BUFFER_ARB, sBufferSerializedModifyApple, GL_FALSE);
                    mUnserialized.push_back(id);
                }
                if (void* dst = ext.glMapBuffer(GL_ARRAY_BUFFER_ARB, GL_WRITE_ONLY_ARB))
                {
                    std::memcpy(dst, array.getDataPointer(), array.getTotalDataSize());
                    ext.glUnmapBuffer(GL_ARRAY_BUFFER_ARB);
                }
                else
                    ext.glBufferSubData(GL_ARRAY_BUFFER_ARB, 0, array.getTotalDataSize(), array.getDataPointer());
            }

            mutable std::atomic<bool> mPending{ false };
            mutable std::vector<GLuint> mUnserialized;
        };

        bool skinPreUpload()
        {
            static const bool value = std::getenv("OPENMW_SKIN_PREUPLOAD") != nullptr;
            return value;
        }

        std::atomic<std::uint64_t> sSkinnedRigs{ 0 };
        std::atomic<std::uint64_t> sSkinnedVertices{ 0 };
        std::atomic<std::uint64_t> sReusedRigs{ 0 };
        std::atomic<std::uint64_t> sSharedRigs{ 0 };
        std::atomic<std::uint64_t> sSkinNanoseconds{ 0 };
        std::atomic<unsigned int> sStatsFrame{ 0 };

        void reportSkinStats(unsigned int traversalNumber)
        {
            unsigned int last = sStatsFrame.load();
            if (traversalNumber < last + 300 || !sStatsFrame.compare_exchange_strong(last, traversalNumber))
                return;
            const double frames = last == 0 ? 1.0 : static_cast<double>(traversalNumber - last);
            Log(Debug::Info) << "SKIN_STATS frame " << traversalNumber << " rigs/frame "
                             << sSkinnedRigs.exchange(0) / frames << " reused/frame " << sReusedRigs.exchange(0) / frames
                             << " shared/frame " << sSharedRigs.exchange(0) / frames
                             << " vertices/frame " << sSkinnedVertices.exchange(0) / frames << " cpu_ms/frame "
                             << sSkinNanoseconds.exchange(0) / frames / 1e6;
        }

        // Skinned copies waiting for upload. The cull thread adds a copy after writing and dirtying its arrays, so
        // the draw thread may upload any copy it finds here, including one skinned for the next frame.
        std::mutex sPendingUploadsMutex;
        std::vector<osg::ref_ptr<osg::Geometry>> sPendingUploads;

        class PreUploadCallback : public osg::Camera::DrawCallback
        {
        public:
            void operator()(osg::RenderInfo& renderInfo) const override
            {
                std::vector<osg::ref_ptr<osg::Geometry>> due;
                {
                    std::lock_guard lock(sPendingUploadsMutex);
                    due.swap(sPendingUploads);
                }
                if (due.empty())
                    return;
                osg::State& state = *renderInfo.getState();
                for (const osg::ref_ptr<osg::Geometry>& geom : due)
                {
                    osg::Array* vertices = geom->getVertexArray();
                    osg::VertexBufferObject* vbo = vertices ? vertices->getVertexBufferObject() : nullptr;
                    if (vbo == nullptr)
                        continue;
                    osg::GLBufferObject* glbo = vbo->getOrCreateGLBufferObject(state.getContextID());
                    if (glbo != nullptr && glbo->isDirty())
                        state.bindVertexBufferObject(glbo);
                }
                state.unbindVertexBufferObject();
            }
        };
    }

    void RigGeometry::installPreUpload(osg::Camera& camera)
    {
        if (skinPreUpload())
            camera.addInitialDrawCallback(new PreUploadCallback);
        if (skinStatsEnabled())
            camera.addInitialDrawCallback(new GLCapabilityReport);
    }

    RigGeometry::RigGeometry()
    {
        setNumChildrenRequiringUpdateTraversal(1);
        // update done in accept(NodeVisitor&)
    }

    RigGeometry::RigGeometry(const RigGeometry& copy, const osg::CopyOp& copyop)
        : Drawable(copy, copyop)
        , mData(copy.mData)
    {
        setSourceGeometry(copy.mSourceGeometry);
        setNumChildrenRequiringUpdateTraversal(1);
    }

    bool RigGeometry::sHardwareSkinning = false;

    void RigGeometry::setHardwareSkinning(bool enabled)
    {
        sHardwareSkinning = enabled;
    }

    bool RigGeometry::usesHardwareSkinning() const
    {
        return sHardwareSkinning && mData != nullptr && !mData->mBones.empty() && mData->mBones.size() <= sMaxGpuBones
            && mSourceGeometry != nullptr && mSourceGeometry->getVertexArray() != nullptr;
    }

    unsigned int RigGeometry::bufferCount() const
    {
        return mHardware ? 2 : skinBufferCount();
    }

    void RigGeometry::setSourceGeometry(osg::ref_ptr<osg::Geometry> sourceGeometry)
    {
        mSourceGeometry = sourceGeometry;
        mSourceTangents = dynamic_cast<const osg::Vec4Array*>(sourceGeometry->getTexCoordArray(7));
        setupGeometry();
    }

    namespace
    {
        // The four strongest bones of each vertex with weights renormalised to one, in the attribute layout of
        // lib/core/skinning.glsl.
        template <class Influences>
        void buildGpuInfluences(const Influences& influences, std::size_t vertexCount, osg::Vec4ubArray& indices,
            osg::Vec4Array& weights)
        {
            indices.assign(vertexCount, osg::Vec4ub(0, 0, 0, 0));
            weights.assign(vertexCount, osg::Vec4(0.f, 0.f, 0.f, 0.f));
            for (const auto& [boneWeights, vertices] : influences)
            {
                auto strongest = boneWeights;
                std::sort(strongest.begin(), strongest.end(),
                    [](const auto& left, const auto& right) { return left.second > right.second; });
                if (strongest.size() > 4)
                    strongest.resize(4);
                float total = 0.f;
                for (const auto& [index, weight] : strongest)
                    total += weight;
                osg::Vec4ub vertexIndices(0, 0, 0, 0);
                osg::Vec4 vertexWeights(0.f, 0.f, 0.f, 0.f);
                for (std::size_t i = 0; i < strongest.size(); ++i)
                {
                    vertexIndices[i] = static_cast<unsigned char>(strongest[i].first);
                    vertexWeights[i] = total > 0.f ? strongest[i].second / total : 0.f;
                }
                for (unsigned short vertex : vertices)
                {
                    if (vertex >= vertexCount)
                        continue;
                    indices[vertex] = vertexIndices;
                    weights[vertex] = vertexWeights;
                }
            }
        }
    }

    void RigGeometry::setupGeometry()
    {
        for (unsigned int i = 0; i < sMaxBuffers; ++i)
        {
            mGeometry[i] = nullptr;
            mOwnStates[i] = nullptr;
        }
        mQueryGeometry = nullptr;

        const osg::ref_ptr<osg::Geometry>& sourceGeometry = mSourceGeometry;
        mHardware = usesHardwareSkinning();

        osg::ref_ptr<osg::Vec4ubArray> gpuIndices;
        osg::ref_ptr<osg::Vec4Array> gpuWeights;
        if (mHardware)
        {
            std::lock_guard lock(mData->mGpuMutex);
            if (mData->mGpuIndices == nullptr)
            {
                const std::size_t vertexCount = sourceGeometry->getVertexArray()->getNumElements();
                osg::ref_ptr<osg::Vec4ubArray> indices = new osg::Vec4ubArray;
                osg::ref_ptr<osg::Vec4Array> weights = new osg::Vec4Array;
                buildGpuInfluences(mData->mInfluences, vertexCount, *indices, *weights);
                // Own buffers: the copies share the source's buffer, which these arrays must not join.
                indices->setVertexBufferObject(new osg::VertexBufferObject);
                weights->setVertexBufferObject(new osg::VertexBufferObject);
                mData->mGpuIndices = std::move(indices);
                mData->mGpuWeights = std::move(weights);
            }
            gpuIndices = mData->mGpuIndices;
            gpuWeights = mData->mGpuWeights;
        }

        for (unsigned int i = 0; i < bufferCount(); ++i)
        {
            const osg::Geometry& from = *sourceGeometry;

            // DO NOT COPY AND PASTE THIS CODE. Cloning osg::Geometry without also cloning its contained Arrays is
            // generally unsafe. In this specific case the operation is safe under the following two assumptions:
            // - When Arrays are removed or replaced in the cloned geometry, the original Arrays in their place must
            // outlive the cloned geometry regardless. (ensured by mSourceGeometry)
            // - Arrays that we add or replace in the cloned geometry must be explicitely forbidden from reusing
            // BufferObjects of the original geometry. (ensured by vbo below)
            mGeometry[i] = new osg::Geometry(from, osg::CopyOp::SHALLOW_COPY);
            mGeometry[i]->getOrCreateUserDataContainer()->addUserObject(mSourceGeometry.get());

            osg::Geometry& to = *mGeometry[i];
            to.setSupportsDisplayList(false);
            to.setUseVertexBufferObjects(true);
            to.setCullingActive(false); // make sure to disable culling since that's handled by this class
            to.setComputeBoundingBoxCallback(new CopyBoundingBoxCallback());
            to.setComputeBoundingSphereCallback(new CopyBoundingSphereCallback());

            if (mHardware)
            {
                // The source vertices are drawn as they are; each copy carries its own palette, written in cull, unless
                // it draws with a palette shared by copies posed alike.
                mOwnStates[i] = makePaletteState(from, mData->mBones.size());
                to.setStateSet(mOwnStates[i]);
                to.setVertexAttribArray(sBoneIndexAttribute, gpuIndices, osg::Array::BIND_PER_VERTEX);
                to.setVertexAttribArray(sBoneWeightAttribute, gpuWeights, osg::Array::BIND_PER_VERTEX);
                continue;
            }

            // vertices and normals are modified every frame, so we need to deep copy them.
            // assign a dedicated VBO to make sure that modifications don't interfere with source geometry's VBO.
            osg::ref_ptr<osg::VertexBufferObject> vbo(new osg::VertexBufferObject);
            vbo->setUsage(GL_DYNAMIC_DRAW_ARB);
            const bool respecify = (skinRespecify() || skinAppleMap()) && from.getDrawCallback() == nullptr;
            const auto arrayVbo = [&] {
                if (!respecify)
                    return vbo;
                osg::ref_ptr<osg::VertexBufferObject> own(new osg::VertexBufferObject);
                own->setUsage(GL_STATIC_DRAW_ARB);
                return own;
            };
            if (respecify)
                to.setDrawCallback(new RespecifyUploadCallback);

            osg::ref_ptr<osg::Array> vertexArray
                = static_cast<osg::Array*>(from.getVertexArray()->clone(osg::CopyOp::DEEP_COPY_ALL));
            if (vertexArray)
            {
                vertexArray->setVertexBufferObject(arrayVbo());
                to.setVertexArray(vertexArray);
            }

            if (const osg::Array* normals = from.getNormalArray())
            {
                osg::ref_ptr<osg::Array> normalArray
                    = static_cast<osg::Array*>(normals->clone(osg::CopyOp::DEEP_COPY_ALL));
                if (normalArray)
                {
                    normalArray->setVertexBufferObject(arrayVbo());
                    to.setNormalArray(normalArray, osg::Array::BIND_PER_VERTEX);
                }
            }

            if (const osg::Vec4Array* tangents = mSourceTangents.get())
            {
                osg::ref_ptr<osg::Array> tangentArray
                    = static_cast<osg::Array*>(tangents->clone(osg::CopyOp::DEEP_COPY_ALL));
                tangentArray->setVertexBufferObject(arrayVbo());
                to.setTexCoordArray(7, tangentArray, osg::Array::BIND_PER_VERTEX);
            }
        }
    }

    osg::ref_ptr<osg::Geometry> RigGeometry::getSourceGeometry() const
    {
        return mSourceGeometry;
    }

    std::vector<std::pair<std::string_view, std::vector<osg::Vec3f>>> RigGeometry::getVerticesByBone(float weight) const
    {
        std::vector<std::pair<std::string_view, std::vector<osg::Vec3f>>> held;
        const auto* positions = dynamic_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray());
        if (!mData || positions == nullptr)
            return held;
        for (const BoneInfo& bone : mData->mBones)
            held.emplace_back(bone.mName, std::vector<osg::Vec3f>());
        for (const auto& [influences, vertices] : mData->mInfluences)
            for (const auto& [bone, influence] : influences)
                if (influence >= weight)
                    for (const unsigned short vertex : vertices)
                        held[bone].second.push_back((*positions)[vertex] * mData->mBones[bone].mInvBindMatrix);
        return held;
    }

    bool RigGeometry::initFromParentSkeleton(osg::NodeVisitor* nv)
    {
        const osg::NodePath& path = nv->getNodePath();
        for (osg::NodePath::const_reverse_iterator it = path.rbegin() + 1; it != path.rend(); ++it)
        {
            osg::Node* node = *it;
            if (node->asTransform())
                continue;
            if (Skeleton* skel = dynamic_cast<Skeleton*>(node))
            {
                mSkeleton = skel;
                break;
            }
        }

        if (!mSkeleton)
        {
            Log(Debug::Error) << "Error: A RigGeometry did not find its parent skeleton";
            return false;
        }

        if (!mData)
        {
            Log(Debug::Error) << "Error: No influence data set on RigGeometry";
            return false;
        }

        mNodes.clear();
        for (const BoneInfo& info : mData->mBones)
        {
            mNodes.push_back(mSkeleton->getBone(info.mName));
            if (!mNodes.back())
                Log(Debug::Error) << "Error: RigGeometry did not find bone " << info.mName;
        }

        return true;
    }

    void RigGeometry::cull(osg::NodeVisitor* nv)
    {
        if (!mSkeleton)
        {
            Log(Debug::Error)
                << "Error: RigGeometry rendering with no skeleton, should have been initialized by UpdateVisitor";
            // try to recover anyway, though rendering is likely to be incorrect.
            if (!initFromParentSkeleton(nv))
                return;
        }

        unsigned int traversalNumber = nv->getTraversalNumber();
        if (skinStatsEnabled())
            reportSkinStats(traversalNumber);
        // A rig built from its source before its bones were set (the NIF loader's order) picks its mode here, before
        // any of its copies has been drawn.
        if (mLastFrameNumber == 0 && mHardware != usesHardwareSkinning())
            setupGeometry();
        // Reuse the last result when already skinned this frame, or when the bones have not moved since: the skeleton
        // is inactive, or its update was skipped this frame (off screen, or distant animation level of detail).
        if (mLastFrameNumber == traversalNumber
            || (mLastFrameNumber != 0 && (!mSkeleton->getActive() || mSkeleton->isPoseFrozen(traversalNumber))))
        {
            if (skinStatsEnabled() && mLastFrameNumber != traversalNumber)
                ++sReusedRigs;
            if (mHardware && mLastFrameNumber != traversalNumber
                && mGeometry[mCurrentBuffer]->getStateSet() != mOwnStates[mCurrentBuffer])
            {
                // Copies still animating rewrite the shared palette this pose was drawn with: keep the pose in this
                // copy's own state, in the buffer the draw thread is done with.
                mCurrentBuffer = (mCurrentBuffer + 1) % bufferCount();
                writePalette(*mOwnStates[mCurrentBuffer], mPalette);
                mGeometry[mCurrentBuffer]->setStateSet(mOwnStates[mCurrentBuffer]);
            }
            osg::Geometry& geom = *mGeometry[mCurrentBuffer];
            nv->pushOntoNodePath(&geom);
            nv->apply(geom);
            nv->popFromNodePath();
            return;
        }
        const auto skinStart
            = skinStatsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
        if (mLastFrameNumber != 0)
            mCurrentBuffer = (mCurrentBuffer + 1) % bufferCount();
        mLastFrameNumber = traversalNumber;
        osg::Geometry& geom = *mGeometry[mCurrentBuffer];

        mSkeleton->updateBoneMatrices(traversalNumber);

        if (mHardware)
        {
            osg::Matrixf skinTransform;
            if (mSkinToSkelMatrix)
                skinTransform = (*mSkinToSkelMatrix) * mData->mTransform;
            else
                skinTransform = mData->mTransform;

            mPalette.resize(mNodes.size());
            for (std::size_t i = 0; i < mNodes.size(); ++i)
            {
                // A bone the skeleton lacks contributes nothing, as on the CPU.
                if (mNodes[i] != nullptr)
                    mPalette[i] = multiply(
                        multiply(mData->mBones[i].mInvBindMatrix, mNodes[i]->mMatrixInSkeletonSpace), skinTransform);
                else
                    mPalette[i] = osg::Matrixf(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
            }
            osg::StateSet* stateSet = sharedPaletteState(traversalNumber);
            if (stateSet == nullptr)
            {
                stateSet = mOwnStates[mCurrentBuffer].get();
                writePalette(*stateSet, mPalette);
            }
            else if (skinStatsEnabled())
                ++sSharedRigs;
            if (geom.getStateSet() != stateSet)
                geom.setStateSet(stateSet);
            if (skinStatsEnabled())
                ++sSkinnedRigs;

            nv->pushOntoNodePath(&geom);
            nv->apply(geom);
            nv->popFromNodePath();
            return;
        }

        // skinning
        const osg::Vec3Array* positionSrc = static_cast<osg::Vec3Array*>(mSourceGeometry->getVertexArray());
        const osg::Vec3Array* normalSrc = static_cast<osg::Vec3Array*>(mSourceGeometry->getNormalArray());
        const osg::Vec4Array* tangentSrc = mSourceTangents;

        osg::Vec3Array* positionDst = static_cast<osg::Vec3Array*>(geom.getVertexArray());
        osg::Vec3Array* normalDst = static_cast<osg::Vec3Array*>(geom.getNormalArray());
        osg::Vec4Array* tangentDst = static_cast<osg::Vec4Array*>(geom.getTexCoordArray(7));

        std::vector<osg::Matrixf> boneMatrices(mNodes.size());
        std::vector<Bone*>::const_iterator bone = mNodes.begin();
        std::vector<BoneInfo>::const_iterator boneInfo = mData->mBones.begin();
        for (osg::Matrixf& boneMat : boneMatrices)
        {
            if (*bone != nullptr)
                boneMat = boneInfo->mInvBindMatrix * (*bone)->mMatrixInSkeletonSpace;
            ++bone;
            ++boneInfo;
        }

        osg::Matrixf transform;
        if (mSkinToSkelMatrix)
            transform = (*mSkinToSkelMatrix) * mData->mTransform;
        else
            transform = mData->mTransform;

        for (const auto& [influences, vertices] : mData->mInfluences)
        {
            osg::Matrixf resultMat(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1);

            for (const auto& [index, weight] : influences)
            {
                if (mNodes[index] == nullptr)
                    continue;
                const float* boneMatPtr = boneMatrices[index].ptr();
                float* resultMatPtr = resultMat.ptr();
                for (int i = 0; i < 16; ++i, ++resultMatPtr, ++boneMatPtr)
                    if (i % 4 != 3)
                        *resultMatPtr += *boneMatPtr * weight;
            }

            resultMat *= transform;

            for (unsigned short vertex : vertices)
            {
                (*positionDst)[vertex] = resultMat.preMult((*positionSrc)[vertex]);
                if (normalDst)
                    (*normalDst)[vertex] = osg::Matrixf::transform3x3((*normalSrc)[vertex], resultMat);

                if (tangentDst)
                {
                    const osg::Vec4f& srcTangent = (*tangentSrc)[vertex];
                    osg::Vec3f transformedTangent = osg::Matrixf::transform3x3(
                        osg::Vec3f(srcTangent.x(), srcTangent.y(), srcTangent.z()), resultMat);
                    (*tangentDst)[vertex] = osg::Vec4f(transformedTangent, srcTangent.w());
                }
            }
        }

        if (auto* respecify = dynamic_cast<RespecifyUploadCallback*>(geom.getDrawCallback()))
            respecify->markPending();
        else
        {
            positionDst->dirty();
            if (normalDst)
                normalDst->dirty();
            if (tangentDst)
                tangentDst->dirty();
        }

        geom.osg::Drawable::dirtyGLObjects();

        if (skinPreUpload())
        {
            std::lock_guard lock(sPendingUploadsMutex);
            sPendingUploads.emplace_back(&geom);
        }
        if (skinStatsEnabled())
        {
            ++sSkinnedRigs;
            sSkinnedVertices += positionDst->size();
            sSkinNanoseconds += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - skinStart)
                                                                .count());
        }

        nv->pushOntoNodePath(&geom);
        nv->apply(geom);
        nv->popFromNodePath();
    }

    osg::StateSet* RigGeometry::sharedPaletteState(unsigned int traversalNumber)
    {
        if (skinShareOff())
            return nullptr;
        InfluenceData& data = *mData;
        std::lock_guard lock(data.mGpuMutex);
        if (data.mSharedSource == nullptr)
        {
            data.mSharedSource = mSourceGeometry;
            for (osg::ref_ptr<osg::StateSet>& state : data.mSharedStates)
                state = makePaletteState(*mSourceGeometry, data.mBones.size());
        }
        if (data.mSharedSource != mSourceGeometry)
            return nullptr;
        const unsigned int slot = traversalNumber % 2;
        if (data.mSharedFrames[slot] != traversalNumber)
        {
            // The first copy skinned this frame sets the shared pose; copies posed otherwise keep their own.
            data.mSharedFrames[slot] = traversalNumber;
            data.mSharedPalettes[slot] = mPalette;
            writePalette(*data.mSharedStates[slot], mPalette);
        }
        else if (data.mSharedPalettes[slot] != mPalette)
            return nullptr;
        return data.mSharedStates[slot].get();
    }

    void RigGeometry::updateBounds(const osg::NodePath& nodePath, unsigned int traversalNumber)
    {
        if (!mSkeleton->getActive() && !mBoundsFirstFrame)
            return;
        mBoundsFirstFrame = false;

        mSkeleton->updateBoneMatrices(traversalNumber);

        updateSkinToSkelMatrix(nodePath);

        osg::BoundingBox box;
        osg::Matrixf transform;
        if (mSkinToSkelMatrix)
            transform = (*mSkinToSkelMatrix) * mData->mTransform;
        else
            transform = mData->mTransform;

        size_t index = 0;
        for (const BoneInfo& info : mData->mBones)
        {
            const Bone* bone = mNodes[index++];
            if (bone == nullptr)
                continue;

            osg::BoundingSpheref bs = info.mBoundSphere;
            transformBoundingSphere(multiply(bone->mMatrixInSkeletonSpace, transform), bs);
            box.expandBy(bs);
        }

        if (box != _boundingBox)
        {
            _boundingBox = box;
            _boundingSphere = osg::BoundingSphere(_boundingBox);
            _boundingSphereComputed = true;
            for (unsigned int i = 0; i < getNumParents(); ++i)
                getParent(i)->dirtyBound();

            for (unsigned int i = 0; i < bufferCount(); ++i)
            {
                osg::Geometry& geom = *mGeometry[i];
                static_cast<CopyBoundingBoxCallback*>(geom.getComputeBoundingBoxCallback())->boundingBox = _boundingBox;
                static_cast<CopyBoundingSphereCallback*>(geom.getComputeBoundingSphereCallback())->boundingSphere
                    = _boundingSphere;
                geom.dirtyBound();
            }
        }
    }

    void RigGeometry::updateSkinToSkelMatrix(const osg::NodePath& nodePath)
    {
        if (mSkinToSkelMatrix)
            mSkinToSkelMatrix->makeIdentity();
        auto skeletonRoot = std::find(nodePath.begin(), nodePath.end(), mSkeleton);
        if (skeletonRoot == nodePath.end())
            return;
        skeletonRoot++;
        auto skinRoot = nodePath.end();
        if (!mData->mRootBone.empty())
            skinRoot = std::find_if(skeletonRoot, nodePath.end(),
                [&](const osg::Node* node) { return Misc::StringUtils::ciEqual(node->getName(), mData->mRootBone); });
        if (skinRoot == nodePath.end())
        {
            // Failed to find skin root, cancel out everything up till the trishape.
            // Our parent node is the trishape's transform
            skinRoot = nodePath.end() - 2;
            if ((*skinRoot)->getName() != getName()) // but maybe it can get optimized out
                skinRoot++;
        }
        else
            skinRoot++;
        for (auto it = skeletonRoot; it != skinRoot; ++it)
        {
            const osg::Node* node = *it;
            if (const osg::Transform* trans = node->asTransform())
            {
                const osg::MatrixTransform* matrixTrans = trans->asMatrixTransform();
                if (matrixTrans && matrixTrans->getMatrix().isIdentity())
                    continue;
                if (!mSkinToSkelMatrix)
                    mSkinToSkelMatrix = new osg::RefMatrix;
                trans->computeWorldToLocalMatrix(*mSkinToSkelMatrix, nullptr);
            }
        }
    }

    void RigGeometry::setBoneInfo(std::vector<BoneInfo>&& bones)
    {
        if (!mData)
            mData = std::make_shared<InfluenceData>();

        mData->mBones = std::move(bones);
    }

    void RigGeometry::setInfluences(const std::vector<BoneWeights>& influences)
    {
        if (!mData)
            mData = std::make_shared<InfluenceData>();

        std::map<BoneWeights, VertexList> influencesToVertices;
        for (size_t i = 0; i < influences.size(); i++)
            influencesToVertices[influences[i]].emplace_back(static_cast<VertexList::value_type>(i));
        influencesToVertices.erase(BoneWeights());

        mData->mInfluences.reserve(influencesToVertices.size());
        mData->mInfluences.assign(influencesToVertices.begin(), influencesToVertices.end());
    }

    void RigGeometry::setTransform(osg::Matrixf&& transform)
    {
        if (!mData)
            mData = std::make_shared<InfluenceData>();
        mData->mTransform = transform;
    }

    void RigGeometry::setRootBone(std::string_view name)
    {
        if (!mData)
            mData = std::make_shared<InfluenceData>();
        mData->mRootBone = name;
    }

    void RigGeometry::accept(osg::NodeVisitor& nv)
    {
        if (!nv.validNodeMask(*this))
            return;

        nv.pushOntoNodePath(this);

        if (nv.getVisitorType() == osg::NodeVisitor::CULL_VISITOR)
        {
            // The cull visitor won't be applied to the node itself,
            // but we want to use its state to render the child geometry.
            osg::StateSet* stateset = getStateSet();
            osgUtil::CullVisitor* cv = static_cast<osgUtil::CullVisitor*>(&nv);
            if (stateset)
                cv->pushStateSet(stateset);

            cull(&nv);
            if (stateset)
                cv->popStateSet();
        }
        else if (nv.getVisitorType() == osg::NodeVisitor::UPDATE_VISITOR)
        {
            if (mSkeleton || initFromParentSkeleton(&nv))
                mSkeleton->updateWhenPosed(*this, nv);
        }
        else
            nv.apply(*this);

        nv.popFromNodePath();
    }

    void RigGeometry::accept(osg::PrimitiveFunctor& func) const
    {
        if (!mHardware || mPalette.empty())
        {
            mGeometry[mCurrentBuffer]->accept(func);
            return;
        }

        // Ray queries need posed vertices, which a GPU-skinned rig never has on the CPU: skin a private copy from the
        // last palette, at most once per skinned frame.
        if (mQueryGeometry == nullptr)
        {
            mQueryGeometry = new osg::Geometry(*mSourceGeometry, osg::CopyOp::SHALLOW_COPY);
            osg::ref_ptr<osg::Array> positions
                = static_cast<osg::Array*>(mSourceGeometry->getVertexArray()->clone(osg::CopyOp::DEEP_COPY_ALL));
            // Its own buffer object: otherwise setVertexArray adds it to the source's buffer, which every GPU-skinned
            // instance draws from, and rewriting or freeing it there races the draw thread.
            positions->setVertexBufferObject(new osg::VertexBufferObject);
            mQueryGeometry->setVertexArray(positions);
            mQueryFrame = 0;
        }
        if (mQueryFrame != mLastFrameNumber)
        {
            const osg::Vec3Array* positionSrc = static_cast<const osg::Vec3Array*>(mSourceGeometry->getVertexArray());
            osg::Vec3Array* positionDst = static_cast<osg::Vec3Array*>(mQueryGeometry->getVertexArray());
            for (const auto& [influences, vertices] : mData->mInfluences)
            {
                osg::Matrixf resultMat(0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0);
                for (const auto& [index, weight] : influences)
                {
                    const float* boneMatPtr = mPalette[index].ptr();
                    float* resultMatPtr = resultMat.ptr();
                    for (int i = 0; i < 16; ++i, ++resultMatPtr, ++boneMatPtr)
                        *resultMatPtr += *boneMatPtr * weight;
                }
                for (unsigned short vertex : vertices)
                    (*positionDst)[vertex] = resultMat.preMult((*positionSrc)[vertex]);
            }
            mQueryFrame = mLastFrameNumber;
        }
        mQueryGeometry->accept(func);
    }

}
