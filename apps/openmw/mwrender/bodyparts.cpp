#include "bodyparts.hpp"

#include <algorithm>
#include <array>
#include <map>
#include <set>

#include <osg/Node>
#include <osg/Transform>

#include <components/misc/strings/algorithm.hpp>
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

        /// Whether flesh hangs on it: not a mesh, a finger, or the root that a biped's pelvis shares its place with.
        bool isJoint(std::string_view name, bool biped)
        {
            if (biped)
                return isBiped(name) && !Misc::StringUtils::ciEndsWith(name, "Bip01") && !contains(name, "Finger")
                    && !contains(name, "Footsteps") && !contains(name, "Nub");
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
    }

    std::vector<BodyJoint> findBodyJoints(std::span<const std::pair<std::string_view, const osg::Node*>> nodes)
    {
        const bool biped = std::ranges::any_of(nodes, [](const auto& node) { return isBiped(node.first); });
        std::vector<std::pair<std::size_t, BodyJoint>> found; // with how deep each is in the tree
        for (const auto& [name, node] : nodes)
            if (isJoint(name, biped) && !isAddedByMod(*node))
            {
                const osg::NodePath path = node->getParentalNodePaths()[0];
                found.push_back({ path.size(),
                    { std::string(name), node, osg::computeLocalToWorld(path).getTrans(), std::nullopt } });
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
            if (length == 0.f && joint.mParent)
                length = (joint.mPosition - joints[*joint.mParent].mPosition).length();
            joint.mGirth = getGirth(joint.mName, length, size);
        }
        return joints;
    }

    std::vector<MWMechanics::BodyPart> findBodyParts(
        std::span<const std::pair<std::string_view, const osg::Node*>> nodes)
    {
        const std::vector<BodyJoint> joints = findBodyJoints(nodes);
        std::vector<MWMechanics::BodyPart> parts;
        std::set<std::size_t> inner;
        for (const BodyJoint& joint : joints)
        {
            if (!joint.mParent)
                continue;
            const BodyJoint& start = joints[*joint.mParent];
            parts.push_back({ start.mName, start.mPosition, joint.mPosition, start.mGirth });
            inner.insert(*joint.mParent);
        }
        // The end of a limb goes on a little: a head, a hand, a claw.
        for (std::size_t i = 0; i < joints.size(); ++i)
        {
            const BodyJoint& joint = joints[i];
            if (!joint.mParent || inner.contains(i))
                continue;
            osg::Vec3f onwards = joint.mPosition - joints[*joint.mParent].mPosition;
            onwards.normalize();
            parts.push_back({ joint.mName, joint.mPosition, joint.mPosition + onwards * joint.mGirth, joint.mGirth });
        }
        return parts;
    }
}
