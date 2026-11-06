#ifndef OPENMW_MWRENDER_FOOTIKSOLVER_H
#define OPENMW_MWRENDER_FOOTIKSOLVER_H

#include <osg/Matrix>
#include <osg/Quat>
#include <osg/Vec3f>

#include <algorithm>
#include <cmath>

namespace MWRender::FootIk
{
    // Local matrices of one leg's chain: thigh (hip joint), calf (knee), foot (ankle).
    struct LegPose
    {
        osg::Matrix mThigh;
        osg::Matrix mCalf;
        osg::Matrix mFoot;
    };

    // Rotates a bone's model-space matrix by q about its own origin.
    inline osg::Matrix rotateAboutOrigin(const osg::Matrix& model, const osg::Quat& q)
    {
        const osg::Vec3d origin = model.getTrans();
        return model * osg::Matrix::translate(-origin) * osg::Matrix::rotate(q) * osg::Matrix::translate(origin);
    }

    // Two-bone leg IK after ozz-animation's foot IK sample and IKTwoBoneJob (MIT, Guillaume Blanc): the ankle is moved
    // by lift (model space) from where the animation put it, the knee keeps bending the way it bent (the knee's offset
    // from the hip-ankle line, or forward when the leg is straight), a target near full extension is softened rather
    // than snapping the leg straight, and the foot then takes its animated orientation turned by tilt (model space).
    // thighParent is the model-space matrix of the thigh's parent. Returns the ankle's animated model-space position.
    inline osg::Vec3f solveLeg(const osg::Matrix& thighParent, LegPose& pose, const osg::Vec3f& lift,
        const osg::Quat& tilt, const osg::Vec3f& forward, float soften = 0.97f)
    {
        const osg::Matrix thigh = pose.mThigh * thighParent;
        const osg::Matrix calf = pose.mCalf * thigh;
        const osg::Matrix foot = pose.mFoot * calf;
        const osg::Vec3f a = thigh.getTrans();
        const osg::Vec3f b = calf.getTrans();
        const osg::Vec3f c = foot.getTrans();

        const float upper = (b - a).length();
        const float lower = (c - b).length();
        if (lift.length2() < 1e-4f)
        {
            // Nothing to reach: only the foot turns.
            osg::Matrix newFoot = foot;
            newFoot.setTrans(osg::Vec3d());
            newFoot = newFoot * osg::Matrix::rotate(tilt) * osg::Matrix::translate(c);
            pose.mFoot = newFoot * osg::Matrix::inverse(calf);
            return c;
        }
        osg::Vec3f toTarget = c + lift - a;
        float distance = toTarget.length();
        if (upper < 1e-3f || lower < 1e-3f || distance < 1e-3f)
            return c;
        const osg::Vec3f dir = toTarget / distance;

        // Soften (ozz): past soften x the chain's reach (or the animation's own extension, if more) the target eases
        // towards full extension and never reaches it; a leg left where the animation put it is never changed.
        const float reach = upper + lower;
        const float straight = std::max(reach * std::clamp(soften, 0.f, 1.f), (c - a).length());
        const float easing = reach - straight;
        if (distance > straight && easing > 0.f)
        {
            const float alpha = (distance - straight) / easing;
            const float ratio = 81.f / std::pow(alpha + 3.f, 4.f);
            distance = straight + easing - easing * ratio;
        }
        distance = std::clamp(distance, std::abs(upper - lower) + 1e-2f, reach - 1e-2f);

        // Bend plane: the knee's offset from the hip-ankle line now; forward when the leg is about straight or a
        // little overextended (a knee bends forward).
        osg::Vec3f ankleLine = c - a;
        ankleLine.normalize();
        osg::Vec3f pole = (b - a) - ankleLine * ((b - a) * ankleLine);
        const float offset = pole.length();
        if (offset < 0.02f * upper || (offset < 0.1f * upper && pole * forward < 0.f))
            pole = forward;
        pole -= dir * (pole * dir);
        if (pole.length2() < 1e-6f)
            return c;
        pole.normalize();

        // Law of cosines for the hip's angle between the hip-ankle line and the thigh.
        const float cosHip
            = std::clamp((upper * upper + distance * distance - lower * lower) / (2.f * upper * distance), -1.f, 1.f);
        const float sinHip = std::sqrt(1.f - cosHip * cosHip);
        const osg::Vec3f knee = a + dir * (upper * cosHip) + pole * (upper * sinHip);
        const osg::Vec3f ankle = a + dir * distance;

        osg::Quat hipTurn;
        hipTurn.makeRotate(b - a, knee - a);
        const osg::Matrix newThigh = rotateAboutOrigin(thigh, hipTurn);
        const osg::Matrix movedCalf = pose.mCalf * newThigh;
        const osg::Vec3f newKnee = movedCalf.getTrans();
        const osg::Vec3f movedAnkle = (pose.mFoot * movedCalf).getTrans();
        osg::Quat kneeTurn;
        kneeTurn.makeRotate(movedAnkle - newKnee, ankle - newKnee);
        const osg::Matrix newCalf = rotateAboutOrigin(movedCalf, kneeTurn);

        // The foot keeps its animated orientation, turned by tilt, at its new place.
        osg::Matrix newFoot = foot;
        newFoot.setTrans(osg::Vec3d());
        newFoot = newFoot * osg::Matrix::rotate(tilt) * osg::Matrix::translate((pose.mFoot * newCalf).getTrans());

        pose.mThigh = newThigh * osg::Matrix::inverse(thighParent);
        pose.mCalf = newCalf * osg::Matrix::inverse(newThigh);
        pose.mFoot = newFoot * osg::Matrix::inverse(newCalf);
        return c;
    }
}

#endif
