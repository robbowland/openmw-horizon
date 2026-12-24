#include "animationbindings.hpp"

#include <algorithm>
#include <cmath>

#include <osg/Math>

#include <components/lua/luastate.hpp>
#include <components/lua/utilpackage.hpp>
#include <components/misc/convert.hpp>
#include <components/misc/finitevalues.hpp>
#include <components/misc/strings/lower.hpp>
#include <components/sceneutil/positionattitudetransform.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/mechanicsmanager.hpp"
#include "../mwbase/world.hpp"

#include "../mwmechanics/character.hpp"
#include "../mwrender/actoranimation.hpp"
#include "../mwrender/npcanimation.hpp"

#include "context.hpp"
#include "luamanagerimp.hpp"

namespace MWLua
{
    namespace
    {
        using BlendMask = MWRender::Animation::BlendMask;
        using BoneGroup = MWRender::Animation::BoneGroup;
        using Priority = MWMechanics::Priority;
        using AnimationPriorities = MWRender::Animation::AnimPriority;

        const MWWorld::Ptr& getMutablePtrOrThrow(const Object& object)
        {
            const MWWorld::Ptr& ptr = object.ptr();
            if (!ptr.getRefData().isEnabled())
                throw std::runtime_error("Can't use a disabled object");

            return ptr;
        }

        MWRender::Animation* getMutableAnimationOrThrow(const Object& object)
        {
            const MWWorld::Ptr& ptr = getMutablePtrOrThrow(object);
            auto world = MWBase::Environment::get().getWorld();
            MWRender::Animation* anim = world->getAnimation(ptr);
            if (!anim)
                throw std::runtime_error("Object has no animation");
            return anim;
        }

        // Cosmetic actions (dirt, wounds, ground lean) skip an actor that was removed, disabled or unloaded before the
        // action ran, instead of failing
        MWRender::Animation* getShownAnimation(const Object& object)
        {
            const MWWorld::Ptr& ptr = object.ptrOrEmpty();
            if (ptr.isEmpty() || !ptr.getRefData().isEnabled())
                return nullptr;
            return MWBase::Environment::get().getWorld()->getAnimation(ptr);
        }

        const MWRender::Animation* getConstAnimationOrThrow(const Object& object)
        {
            auto world = MWBase::Environment::get().getWorld();
            const MWRender::Animation* anim = world->getAnimation(object.ptr());
            if (!anim)
                throw std::runtime_error("Object has no animation");
            return anim;
        }

        std::size_t parseSide(std::string_view side)
        {
            if (side == "left")
                return 0;
            if (side == "right")
                return 1;
            throw std::runtime_error("Expected \"left\" or \"right\", got \"" + std::string(side) + "\"");
        }

        MWRender::HandTarget parseHandTarget(const sol::table& options)
        {
            const auto vector = [&](std::string_view name) -> std::optional<osg::Vec3f> {
                const auto value = options.get<sol::optional<Misc::FiniteVec3f>>(name);
                if (!value)
                    return std::nullopt;
                return Misc::Convert::toOsg(static_cast<glm::vec3>(*value));
            };
            const auto number = [&](std::string_view name) -> std::optional<float> {
                const auto value = options.get<sol::optional<Misc::FiniteFloat>>(name);
                if (!value)
                    return std::nullopt;
                return static_cast<float>(*value);
            };
            MWRender::HandTarget target;
            const std::optional<osg::Vec3f> position = vector("position");
            if (!position)
                throw std::runtime_error("setHandTarget: position has to be a vector");
            target.mPosition = *position;
            target.mTo = vector("to");
            target.mFollow = vector("follow");
            target.mSwing = std::clamp(number("swing").value_or(0.f), 0.f, 1.f);
            target.mStick = std::max(number("stick").value_or(0.f), 0.f);
            target.mMeets = options.get_or("meets", false);
            target.mNormal = vector("normal");
            target.mPalm = vector("palm");
            target.mFingers = vector("fingers");
            target.mElbow = vector("elbow");
            const std::string touch = options.get_or<std::string>("touch", "palm");
            if (touch == "palm")
                target.mTouch = MWRender::HandTarget::Touch::Palm;
            else if (touch == "fingers")
                target.mTouch = MWRender::HandTarget::Touch::Fingers;
            else if (touch == "grip")
                target.mTouch = MWRender::HandTarget::Touch::Grip;
            else if (touch == "wrist")
                target.mTouch = MWRender::HandTarget::Touch::Wrist;
            else
                throw std::runtime_error("setHandTarget: touch is \"palm\", \"fingers\", \"grip\" or \"wrist\"");
            target.mTurn = std::clamp(number("turn").value_or(1.f), 0.f, 1.f);
            target.mWeight = std::clamp(number("weight").value_or(1.f), 0.f, 1.f);
            target.mSeconds = std::max(number("seconds").value_or(target.mSeconds), 0.f);
            target.mRelease = std::max(number("release").value_or(target.mSeconds), 0.f);
            target.mCurl = number("curl");
            target.mBelow = options.get_or("below", static_cast<int>(MWMechanics::Priority_Hit));
            target.mGroup = Misc::StringUtils::lowerCase(options.get_or<std::string>("group", ""));
            target.mToward = options.get_or("toward", false);
            target.mPin = options.get_or("pin", false);
            return target;
        }

        AnimationPriorities getPriorityArgument(const sol::table& args)
        {
            auto asPriorityEnum = args.get<sol::optional<Priority>>("priority");
            if (asPriorityEnum)
                return asPriorityEnum.value();

            auto asTable = args.get<sol::optional<sol::table>>("priority");
            if (asTable)
            {
                AnimationPriorities priorities = AnimationPriorities(Priority::Priority_Default);
                for (const auto& entry : asTable.value())
                {
                    if (!entry.first.is<BoneGroup>() || !entry.second.is<Priority>())
                        throw std::runtime_error("Priority table must consist of BoneGroup-Priority pairs only");
                    auto group = entry.first.as<BoneGroup>();
                    auto priority = entry.second.as<Priority>();
                    if (group < 0 || group >= BoneGroup::Num_BoneGroups)
                        throw std::runtime_error("Invalid bonegroup: " + std::to_string(group));
                    priorities[group] = priority;
                }

                return priorities;
            }

            return Priority::Priority_Default;
        }

        MWRender::BodyDrop readBodyDrop(const sol::table& options)
        {
            MWRender::BodyDrop drop;
            if (const auto seconds = options.get<sol::optional<Misc::FiniteFloat>>("seconds"))
                drop.mSeconds = std::clamp(static_cast<float>(*seconds), 0.f, 10.f);
            const auto push = options.get<sol::optional<glm::vec3>>("push");
            const auto at = options.get<sol::optional<glm::vec3>>("at");
            if (push.has_value() != at.has_value())
                throw std::runtime_error("dropBody: `push` and `at` go together");
            if (push)
            {
                drop.mPush = Misc::Convert::toOsg(*push);
                drop.mPushedAt = Misc::Convert::toOsg(*at);
            }
            if (const auto velocity = options.get<sol::optional<glm::vec3>>("velocity"))
                drop.mVelocity = Misc::Convert::toOsg(*velocity);
            if (const auto pose = options.get<sol::optional<sol::table>>("pose"))
                for (const auto& [bone, transform] : *pose)
                    drop.mPose.emplace(LuaUtil::cast<std::string>(bone),
                        Misc::Convert::toOsg(LuaUtil::cast<LuaUtil::TransformM>(transform).mM));
            return drop;
        }

        MWRender::BoneSpring readBoneSpring(const sol::table& options)
        {
            const auto number = [&](std::string_view name, float lowest, float highest, float unless) {
                const auto given = options.get<sol::optional<Misc::FiniteFloat>>(name);
                return given ? std::clamp(static_cast<float>(*given), lowest, highest) : unless;
            };
            MWRender::BoneSpring spring;
            spring.mFrequency = number("frequency", 0.1f, 20.f, spring.mFrequency);
            spring.mDamping = number("damping", 0.f, 1.f, spring.mDamping);
            spring.mLag = number("lag", 0.f, 3.f, spring.mLag);
            spring.mSink = number("sink", 0.f, 3.f, spring.mLag);
            spring.mLean = number("lean", 0.f, 1.f, spring.mLean);
            spring.mLevel = number("level", 0.f, 1.f, spring.mLevel);
            spring.mGive = number("give", 0.f, 100.f, spring.mGive);
            spring.mLimit = osg::DegreesToRadians(number("limit", 0.f, 90.f, osg::RadiansToDegrees(spring.mLimit)));
            spring.mShift = number("shift", 0.f, 50.f, spring.mShift);
            if (const auto follows = options.get<sol::optional<std::string>>("follows"))
            {
                if (*follows != "bone" && *follows != "actor")
                    throw std::runtime_error("setBoneSpring: `follows` is \"bone\" or \"actor\"");
                spring.mFollowsBone = *follows == "bone";
            }
            if (const auto below = options.get<sol::optional<Priority>>("below"))
                spring.mBelow = *below;
            if (const auto grips = options.get<sol::optional<std::string>>("grips"))
                spring.mGrips = Misc::StringUtils::lowerCase(*grips);
            if (const auto weightAt = options.get<sol::optional<glm::vec3>>("weightAt"))
            {
                spring.mWeightAt = Misc::Convert::toOsg(*weightAt);
                if (spring.mWeightAt->length() < 1.f)
                    throw std::runtime_error("setBoneSpring: `weightAt` is at least one unit from the joint");
            }
            if (const auto hinge = options.get<sol::optional<glm::vec3>>("hinge"))
            {
                spring.mHinge = Misc::Convert::toOsg(*hinge);
                if (spring.mHinge->normalize() < 1e-3f)
                    throw std::runtime_error("setBoneSpring: `hinge` is an axis, not zero");
            }
            return spring;
        }
    }

    sol::table initAnimationPackage(const Context& context)
    {
        using Misc::FiniteFloat;

        auto view = context.sol();
        auto mechanics = MWBase::Environment::get().getMechanicsManager();

        sol::table api(view, sol::create);

        api["PRIORITY"]
            = LuaUtil::makeStrictReadOnly(LuaUtil::tableFromPairs<std::string_view, MWMechanics::Priority>(view,
                {
                    { "Default", MWMechanics::Priority::Priority_Default },
                    { "WeaponLowerBody", MWMechanics::Priority::Priority_WeaponLowerBody },
                    { "SneakIdleLowerBody", MWMechanics::Priority::Priority_SneakIdleLowerBody },
                    { "SwimIdle", MWMechanics::Priority::Priority_SwimIdle },
                    { "Jump", MWMechanics::Priority::Priority_Jump },
                    { "Movement", MWMechanics::Priority::Priority_Movement },
                    { "Hit", MWMechanics::Priority::Priority_Hit },
                    { "Weapon", MWMechanics::Priority::Priority_Weapon },
                    { "Block", MWMechanics::Priority::Priority_Block },
                    { "Knockdown", MWMechanics::Priority::Priority_Knockdown },
                    { "Torch", MWMechanics::Priority::Priority_Torch },
                    { "Storm", MWMechanics::Priority::Priority_Storm },
                    { "Death", MWMechanics::Priority::Priority_Death },
                    { "Scripted", MWMechanics::Priority::Priority_Scripted },
                }));

        api["BLEND_MASK"] = LuaUtil::makeStrictReadOnly(LuaUtil::tableFromPairs<std::string_view, BlendMask>(view,
            {
                { "LowerBody", BlendMask::BlendMask_LowerBody },
                { "Torso", BlendMask::BlendMask_Torso },
                { "LeftArm", BlendMask::BlendMask_LeftArm },
                { "RightArm", BlendMask::BlendMask_RightArm },
                { "UpperBody", BlendMask::BlendMask_UpperBody },
                { "All", BlendMask::BlendMask_All },
            }));

        api["BONE_GROUP"] = LuaUtil::makeStrictReadOnly(LuaUtil::tableFromPairs<std::string_view, BoneGroup>(view,
            {
                { "LowerBody", BoneGroup::BoneGroup_LowerBody },
                { "Torso", BoneGroup::BoneGroup_Torso },
                { "LeftArm", BoneGroup::BoneGroup_LeftArm },
                { "RightArm", BoneGroup::BoneGroup_RightArm },
            }));

        api["hasAnimation"] = [](const LObject& object) -> bool {
            return MWBase::Environment::get().getWorld()->getAnimation(object.ptr()) != nullptr;
        };

        // equivalent to MWScript's SkipAnim
        api["skipAnimationThisFrame"] = [mechanics](const SelfObject& object) {
            const MWWorld::Ptr& ptr = getMutablePtrOrThrow(object);
            // This sets a flag that is only used during the update pass, so
            // there's no need to queue
            mechanics->skipAnimation(ptr);
        };

        api["getTextKeyTime"] = [](const LObject& object, std::string_view key) -> sol::optional<float> {
            float time = getConstAnimationOrThrow(object)->getTextKeyTime(key);
            if (time >= 0.f)
                return time;
            return sol::nullopt;
        };
        api["isPlaying"] = [](const LObject& object, std::string_view groupname) {
            return getConstAnimationOrThrow(object)->isPlaying(groupname);
        };
        api["getCurrentTime"] = [](const LObject& object, std::string_view groupname) -> sol::optional<float> {
            float time = getConstAnimationOrThrow(object)->getCurrentTime(groupname);
            if (time >= 0.f)
                return time;
            return sol::nullopt;
        };
        api["isLoopingAnimation"] = [](const LObject& object, std::string_view groupname) {
            return getConstAnimationOrThrow(object)->isLoopingAnimation(groupname);
        };
        api["cancel"] = [](const SelfObject& object, std::string_view groupname) {
            return getMutableAnimationOrThrow(object)->disable(groupname);
        };
        api["setLoopingEnabled"] = [](const SelfObject& object, std::string_view groupname, bool enabled) {
            return getMutableAnimationOrThrow(object)->setLoopingEnabled(groupname, enabled);
        };
        // MWRender::Animation::getInfo can also return the current speed multiplier, but this is never used.
        api["getCompletion"] = [](const LObject& object, std::string_view groupname) -> sol::optional<float> {
            float completion = 0.f;
            if (getConstAnimationOrThrow(object)->getInfo(groupname, &completion))
                return completion;
            return sol::nullopt;
        };
        api["getLoopCount"] = [](const LObject& object, std::string groupname) -> sol::optional<uint32_t> {
            uint32_t loops = 0;
            if (getConstAnimationOrThrow(object)->getInfo(groupname, nullptr, nullptr, &loops))
                return loops;
            return sol::nullopt;
        };
        api["getSpeed"] = [](const LObject& object, std::string groupname) -> sol::optional<float> {
            float speed = 0.f;
            if (getConstAnimationOrThrow(object)->getInfo(groupname, nullptr, &speed, nullptr))
                return speed;
            return sol::nullopt;
        };
        api["setSpeed"] = [](const SelfObject& object, std::string groupname, const FiniteFloat speed) {
            getMutableAnimationOrThrow(object)->adjustSpeedMult(groupname, speed);
        };
        api["setMovementPose"] = [](const SelfObject& object, std::string_view group, std::string_view pose,
                                     const FiniteFloat weight) {
            return getMutableAnimationOrThrow(object)->setMovementPose(group, pose, weight);
        };
        api["getMovementPoseWeight"] = [](const LObject& object, std::string_view group, std::string_view pose) {
            return getConstAnimationOrThrow(object)->getMovementPoseWeight(group, pose);
        };
        api["getActiveGroup"] = [](const LObject& object, MWRender::BoneGroup boneGroup) -> std::string_view {
            if (boneGroup < 0 || boneGroup >= BoneGroup::Num_BoneGroups)
                throw std::runtime_error("Invalid bonegroup: " + std::to_string(boneGroup));
            return getConstAnimationOrThrow(object)->getActiveGroup(boneGroup);
        };

        // Clears out the animation queue, and cancel any animation currently playing from the queue
        api["clearAnimationQueue"] = [mechanics](const SelfObject& object, bool clearScripted) {
            const MWWorld::Ptr& ptr = getMutablePtrOrThrow(object);
            mechanics->clearAnimationQueue(ptr, clearScripted);
        };

        // Extended variant of MWScript's PlayGroup and LoopGroup
        api["playQueued"] = sol::overload(
            [mechanics](const SelfObject& object, const std::string& groupname, const sol::table& options) {
                uint32_t numberOfLoops = options.get_or("loops", std::numeric_limits<uint32_t>::max());
                float speed = options.get_or("speed", 1.f);
                std::string startKey = options.get_or<std::string>("startKey", "start");
                std::string stopKey = options.get_or<std::string>("stopKey", "stop");
                bool forceLoop = options.get_or("forceLoop", false);

                const MWWorld::Ptr& ptr = getMutablePtrOrThrow(object);
                mechanics->playAnimationGroupLua(ptr, groupname, numberOfLoops, speed, startKey, stopKey, forceLoop);
            },
            [mechanics](const SelfObject& object, const std::string& groupname) {
                const MWWorld::Ptr& ptr = getMutablePtrOrThrow(object);
                mechanics->playAnimationGroupLua(
                    ptr, groupname, std::numeric_limits<int>::max(), 1, "start", "stop", false);
            });

        api["playBlended"] = [](const SelfObject& object, std::string_view groupName, const sol::table& options) {
            uint32_t loops = options.get_or("loops", 0u);
            MWRender::Animation::AnimPriority priority = getPriorityArgument(options);
            BlendMask blendMask = options.get_or("blendMask", BlendMask::BlendMask_All);
            bool autoDisable = options.get_or("autoDisable", true);
            float speed = options.get_or("speed", 1.0f);
            std::string start = options.get_or<std::string>("startKey", "start");
            std::string stop = options.get_or<std::string>("stopKey", "stop");
            float startPoint = options.get_or("startPoint", 0.0f);
            bool forceLoop = options.get_or("forceLoop", false);

            const std::string lowerGroup = Misc::StringUtils::lowerCase(groupName);

            auto animation = getMutableAnimationOrThrow(object);
            animation->play(lowerGroup, priority, blendMask, autoDisable, speed, start, stop, startPoint, loops,
                forceLoop || animation->isLoopingAnimation(lowerGroup));
        };

        api["hasGroup"] = [](const LObject& object, std::string_view groupname) -> bool {
            const MWRender::Animation* anim = getConstAnimationOrThrow(object);
            return anim->hasAnimation(groupname);
        };

        // Note: This checks the nodemap, and does not read the scene graph itself, and so should be thread safe.
        api["hasBone"] = [](const LObject& object, std::string_view bonename) -> bool {
            const MWRender::Animation* anim = getConstAnimationOrThrow(object);
            return anim->getNode(bonename) != nullptr;
        };

        // Reads the scene graph: scripts run before its update traversal or beside culling and drawing, neither of
        // which moves a bone.
        api["getBoneTransform"]
            = [](const LObject& object, std::string_view bone) -> sol::optional<LuaUtil::TransformM> {
            const std::optional<osg::Matrixf> transform = getConstAnimationOrThrow(object)->getNodeWorldTransform(bone);
            if (!transform)
                return sol::nullopt;
            return LuaUtil::asTransform(Misc::Convert::toGlm(*transform));
        };

        // Creature ground (slope) alignment. Options are validated here and applied on the main
        // thread; returns false for actors without a slope transform (setting off or ineligible).
        api["setGroundAlignment"] = [context](const SelfObject& object, const sol::table& options) -> bool {
            const MWRender::Animation* current = getConstAnimationOrThrow(object);
            const auto state = current->getGroundAlignment();
            if (!state)
                return false;
            SceneUtil::CreatureSlope::Params params = state->mParams;
            if (auto enabled = options.get<sol::optional<bool>>("enabled"))
                params.mEnabled = *enabled;
            if (auto maxLean = options.get<sol::optional<Misc::FiniteFloat>>("maxLean"))
                params.mMaxLean = osg::DegreesToRadians(std::clamp(static_cast<float>(*maxLean), 0.f, 45.f));
            if (auto maxSupport = options.get<sol::optional<Misc::FiniteFloat>>("maxSupport"))
                params.mMinSupportZ
                    = std::cos(osg::DegreesToRadians(std::clamp(static_cast<float>(*maxSupport), 0.f, 60.f)));
            if (auto responsiveness = options.get<sol::optional<Misc::FiniteFloat>>("responsiveness"))
                params.mResponsiveness = std::clamp(static_cast<float>(*responsiveness), 0.1f, 60.f);
            if (auto sink = options.get<sol::optional<Misc::FiniteFloat>>("sink"))
                params.mSink = std::clamp(static_cast<float>(*sink), 0.f, 2.f);
            if (auto corpseMaxLean = options.get<sol::optional<Misc::FiniteFloat>>("corpseMaxLean"))
                params.mCorpseMaxLean
                    = osg::DegreesToRadians(std::clamp(static_cast<float>(*corpseMaxLean), 0.f, 45.f));
            context.mLuaManager->addAction(
                [object = Object(object), params] {
                    if (MWRender::Animation* anim = getShownAnimation(object))
                        anim->setGroundAlignment(params);
                },
                "setGroundAlignmentAction");
            return true;
        };

        api["getGroundAlignment"] = [](sol::this_state lua, const LObject& object) -> sol::object {
            const auto state = getConstAnimationOrThrow(object)->getGroundAlignment();
            if (!state)
                return sol::nil;
            sol::table result(lua, sol::create);
            result["enabled"] = state->mParams.mEnabled;
            result["maxLean"] = osg::RadiansToDegrees(state->mParams.mMaxLean);
            result["maxSupport"]
                = osg::RadiansToDegrees(std::acos(std::clamp(state->mParams.mMinSupportZ, -1.f, 1.f)));
            result["responsiveness"] = state->mParams.mResponsiveness;
            result["sink"] = state->mParams.mSink;
            result["corpseMaxLean"] = osg::RadiansToDegrees(state->mParams.mCorpseMaxLean);
            result["normal"] = state->mNormal;
            result["up"] = state->mUp;
            result["sinkOffset"] = state->mSinkOffset;
            result["onTerrain"] = state->mOnTerrain;
            return result;
        };

        // local: a blood stain on the actor where a hit landed (They Bleed calls it with the hit position and the blood's
        // colour); it rides the nearest bone and fades over about forty minutes
        api["addWound"] = [context](const SelfObject& object, const glm::vec3& positionIn, const Misc::Color& color,
                              sol::optional<float> radius) {
            context.mLuaManager->addAction(
                [object = Object(object), position = Misc::Convert::toOsg(positionIn),
                    color = osg::Vec3f(color.r(), color.g(), color.b()),
                    radius = radius.value_or(9.f)] {
                    if (MWRender::Animation* anim = getShownAnimation(object))
                        anim->addWound(position, color, radius);
                },
                "addWoundAction");
        };
        // local: a posture or gesture over whatever plays: the bone turned in the actor's model space, `degrees` a
        // vector of degrees about the model's x (pitch), y (roll) and z (yaw) axes, eased in over about `seconds`
        // (default 0.3; 0: at once); nil eases it back out (Stranger in a Strange Land: race posture and habits).
        // `layer` names the script's own share of the bone. Directions: files/lua_api/openmw/animation.lua
        api["setBoneTurn"] = [context](const SelfObject& object, std::string_view bone,
                                 sol::optional<glm::vec3> degrees, sol::optional<float> seconds,
                                 sol::optional<std::string_view> layer) {
            std::optional<osg::Vec3f> turn;
            if (degrees)
                turn = Misc::Convert::toOsg(*degrees);
            context.mLuaManager->addAction(
                [object = Object(object), bone = std::string(bone), turn, seconds = seconds.value_or(0.3f),
                    layer = std::string(layer.value_or(""))] {
                    if (auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object)))
                        anim->setBoneTurn(bone, turn, seconds, layer);
                },
                "setBoneTurnAction");
        };
        // Sends one of the actor's hands to something it touches, over whatever plays, and keeps it there every frame
        // while the actor or the thing moves (setting "hand ik"). `side`: "left" or "right". `target`: a table, or nil to
        // let go (over `seconds`, or the target's own `release`).
        //   position  the point touched, and normal (out of the surface: the palm lies against it) and fingers (where they
        //             point), in the axes of the world; or, with `object`, of that object, or its `bone`; or, with only
        //             `bone`, of the actor's own bone; or, with the actor itself as `object`, of the actor
        //   pin       these are in the axes of the world all the same, and the object or bone carries them from there
        //   to        the hand slides along the line from position to here, level with
        //   follow    this point, from the shoulder in the actor's axes; without `to`, over the surface through position;
        //             as far towards it as the arm gets
        //   swing     how much that point goes ahead and back with the animation's own swing of the arm, 0 (default) to 1
        //   stick     planted there: it stays where it came down until that point is this far on, then steps after it
        //   meets     the surface is on its way (a wall he runs at): the hand waits at that point until it is there
        //   palm      where the palm faces, when it doesn't lie flat on the surface
        //   touch     what is put there: "palm" (default), "fingers", "grip" (the middle of what a closing hand holds) or
        //             "wrist"
        //   turn      0 (the animation's own wrist) to 1 (default: the palm on the surface, as far as a wrist turns)
        //   curl      degrees each finger joint bends (0 flat, about 60 a fist); nil: the animation's fingers
        //   elbow     where the elbow points, in the actor's axes; nil: down and a little out
        //   weight    0 to 1 (default)
        //   seconds   to get there (default 0.3), or from the last target to this one; release: back (default the same)
        //   below     gives way at once to an animation of this priority or higher on the arm or torso (default Hit)
        //   group     only while this animation plays on the arm
        //   toward    out of reach, the hand goes for it along the line of sight instead of letting go
        api["setHandTarget"] = [context](const SelfObject& self, std::string_view sideName,
                                   const sol::optional<sol::table>& options, sol::optional<Misc::FiniteFloat> seconds) {
            const std::size_t side = parseSide(sideName);
            if (!options)
            {
                std::optional<float> release;
                if (seconds)
                    release = static_cast<float>(*seconds);
                context.mLuaManager->addAction(
                    [object = Object(self), side, release] {
                        if (auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object)))
                            anim->setHandTarget(side, std::nullopt, release);
                    },
                    "releaseHandAction");
                return;
            }
            MWRender::HandTarget target = parseHandTarget(*options);
            const std::string bone = Misc::StringUtils::lowerCase(options->get_or<std::string>("bone", ""));
            const sol::optional<Object> frame = options->get<sol::optional<Object>>("object");
            const bool other = frame && frame->id() != self.id();
            using Frame = MWRender::HandTarget::Frame;
            if (other)
                target.mFrame = bone.empty() ? Frame::Object : Frame::ObjectBone;
            else if (!bone.empty())
                target.mFrame = Frame::ActorBone;
            else if (frame)
                target.mFrame = Frame::Actor;
            target.mBone = other ? std::string() : bone;
            context.mLuaManager->addAction(
                [object = Object(self), side, target = std::move(target), other = other ? *frame : Object(), bone] {
                    auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object));
                    if (!anim)
                        return;
                    MWRender::HandTarget found = target;
                    if (found.mFrame == Frame::Object)
                    {
                        const MWWorld::Ptr& ptr = other.ptrOrEmpty();
                        found.mNode = ptr.isEmpty() ? nullptr : ptr.getRefData().getBaseNode();
                    }
                    else if (found.mFrame == Frame::ObjectBone)
                    {
                        const MWRender::Animation* holder = getShownAnimation(other);
                        found.mNode = holder ? holder->getNode(bone) : nullptr;
                    }
                    anim->setHandTarget(side, std::move(found), std::nullopt);
                },
                "setHandTargetAction");
        };
        // What a hand with a target is doing: { weight = 0 to 1, reaches = is the target within reach, touches = the hand
        // is on it, stretch = its distance from the shoulder over the arm's length, transform = the hand bone's place and
        // turn in the world as last drawn }; nil without one
        api["getHandTarget"] = [](const SelfObject& self, std::string_view sideName,
                                   sol::this_state state) -> sol::object {
            const auto* anim = dynamic_cast<const MWRender::ActorAnimation*>(getConstAnimationOrThrow(self));
            const MWRender::HandIkState::Hand* hand = anim ? anim->getHandTarget(parseSide(sideName)) : nullptr;
            if (!hand)
                return sol::nil;
            sol::table result(state, sol::create);
            result["weight"] = hand->mWeight;
            result["reaches"] = !hand->mLetGo;
            result["touches"] = hand->mTouches;
            result["stretch"] = hand->mStretch;
            result["transform"] = LuaUtil::asTransform(Misc::Convert::toGlm(osg::Matrixf(hand->mToWorld)));
            result["place"] = Misc::Convert::toGlm(hand->mPlace);
            return result;
        };
        // local: weight for any bone, a push on the body and a shift of it over planted feet (Stranger in a Strange
        // Land: Body Weight); files/lua_api/openmw/animation.lua describes the options
        api["setBoneSpring"] = [context](const SelfObject& object, std::string_view bone,
                                   const sol::optional<sol::table>& options) {
            std::optional<MWRender::BoneSpring> spring;
            if (options)
                spring = readBoneSpring(*options);
            context.mLuaManager->addAction(
                [object = Object(object), bone = std::string(bone), spring = std::move(spring)] {
                    if (auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object)))
                        anim->setBoneSpring(bone, spring);
                },
                "setBoneSpringAction");
        };
        api["pushBody"] = [context](const SelfObject& object, const sol::optional<glm::vec3>& velocityIn,
                              const sol::table& options) {
            const auto bone = options.get<sol::optional<std::string>>("bone");
            const auto at = options.get<sol::optional<glm::vec3>>("at");
            const auto turn = options.get<sol::optional<glm::vec3>>("turn");
            if (!bone && !at)
                throw std::runtime_error("pushBody: expected a `bone` or a place, `at`");
            context.mLuaManager->addAction(
                [object = Object(object), velocity = Misc::Convert::toOsg(velocityIn.value_or(glm::vec3())),
                    bone = std::string(bone.value_or("")), at = Misc::Convert::toOsg(at.value_or(glm::vec3())),
                    turn = Misc::Convert::toOsg(turn.value_or(glm::vec3()))] {
                    auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object));
                    if (anim == nullptr)
                        return;
                    if (bone.empty())
                        return anim->pushBody(velocity, at);
                    if (velocity != osg::Vec3f())
                        anim->pushBone(bone, velocity);
                    if (turn != osg::Vec3f())
                        anim->turnBone(bone, turn);
                },
                "pushBodyAction");
        };
        api["setBodyShift"] = [context](const SelfObject& object, const sol::optional<glm::vec3>& units,
                                  const sol::optional<Misc::FiniteFloat>& seconds) {
            context.mLuaManager->addAction(
                [object = Object(object), units = Misc::Convert::toOsg(units.value_or(glm::vec3())),
                    seconds = seconds ? static_cast<float>(*seconds) : 0.4f] {
                    if (auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object)))
                        anim->setBodyShift(units, seconds);
                },
                "setBodyShiftAction");
        };
        api["dropBody"] = [context](const SelfObject& object, const sol::optional<sol::table>& options) {
            context.mLuaManager->addAction(
                [object = Object(object), drop = options ? readBodyDrop(*options) : MWRender::BodyDrop()] {
                    if (auto* anim = dynamic_cast<MWRender::ActorAnimation*>(getShownAnimation(object)))
                        anim->dropBody(drop);
                },
                "dropBodyAction");
        };
        api["getRestingPose"] = [](sol::this_state lua, const LObject& object) -> sol::optional<sol::table> {
            const auto* anim = dynamic_cast<const MWRender::ActorAnimation*>(getShownAnimation(object));
            const MWRender::BodyPose pose = anim ? anim->getRestingPose() : MWRender::BodyPose();
            if (pose.empty())
                return sol::nullopt;
            sol::table result(lua, sol::create);
            for (const auto& [bone, matrix] : pose)
                result[bone] = LuaUtil::asTransform(Misc::Convert::toGlm(osg::Matrixf(matrix)));
            return result;
        };
        // local: an expression over an NPC's own talk and blink: `weight` (0-1) added to the head's morph targets of
        // `role`, the head's text-key range they move most in ("blink": the eyelids, "talk": the mouth; a head may
        // have more), eased in over about `seconds` (default 0.3; 0: at once); weight 0 eases it back out. The head
        // still blinks and moves its lips (each sum is clamped to 1) (Stranger in a Strange Land: Face Expressions)
        api["setFaceMorph"] = [context](const SelfObject& object, std::string_view role, Misc::FiniteFloat weight,
                                  sol::optional<Misc::FiniteFloat> seconds) {
            context.mLuaManager->addAction(
                [object = Object(object), role = std::string(role), weight = static_cast<float>(weight),
                    seconds = seconds ? static_cast<float>(*seconds) : 0.3f] {
                    if (auto* anim = dynamic_cast<MWRender::NpcAnimation*>(getShownAnimation(object)))
                        anim->setFaceMorph(role, weight, seconds);
                },
                "setFaceMorphAction");
        };
        // local: how a creature moves sideways: "auto" (turns to the way it moves only without side-step clips),
        // "turn" (always: an orbit, its head on its target) or "step" (side-steps facing its target, given the clips)
        api["setSideStepStyle"] = [context](const SelfObject& object, std::string_view style) {
            MWRender::Animation::SideStepStyle value;
            if (style == "auto")
                value = MWRender::Animation::SideStepStyle::Auto;
            else if (style == "turn")
                value = MWRender::Animation::SideStepStyle::Turn;
            else if (style == "step")
                value = MWRender::Animation::SideStepStyle::Step;
            else
                throw std::runtime_error("setSideStepStyle: expected \"auto\", \"turn\" or \"step\"");
            context.mLuaManager->addAction(
                [object = Object(object), value] {
                    if (MWRender::Animation* anim = getShownAnimation(object))
                        anim->setSideStepStyle(value);
                },
                "setSideStepStyleAction");
        };
        // local: the ground underfoot (openmw-footsteps, each step): {dirt = per-step rate (nil: unknown), mud = 0-1,
        // texture = its texture (the dirt takes its colour)}
        api["setGround"] = [context](const SelfObject& object, const sol::table& options) {
            const sol::optional<float> dirt = options.get<sol::optional<float>>("dirt");
            const float mud = options.get_or("mud", 0.f);
            const std::string texture = options.get_or<std::string>("texture", "");
            context.mLuaManager->addAction(
                [object = Object(object), dirt = std::optional<float>(dirt ? std::optional<float>(*dirt) : std::nullopt),
                    mud, texture] {
                    if (MWRender::Animation* anim = getShownAnimation(object))
                        anim->setGround(dirt, mud, texture);
                },
                "setGroundAction");
        };
        api["addGlow"] = [context](const SelfObject& object, const sol::table& options) {
            auto color = options.get<Misc::Color>("color");
            auto duration = options.get<Misc::FiniteFloat>("duration");
            context.mLuaManager->addAction(
                [object = Object(object), color = color.toVec(), duration = duration] {
                    MWRender::Animation* anim = getMutableAnimationOrThrow(object);
                    anim->addSpellCastGlow(color, duration);
                },
                "addGlowAction");
        };
        api["addVfx"] = [context](const SelfObject& object, std::string_view model, sol::optional<sol::table> options) {
            if (options)
            {
                sol::object transformObject = options->get<sol::object>("transform");
                std::optional<osg::Matrix> transform;
                if (transformObject.is<LuaUtil::TransformM>())
                    transform = Misc::Convert::toOsg(LuaUtil::cast<LuaUtil::TransformM>(transformObject).mM);
                else if (transformObject.is<LuaUtil::TransformQ>())
                    transform
                        = Misc::Convert::toOsg(glm::mat4_cast(LuaUtil::cast<LuaUtil::TransformQ>(transformObject).mQ));
                if (transform.has_value() && !transform->valid())
                    throw std::runtime_error("Transform provided for 'addVfx' is invalid");

                context.mLuaManager->addAction(
                    [object = Object(object), model = std::string(model),
                        effectId = options->get_or<std::string>("vfxId", ""), loop = options->get_or("loop", false),
                        boneName = options->get_or<std::string>("boneName", ""),
                        particleTexture = options->get_or<std::string>("particleTextureOverride", ""),
                        useAmbientLight = options->get_or("useAmbientLight", true),
                        autoTransform = options->get_or("autoTransform", true), transform,
                        renderTarget = options->get_or<std::string>("renderTarget", ""),
                        renderTargetNode = options->get_or<std::string>("renderTargetNode", "")] {
                        MWRender::Animation* anim = getMutableAnimationOrThrow(object);

                        anim->addEffect(model, effectId, loop, boneName, particleTexture, useAmbientLight,
                            autoTransform, transform, renderTarget, renderTargetNode);
                    },
                    "addVfxAction");
            }
            else
            {
                context.mLuaManager->addAction(
                    [object = Object(object), model = std::string(model)] {
                        MWRender::Animation* anim = getMutableAnimationOrThrow(object);
                        anim->addEffect(model, "");
                    },
                    "addVfxAction");
            }
        };

        api["removeVfx"] = [context](const SelfObject& object, std::string_view effectId) {
            context.mLuaManager->addAction(
                [object = Object(object), effectId = std::string(effectId)] {
                    MWRender::Animation* anim = getMutableAnimationOrThrow(object);
                    anim->removeEffect(effectId);
                },
                "removeVfxAction");
        };

        api["removeAllVfx"] = [context](const SelfObject& object) {
            context.mLuaManager->addAction(
                [object = Object(object)] {
                    MWRender::Animation* anim = getMutableAnimationOrThrow(object);
                    anim->removeEffects();
                },
                "removeVfxAction");
        };

        return LuaUtil::makeReadOnly(api);
    }

    sol::table initWorldVfxBindings(const Context& context)
    {
        sol::table api(context.mLua->unsafeState(), sol::create);

        api["remove"] = [context](std::string vfxId) {
            context.mLuaManager->addAction(
                [vfxId = std::move(vfxId)] { MWBase::Environment::get().getWorld()->removeEffect(vfxId); },
                "openmw.vfx.remove");
        };

        api["spawn"]
            = [context](std::string_view model, const glm::vec3& worldPosIn, sol::optional<sol::table> options) {
                  const osg::Vec3f worldPos = Misc::Convert::toOsg(worldPosIn);
                  if (options)
                  {
                      bool magicVfx = options->get_or("mwMagicVfx", true);
                      std::string texture = options->get_or<std::string>("particleTextureOverride", "");
                      float scale = options->get_or("scale", 1.f);
                      std::string vfxId = options->get_or<std::string>("vfxId", "");
                      bool loop = options->get_or("loop", false);
                      bool useAmbientLight = options->get_or("useAmbientLight", true);
                      context.mLuaManager->addAction(
                          [model = VFS::Path::Normalized(model), texture = std::move(texture), worldPos, scale,
                              magicVfx, useAmbientLight, vfxId = std::move(vfxId), loop]() {
                              MWBase::Environment::get().getWorld()->spawnEffect(
                                  model, texture, worldPos, scale, magicVfx, useAmbientLight, vfxId, loop);
                          },
                          "openmw.vfx.spawn");
                  }
                  else
                  {
                      context.mLuaManager->addAction(
                          [model = VFS::Path::Normalized(model), worldPos]() {
                              MWBase::Environment::get().getWorld()->spawnEffect(model, "", worldPos, 1.f);
                          },
                          "openmw.vfx.spawn");
                  }
              };

        return api;
    }
}
