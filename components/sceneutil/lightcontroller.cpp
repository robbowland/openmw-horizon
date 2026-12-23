#include "lightcontroller.hpp"

#include <algorithm>
#include <cmath>

#include <osg/NodeVisitor>

#include <components/sceneutil/lightmanager.hpp>

#include <components/misc/rng.hpp>

namespace SceneUtil
{

    LightController::LightController()
        : mType(LT_Normal)
        , mPhase(0.25f + Misc::Rng::rollClosedProbability() * 0.75f)
        , mFlamePhase(Misc::Rng::rollClosedProbability() * 1000.f)
        , mBrightness(0.675f)
        , mStartTime(0.0)
        , mLastTime(0.0)
        , mTicksToAdvance(0.f)
    {
    }

    void LightController::setType(LightController::LightType type)
    {
        mType = type;
    }

    // Where a flame's light comes from as the flame licks about: never far from its wick, so that its shadows sway and
    // nothing drifts. A candle's is quick and small, a hearth's slow and wide, and a flame that burns brighter stands
    // taller.
    osg::Vec3f LightController::getFlameOffset(float radius, double time) const
    {
        const float size = std::clamp(radius / 512.f, 0.f, 1.f);
        const float reach = 0.8f + 2.7f * size;
        const float pace = 7.f - 3.5f * size; // radians a second
        const auto sway = [&](float phase) {
            const float at = static_cast<float>(std::fmod(time, 3600.0)) * pace + mFlamePhase + phase;
            return 0.6f * std::sin(at) + 0.4f * std::sin(2.7f * at + phase);
        };
        return osg::Vec3f(sway(0.f), sway(2.f), 1.5f * (mBrightness - 0.675f) + 0.4f * sway(4.f)) * reach;
    }

    void LightController::operator()(SceneUtil::LightSource* node, osg::NodeVisitor* nv)
    {
        double time = nv->getFrameStamp()->getSimulationTime();
        if (mStartTime == 0)
            mStartTime = time;

        // disabled early out, light state needs to be set every frame regardless of change, due to the double buffering
        // if (time == mLastTime)
        //    return;

        SceneUtil::Light* light = node->getLight(nv->getTraversalNumber());

        if (mType == LT_Normal)
        {
            light->setDiffuse(mDiffuseColor);
            light->setSpecular(mSpecularColor);
            traverse(node, nv);
            return;
        }

        // Updating flickering at 15 FPS like vanilla.
        constexpr float updateRate = 15.f;
        mTicksToAdvance
            = static_cast<float>(time - mStartTime - mLastTime) * updateRate * 0.25f + mTicksToAdvance * 0.75f;
        mLastTime = time - mStartTime;

        float speed = (mType == LT_Flicker || mType == LT_Pulse) ? 0.1f : 0.05f;
        if (mBrightness >= mPhase)
            mBrightness -= mTicksToAdvance * speed;
        else
            mBrightness += mTicksToAdvance * speed;

        if (std::abs(mBrightness - mPhase) < speed)
        {
            if (mType == LT_Flicker || mType == LT_FlickerSlow)
                mPhase = 0.25f + Misc::Rng::rollClosedProbability() * 0.75f;
            else // if (mType == LT_Pulse || mType == LT_PulseSlow)
                mPhase = mPhase <= 0.5f ? 1.f : 0.25f;
        }

        const float result = mBrightness * node->getActorFade();

        light->setDiffuse(mDiffuseColor * result);
        light->setSpecular(mSpecularColor * result);

        if (mType == LT_Flicker || mType == LT_FlickerSlow)
            node->setFlameOffset(getFlameOffset(node->getRadius(), time));

        traverse(node, nv);
    }

    void LightController::setDiffuse(const osg::Vec4f& color)
    {
        mDiffuseColor = color;
    }

    void LightController::setSpecular(const osg::Vec4f& color)
    {
        mSpecularColor = color;
    }

}
