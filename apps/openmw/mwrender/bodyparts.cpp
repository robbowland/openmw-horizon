#include "bodyparts.hpp"

#include <algorithm>
#include <array>

#include <osg/Node>
#include <osg/Transform>

#include <components/sceneutil/util.hpp>

namespace MWRender
{
    namespace
    {
        // From the bone to the skin of a person, by the end of the bone's name.
        constexpr std::array<std::pair<std::string_view, float>, 14> sGirths{ {
            { "Head", 8.f },
            { "Neck", 6.f },
            { "Spine", 11.f },
            { "Spine1", 12.f },
            { "Spine2", 13.f },
            { "Pelvis", 11.f },
            { "Clavicle", 8.f },
            { "UpperArm", 5.5f },
            { "Forearm", 4.5f },
            { "Hand", 5.f },
            { "Thigh", 8.f },
            { "Calf", 6.f },
            { "Foot", 5.f },
            { "Toe0", 3.5f },
        } };
        // The length of the thigh that belongs to them.
        constexpr float sThighLength = 32.4f;

        bool contains(std::string_view name, std::string_view part)
        {
            return Misc::StringUtils::ciFind(name, part) != std::string_view::npos;
        }

        bool isBiped(std::string_view name)
        {
            return contains(name, "Bip01");
        }

        /// A foot is one piece: of its toes, the joint that all others hang from is enough.
        bool isLesserToe(std::string_view name)
        {
            return contains(name, "Toe") && !Misc::StringUtils::ciEndsWith(name, "Toe0");
        }

        /// Whether flesh hangs on it: not a mesh, a finger, or the root that a biped's pelvis shares its place with.
        bool isJoint(std::string_view name, bool biped)
        {
            if (biped)
                return isBiped(name) && !Misc::StringUtils::ciEndsWith(name, "Bip01") && !contains(name, "Finger")
                    && !contains(name, "Footsteps") && !contains(name, "Nub") && !isLesserToe(name);
            constexpr std::array<std::string_view, 7> others{ "Tri ", "Bounding Box", "Shadow", "Emitter", "Spray",
                "Steam", ".nif" };
            return std::ranges::none_of(others, [&](std::string_view other) { return contains(name, other); });
        }

        /// A bone that a mod hangs on every skeleton holds a sheath, a pack or a ring, or only guides an animation.
        bool isAddedByMod(const osg::Node& node)
        {
            return SceneUtil::hasUserDescription(&node, "CustomBone")
                || (node.getNumParents() != 0 && isAddedByMod(*node.getParent(0)));
        }

        float getGirth(std::string_view bone, float length, float size)
        {
            for (const auto& [name, girth] : sGirths)
                if (isBiped(bone) && Misc::StringUtils::ciEndsWith(bone, name))
                    return girth * size;
            return std::clamp(0.3f * length, 3.f, 15.f);
        }

        /// By the names of the bones, or their length.
        void guessFlesh(std::vector<BodyJoint>& joints)
        {
            float size = 1.f;
            for (const BodyJoint& joint : joints)
                if (Misc::StringUtils::ciEqual(joint.mName, "Bip01 L Calf") && joint.mParent)
                    size = (joint.mPosition - joints[*joint.mParent].mPosition).length() / sThighLength;
            for (BodyJoint& joint : joints)
            {
                float length = 0.f; // to the next joint, or from the one before
                for (const BodyJoint& next : joints)
                    if (next.mParent && &joints[*next.mParent] == &joint)
                        length = std::max(length, (next.mPosition - joint.mPosition).length());
                const bool isEnd = length == 0.f;
                osg::Vec3f onwards = joint.mParent ? joint.mPosition - joints[*joint.mParent].mPosition : osg::Vec3f();
                if (isEnd)
                    length = onwards.normalize();
                joint.mGirth = getGirth(joint.mName, length, size);
                if (isEnd && joint.mParent)
                    joint.mTip = joint.mPosition + onwards * joint.mGirth; // a head, a hand, a claw
            }
        }
    }

    std::vector<BodyJoint> findBodyJoints(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes, const BodyFlesh& flesh)
    {
        const bool biped = std::ranges::any_of(nodes, [](const auto& node) { return isBiped(node.first); });
        std::vector<std::pair<std::size_t, BodyJoint>> found; // with how deep each is in the tree
        for (const auto& [name, node] : nodes)
        {
            const auto measured = flesh.find(name);
            if (!isJoint(name, biped) || isAddedByMod(*node) || (!flesh.empty() && measured == flesh.end()))
                continue;
            const osg::NodePath path = node->getParentalNodePaths()[0];
            const osg::Matrix world = osg::computeLocalToWorld(path);
            BodyJoint joint{ std::string(name), node, world.getTrans(), std::nullopt, 0.f, std::nullopt };
            if (measured != flesh.end())
            {
                joint.mGirth = measured->second.mGirth * osg::Vec3f(world(0, 0), world(0, 1), world(0, 2)).length();
                if (measured->second.mTip)
                    joint.mTip = *measured->second.mTip * world;
            }
            found.push_back({ path.size(), std::move(joint) });
        }
        std::ranges::stable_sort(found, {}, &std::pair<std::size_t, BodyJoint>::first);

        std::vector<BodyJoint> joints;
        std::map<const osg::Node*, std::size_t> indices;
        for (auto& [depth, joint] : found)
        {
            indices.emplace(joint.mNode, joints.size());
            joints.push_back(std::move(joint));
        }
        for (BodyJoint& joint : joints)
            for (const osg::Node* above = joint.mNode; above->getNumParents() > 0 && !joint.mParent;)
            {
                above = above->getParent(0);
                if (const auto parent = indices.find(above); parent != indices.end())
                    joint.mParent = parent->second;
            }
        if (flesh.empty())
            guessFlesh(joints);
        return joints;
    }

    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes, const BodyFlesh& flesh)
    {
        const std::vector<BodyJoint> joints = findBodyJoints(nodes, flesh);
        std::vector<MWMechanics::BodyPart> parts;
        for (const BodyJoint& joint : joints)
        {
            if (joint.mParent)
            {
                const BodyJoint& start = joints[*joint.mParent];
                parts.push_back({ start.mName, start.mPosition, joint.mPosition, start.mGirth });
            }
            if (joint.mTip)
                parts.push_back({ joint.mName, joint.mPosition, *joint.mTip, joint.mGirth });
        }
        return parts;
    }
}
