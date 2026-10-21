#include "riggeometry.hpp"

#include <osg/MatrixTransform>

#include <osgUtil/CullVisitor>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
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
        // QA only: OPENMW_SKIN_EVERY=N re-skins each rig every Nth frame (staggered per rig) and reuses its last
        // skinned buffer otherwise, as for inactive skeletons; OPENMW_SKIN_STATS=1 logs skinned rigs, vertices and
        // CPU time every 300 frames. Both off when unset.
        unsigned int skinEvery()
        {
            static const unsigned int value = [] {
                const char* env = std::getenv("OPENMW_SKIN_EVERY");
                const int n = env ? std::atoi(env) : 1;
                return static_cast<unsigned int>(n > 1 ? n : 1);
            }();
            return value;
        }

        // QA only: OPENMW_SKIN_BUFFERS=3 or 4 rotates that many skinned copies instead of 2, so a frame does not
        // rewrite a buffer the GPU may still be reading from two frames ago.
        unsigned int skinBuffers()
        {
            static const unsigned int value = [] {
                const char* env = std::getenv("OPENMW_SKIN_BUFFERS");
                const int n = env ? std::atoi(env) : 2;
                return static_cast<unsigned int>(std::clamp(n, 2, 4));
            }();
            return value;
        }

        // QA only: OPENMW_SKIN_FAR_DIST=units re-skins rigs farther than that from the eye every
        // OPENMW_SKIN_FAR_EVERY (default 4) frames and nearer ones every frame, instead of OPENMW_SKIN_EVERY.
        float skinFarDistance()
        {
            static const float value = [] {
                const char* env = std::getenv("OPENMW_SKIN_FAR_DIST");
                return env ? static_cast<float>(std::atof(env)) : 0.f;
            }();
            return value;
        }

        unsigned int skinFarEvery()
        {
            static const unsigned int value = [] {
                const char* env = std::getenv("OPENMW_SKIN_FAR_EVERY");
                const int n = env ? std::atoi(env) : 4;
                return static_cast<unsigned int>(n > 1 ? n : 1);
            }();
            return value;
        }

        unsigned int skinEveryFor(osg::NodeVisitor& nv, const osg::Drawable& drawable)
        {
            const float farDistance = skinFarDistance();
            if (farDistance <= 0.f)
                return skinEvery();
            return nv.getDistanceToViewPoint(drawable.getBound().center(), true) > farDistance ? skinFarEvery() : 1;
        }

        bool skinPreUpload()
        {
            static const bool value = std::getenv("OPENMW_SKIN_PREUPLOAD") != nullptr;
            return value;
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

        bool skinStatsEnabled()
        {
            static const bool value = std::getenv("OPENMW_SKIN_STATS") != nullptr;
            return value;
        }

        std::atomic<std::uint64_t> sSkinnedRigs{ 0 };
        std::atomic<std::uint64_t> sSkinnedVertices{ 0 };
        std::atomic<std::uint64_t> sSkippedRigs{ 0 };
        std::atomic<std::uint64_t> sSkinNanoseconds{ 0 };
        std::atomic<unsigned int> sStatsFrame{ 0 };

        void reportSkinStats(unsigned int traversalNumber)
        {
            unsigned int last = sStatsFrame.load();
            if (traversalNumber < last + 300 || !sStatsFrame.compare_exchange_strong(last, traversalNumber))
                return;
            const double frames = last == 0 ? 1.0 : static_cast<double>(traversalNumber - last);
            Log(Debug::Info) << "SKIN_STATS frame " << traversalNumber << " rigs/frame "
                             << sSkinnedRigs.exchange(0) / frames << " skipped/frame " << sSkippedRigs.exchange(0) / frames
                             << " vertices/frame " << sSkinnedVertices.exchange(0) / frames << " cpu_ms/frame "
                             << sSkinNanoseconds.exchange(0) / frames / 1e6;
        }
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

    void RigGeometry::setSourceGeometry(osg::ref_ptr<osg::Geometry> sourceGeometry)
    {
        for (unsigned int i = 0; i < sMaxBuffers; ++i)
            mGeometry[i] = nullptr;

        mSourceGeometry = sourceGeometry;

        for (unsigned int i = 0; i < skinBuffers(); ++i)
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

            // vertices and normals are modified every frame, so we need to deep copy them.
            // assign a dedicated VBO to make sure that modifications don't interfere with source geometry's VBO.
            osg::ref_ptr<osg::VertexBufferObject> vbo(new osg::VertexBufferObject);
            vbo->setUsage(GL_DYNAMIC_DRAW_ARB);

            osg::ref_ptr<osg::Array> vertexArray
                = static_cast<osg::Array*>(from.getVertexArray()->clone(osg::CopyOp::DEEP_COPY_ALL));
            if (vertexArray)
            {
                vertexArray->setVertexBufferObject(vbo);
                to.setVertexArray(vertexArray);
            }

            if (const osg::Array* normals = from.getNormalArray())
            {
                osg::ref_ptr<osg::Array> normalArray
                    = static_cast<osg::Array*>(normals->clone(osg::CopyOp::DEEP_COPY_ALL));
                if (normalArray)
                {
                    normalArray->setVertexBufferObject(vbo);
                    to.setNormalArray(normalArray, osg::Array::BIND_PER_VERTEX);
                }
            }

            if (const osg::Vec4Array* tangents = dynamic_cast<const osg::Vec4Array*>(from.getTexCoordArray(7)))
            {
                mSourceTangents = tangents;
                osg::ref_ptr<osg::Array> tangentArray
                    = static_cast<osg::Array*>(tangents->clone(osg::CopyOp::DEEP_COPY_ALL));
                tangentArray->setVertexBufferObject(vbo);
                to.setTexCoordArray(7, tangentArray, osg::Array::BIND_PER_VERTEX);
            }
            else
                mSourceTangents = nullptr;
        }
    }

    osg::ref_ptr<osg::Geometry> RigGeometry::getSourceGeometry() const
    {
        return mSourceGeometry;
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
        const unsigned int every = skinEveryFor(*nv, *this);
        const bool skipThisFrame = every > 1 && mLastFrameNumber != 0 && mLastFrameNumber != traversalNumber
            && (traversalNumber + static_cast<unsigned int>(reinterpret_cast<std::uintptr_t>(this) >> 6)) % every != 0;
        if (skinStatsEnabled())
        {
            reportSkinStats(traversalNumber);
            if (skipThisFrame)
                ++sSkippedRigs;
        }
        if (mLastFrameNumber == traversalNumber || (mLastFrameNumber != 0 && !mSkeleton->getActive()) || skipThisFrame)
        {
            osg::Geometry& geom = *getGeometry(mLastFrameNumber);
            nv->pushOntoNodePath(&geom);
            nv->apply(geom);
            nv->popFromNodePath();
            return;
        }
        const auto skinStart = skinStatsEnabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
        mLastFrameNumber = traversalNumber;
        osg::Geometry& geom = *getGeometry(mLastFrameNumber);

        mSkeleton->updateBoneMatrices(traversalNumber);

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

        positionDst->dirty();
        if (normalDst)
            normalDst->dirty();
        if (tangentDst)
            tangentDst->dirty();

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
            sSkinNanoseconds += static_cast<std::uint64_t>(
                std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - skinStart).count());
        }

        nv->pushOntoNodePath(&geom);
        nv->apply(geom);
        nv->popFromNodePath();
    }

    void RigGeometry::updateBounds(osg::NodeVisitor* nv)
    {
        if (!mSkeleton)
        {
            if (!initFromParentSkeleton(nv))
                return;
        }

        if (!mSkeleton->getActive() && !mBoundsFirstFrame)
            return;
        mBoundsFirstFrame = false;

        mSkeleton->updateBoneMatrices(nv->getTraversalNumber());

        updateSkinToSkelMatrix(nv->getNodePath());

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
            transformBoundingSphere(bone->mMatrixInSkeletonSpace * transform, bs);
            box.expandBy(bs);
        }

        if (box != _boundingBox)
        {
            _boundingBox = box;
            _boundingSphere = osg::BoundingSphere(_boundingBox);
            _boundingSphereComputed = true;
            for (unsigned int i = 0; i < getNumParents(); ++i)
                getParent(i)->dirtyBound();

            for (unsigned int i = 0; i < skinBuffers(); ++i)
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
            updateBounds(&nv);
        else
            nv.apply(*this);

        nv.popFromNodePath();
    }

    void RigGeometry::accept(osg::PrimitiveFunctor& func) const
    {
        getGeometry(mLastFrameNumber)->accept(func);
    }

    void RigGeometry::installPreUpload(osg::Camera& camera)
    {
        if (skinPreUpload())
            camera.addInitialDrawCallback(new PreUploadCallback);
    }

    osg::Geometry* RigGeometry::getGeometry(unsigned int frame) const
    {
        return mGeometry[frame % skinBuffers()].get();
    }

}
