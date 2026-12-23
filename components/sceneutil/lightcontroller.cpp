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

    // A flame licks about its wick: its light comes from beside it now and then, so that its shadows sway, and wavers.
    // A candle's moves fast and little, a hearth's slowly and wider, and a flame that burns brighter stands taller. It
    // is as bright as a still light on average. Vanilla's flicker, between a quarter and full, dims every room.
    LightController::Flame LightController::getFlame(float radius, double time) const
    {
        const float size = std::clamp(radius / 512.f, 0.f, 1.f);
        const float reach = 0.8f + 2.7f * size;
        const float pace = (7.f - 3.5f * size) * (mType == LT_Flicker ? 1.5f : 1.f); // radians a second
        const float at = static_cast<float>(std::fmod(time, 3600.0)) * pace + mFlamePhase;
        const auto waver
            = [&](float phase) { return 0.6f * std::sin(at + phase) + 0.4f * std::sin(2.7f * (at + phase) + phase); };
        const float burning = 0.7f * waver(6.f) + 0.3f * std::sin(6.1f * at);
        return { .mOffset = osg::Vec3f(waver(0.f), waver(2.f), 0.8f * burning) * reach,
            .mBrightness = 1.f + (0.05f + 0.09f * size) * burning };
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

        if (mType == LT_Flicker || mType == LT_FlickerSlow)
        {
            const Flame flame = getFlame(node->getRadius(), time);
            light->setDiffuse(mDiffuseColor * (flame.mBrightness * node->getActorFade()));
            light->setSpecular(mSpecularColor * (flame.mBrightness * node->getActorFade()));
            node->setFlameOffset(flame.mOffset);
            traverse(node, nv);
            return;
        }

        // Updating pulses at 15 FPS like vanilla.
        constexpr float updateRate = 15.f;
        mTicksToAdvance
            = static_cast<float>(time - mStartTime - mLastTime) * updateRate * 0.25f + mTicksToAdvance * 0.75f;
        mLastTime = time - mStartTime;

        float speed = mType == LT_Pulse ? 0.1f : 0.05f;
        if (mBrightness >= mPhase)
            mBrightness -= mTicksToAdvance * speed;
        else
            mBrightness += mTicksToAdvance * speed;

        if (std::abs(mBrightness - mPhase) < speed)
            mPhase = mPhase <= 0.5f ? 1.f : 0.25f;

        const float result = mBrightness * node->getActorFade();

        light->setDiffuse(mDiffuseColor * result);
        light->setSpecular(mSpecularColor * result);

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
