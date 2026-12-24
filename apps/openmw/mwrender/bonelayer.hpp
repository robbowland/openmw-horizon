#ifndef OPENMW_MWRENDER_BONELAYER_H
#define OPENMW_MWRENDER_BONELAYER_H

#include <osg/Matrix>
#include <osg/MatrixTransform>
#include <osg/ref_ptr>

#include <utility>
#include <vector>

#include "footikcontroller.hpp"

namespace MWRender
{
    /// A bone that a layer over the animation (posture, look-at, springs) turns each frame. A layer's callback calls
    /// restore() on its bones before it traverses and write() after: the layers and the clip under it then start from
    /// their own pose, so a bone no clip moves never piles turns up and a blend between clips never starts from a
    /// layer's turn. Keep it in the layer's state, not its controller: controllers are rebuilt with every clip.
    struct LayerBone
    {
        osg::ref_ptr<osg::MatrixTransform> mNode;

        LayerBone() = default;
        explicit LayerBone(osg::ref_ptr<osg::MatrixTransform> node)
            : mNode(std::move(node))
        {
        }

        /// Put back the pose this layer changed, unless something else has posed the bone since.
        void restore()
        {
            if (mHasWritten && mNode->getMatrix() == mWritten)
                mNode->setMatrix(mBase);
            mHasWritten = false;
        }

        /// Pose the bone for this frame; restore() brings back what it was before the first write.
        void write(const osg::Matrix& matrix)
        {
            if (!mHasWritten)
                mBase = mNode->getMatrix();
            mNode->setMatrix(matrix);
            mWritten = mNode->getMatrix();
            mHasWritten = true;
        }

    private:
        osg::Matrix mBase;
        osg::Matrix mWritten;
        bool mHasWritten = false;
    };

    /// Bones that hang from the neck but don't go with it (shoulders, front legs, wings): a layer that turns the neck
    /// calls hold() before and settle() after, and they keep their place against the body.
    struct HeldBones
    {
        std::vector<LayerBone> mBones;
        osg::ref_ptr<osg::MatrixTransform> mBody;

        void restore()
        {
            for (LayerBone& bone : mBones)
                bone.restore();
        }

        void hold(const osg::Node* modelRoot)
        {
            mPlaces.clear();
            if (mBones.empty())
                return;
            const osg::Matrix toBody = osg::Matrix::inverse(FootIkController::modelMatrix(mBody, modelRoot));
            for (const LayerBone& bone : mBones)
                mPlaces.push_back(FootIkController::modelMatrix(bone.mNode, modelRoot) * toBody);
        }

        void settle(const osg::Node* modelRoot)
        {
            if (mPlaces.empty())
                return;
            const osg::Matrix body = FootIkController::modelMatrix(mBody, modelRoot);
            for (std::size_t i = 0; i < mBones.size(); ++i)
                mBones[i].write(mPlaces[i] * body
                    * osg::Matrix::inverse(FootIkController::modelMatrix(mBones[i].mNode->getParent(0), modelRoot)));
        }

    private:
        std::vector<osg::Matrix> mPlaces; // against the body
    };
}

#endif
