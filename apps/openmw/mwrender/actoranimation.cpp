#include "actoranimation.hpp"
#include <algorithm>
#include <array>
#include <cstdlib>
#include <limits>
#include <utility>

#include <osg/Group>
#include <osg/Node>
#include <osg/Vec4f>

#include <components/debug/debuglog.hpp>
#include <components/esm3/loadbody.hpp>
#include <components/esm3/loadcell.hpp>
#include <components/esm3/loadcrea.hpp>
#include <components/esm3/loadligh.hpp>
#include <components/esm3/loadnpc.hpp>
#include <components/esm3/loadstat.hpp>

#include <components/resource/resourcesystem.hpp>
#include <components/resource/scenemanager.hpp>

#include <components/sceneutil/attach.hpp>
#include <components/sceneutil/keyframe.hpp>
#include <components/sceneutil/lightcommon.hpp>
#include <components/sceneutil/lightmanager.hpp>
#include <components/sceneutil/lightutil.hpp>
#include <components/sceneutil/visitor.hpp>

#include <components/misc/mathutil.hpp>
#include <components/misc/resourcehelpers.hpp>
#include <components/misc/strings/lower.hpp>

#include <components/settings/values.hpp>

#include <components/vfs/manager.hpp>

#include "../mwbase/environment.hpp"
#include "../mwbase/world.hpp"
#include "../mwmechanics/actorutil.hpp"
#include "../mwmechanics/creaturestats.hpp"
#include "../mwmechanics/drawstate.hpp"
#include "../mwmechanics/weapontype.hpp"
#include "../mwphysics/collisiontype.hpp"
#include "../mwphysics/raycasting.hpp"
#include "../mwworld/cellstore.hpp"
#include "../mwworld/class.hpp"
#include "../mwworld/esmstore.hpp"
#include "../mwworld/inventorystore.hpp"
#include "../mwworld/ptr.hpp"

#include "actorutil.hpp"
#include "animblendcontroller.hpp"
#include "vismask.hpp"

namespace MWRender
{

    ActorAnimation::ActorAnimation(
        const MWWorld::Ptr& ptr, osg::ref_ptr<osg::Group> parentNode, Resource::ResourceSystem* resourceSystem)
        : Animation(ptr, std::move(parentNode), resourceSystem)
    {
        MWWorld::ContainerStore& store = mPtr.getClass().getContainerStore(mPtr);

        for (MWWorld::ConstContainerStoreIterator iter = store.cbegin(MWWorld::ContainerStore::Type_Light);
             iter != store.cend(); ++iter)
        {
            const ESM::Light* light = iter->get<ESM::Light>()->mBase;
            if (!(light->mData.mFlags & ESM::Light::Carry))
            {
                addHiddenItemLight(*iter, light);
            }
        }

        // Make sure we cleaned object from effects, just in cast if we re-use node
        removeEffects();

        enableShadowFloor();

        // The player is never posed: first person, the inventory preview and the camera rely on
        // an upright model.
        if (Settings::game().mCreatureSlopeAlignment && mPtr != MWMechanics::getPlayer())
        {
            if (mPtr.getType() == ESM::Creature::sRecordId)
            {
                const int flags = mPtr.get<ESM::Creature>()->mBase->mFlags;
                mSlopeAliveEligible = SceneUtil::CreatureSlope::eligible(
                    flags & ESM::Creature::Walks, flags & ESM::Creature::Bipedal, flags & ESM::Creature::Flies);
            }
            mSlopeParent = mInsert;
            mSlopeTransform = new osg::MatrixTransform;
            mSlopeTransform->setDataVariance(osg::Object::DYNAMIC);
            mSlopeParent->addChild(mSlopeTransform);
            mInsert = mSlopeTransform;
            mPreviousSlopePosition = mPtr.getRefData().getPosition().asVec3();
            mSlopeDebug = Settings::game().mCreatureSlopeDebug;
        }

        // Foot IK lowers the body on its own transform. The player too, in third person (the camera follows the
        // player's position, not the body) and in first person (lowered at the hips), and the inventory doll turns it off.
        bool footIk = false;
        if (Settings::game().mFootIk)
        {
            if (mPtr.getType() == ESM::NPC::sRecordId)
            {
                footIk = true;
                mFootIkKind = FootIkKind::Upright;
            }
            else if (mPtr.getType() == ESM::Creature::sRecordId && Settings::game().mFootIkCreatures)
            {
                const int flags = mPtr.get<ESM::Creature>()->mBase->mFlags;
                footIk = (flags & ESM::Creature::Walks) && !(flags & ESM::Creature::Flies);
                mFootIkKind = (flags & ESM::Creature::Bipedal) ? FootIkKind::Upright : FootIkKind::Unknown;
            }
        }
        if (footIk)
        {
            mFootIkParent = mInsert;
            mFootIkTransform = new osg::MatrixTransform;
            mFootIkTransform->setDataVariance(osg::Object::DYNAMIC);
            mFootIkParent->addChild(mFootIkTransform);
            mInsert = mFootIkTransform;
            mFootIkPosition = mPtr.getRefData().getPosition().asVec3();
        }
    }

    ActorAnimation::~ActorAnimation()
    {
        removeFromSceneImpl();
    }

    PartHolderPtr ActorAnimation::attachMesh(
        VFS::Path::NormalizedView model, std::string_view bonename, const osg::Vec4f* glowColor)
    {
        osg::Group* parent = getBoneByName(bonename);
        if (!parent)
            return nullptr;

        osg::ref_ptr<osg::Node> instance = mResourceSystem->getSceneManager()->getInstance(model, parent);

        const NodeMap& nodeMap = getNodeMap();
        NodeMap::const_iterator found = nodeMap.find(bonename);
        if (found == nodeMap.end())
            return {};

        if (glowColor != nullptr)
            mGlowUpdater = SceneUtil::addEnchantedGlow(instance, mResourceSystem, *glowColor);

        return std::make_unique<PartHolder>(instance, model);
    }

    osg::ref_ptr<osg::Node> ActorAnimation::attach(
        VFS::Path::NormalizedView model, std::string_view bonename, std::string_view bonefilter, bool isLight)
    {
        osg::ref_ptr<const osg::Node> templateNode = mResourceSystem->getSceneManager()->getTemplate(model);

        const NodeMap& nodeMap = getNodeMap();
        auto found = nodeMap.find(bonename);
        if (found == nodeMap.end())
            throw std::runtime_error("Can't find attachment node " + std::string{ bonename });
        if (isLight)
        {
            osg::Quat rotation(osg::DegreesToRadians(-90.f), osg::Vec3f(1, 0, 0));
            return SceneUtil::attach(
                templateNode, mObjectRoot, bonefilter, found->second, mResourceSystem->getSceneManager(), &rotation);
        }
        return SceneUtil::attach(
            std::move(templateNode), mObjectRoot, bonefilter, found->second, mResourceSystem->getSceneManager());
    }

    VFS::Path::Normalized ActorAnimation::getShieldMesh(const MWWorld::ConstPtr& shield, bool female) const
    {
        const ESM::Armor* armor = shield.get<ESM::Armor>()->mBase;
        const std::vector<ESM::PartReference>& bodyparts = armor->mParts.mParts;
        // Try to recover the body part model, use ground model as a fallback otherwise.
        if (!bodyparts.empty())
        {
            const MWWorld::ESMStore& store = *MWBase::Environment::get().getESMStore();
            const MWWorld::Store<ESM::BodyPart>& partStore = store.get<ESM::BodyPart>();
            for (const auto& part : bodyparts)
            {
                if (part.mPart != ESM::PRT_Shield)
                    continue;

                const ESM::RefId* bodypartName = nullptr;
                if (female && !part.mFemale.empty())
                    bodypartName = &part.mFemale;
                else if (!part.mMale.empty())
                    bodypartName = &part.mMale;

                if (bodypartName && !bodypartName->empty())
                {
                    const ESM::BodyPart* bodypart = partStore.search(*bodypartName);
                    if (bodypart == nullptr || bodypart->mData.mType != ESM::BodyPart::MT_Armor)
                        return VFS::Path::Normalized();
                    if (!bodypart->mModel.getNormalized().empty())
                        return Misc::ResourceHelpers::correctMeshPath(bodypart->mModel.getNormalized());
                }
            }
        }
        return shield.getClass().getCorrectedModel(shield);
    }

    std::string ActorAnimation::getSheathedShieldMesh(const MWWorld::ConstPtr& shield) const
    {
        std::string mesh = getShieldMesh(shield, false);

        if (mesh.empty())
            return mesh;

        const VFS::Path::Normalized holsteredName(addSuffixBeforeExtension(mesh, "_sh"));
        if (mResourceSystem->getVFS()->exists(holsteredName))
        {
            osg::ref_ptr<osg::Node> shieldTemplate = mResourceSystem->getSceneManager()->getInstance(holsteredName);
            SceneUtil::FindByNameVisitor findVisitor("Bip01 Sheath");
            shieldTemplate->accept(findVisitor);
            osg::ref_ptr<osg::Node> sheathNode = findVisitor.mFoundNode;
            if (!sheathNode)
                return std::string();
        }

        return mesh;
    }

    bool ActorAnimation::updateCarriedLeftVisible(ESM::RefId weaptype) const
    {
        if (Settings::game().mShieldSheathing && mObjectRoot)
        {
            const MWWorld::Class& cls = mPtr.getClass();
            MWMechanics::CreatureStats& stats = cls.getCreatureStats(mPtr);
            if (cls.hasInventoryStore(mPtr) && stats.getDrawState() == MWMechanics::DrawState::Nothing)
            {
                SceneUtil::FindByNameVisitor findVisitor("Bip01 AttachShield");
                mObjectRoot->accept(findVisitor);
                if (findVisitor.mFoundNode)
                {
                    const MWWorld::InventoryStore& inv = cls.getInventoryStore(mPtr);
                    const MWWorld::ConstContainerStoreIterator shield
                        = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
                    if (shield != inv.end() && shield->getType() == ESM::Armor::sRecordId
                        && !getSheathedShieldMesh(*shield).empty())
                        return false;
                }
            }
        }

        return !(MWMechanics::getWeaponType(weaptype)->mFlags & ESM::WeaponType::TwoHanded);
    }

    void ActorAnimation::updateHolsteredShield(bool showCarriedLeft)
    {
        if (!Settings::game().mShieldSheathing)
            return;

        if (!mPtr.getClass().hasInventoryStore(mPtr))
            return;

        mHolsteredShield.reset();

        if (showCarriedLeft)
            return;

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator shield = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (shield == inv.end() || shield->getType() != ESM::Armor::sRecordId)
            return;

        // Can not show holdstered shields with two-handed weapons at all
        const MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end())
            return;

        auto type = weapon->getType();
        if (type == ESM::Weapon::sRecordId)
        {
            const MWWorld::LiveCellRef<ESM::Weapon>* ref = weapon->get<ESM::Weapon>();
            const ESM::RefId weaponType = ref->mBase->mData.mType;
            if (MWMechanics::getWeaponType(weaponType)->mFlags & ESM::WeaponType::TwoHanded)
                return;
        }

        const VFS::Path::Normalized mesh = getSheathedShieldMesh(*shield);
        if (mesh.empty())
            return;

        constexpr std::string_view boneName = "Bip01 AttachShield";
        const bool isEnchanted = !shield->getClass().getEnchantment(*shield).empty();
        const osg::Vec4f glowColor = isEnchanted ? shield->getClass().getEnchantmentColor(*shield) : osg::Vec4f();
        const VFS::Path::Normalized holsteredName = addSuffixBeforeExtension(mesh, "_sh");

        // If we have no dedicated sheath model, use basic shield model as fallback.
        if (!mResourceSystem->getVFS()->exists(holsteredName))
            mHolsteredShield = attachMesh(mesh, boneName, isEnchanted ? &glowColor : nullptr);
        else
            mHolsteredShield = attachMesh(holsteredName, boneName, isEnchanted ? &glowColor : nullptr);

        if (!mHolsteredShield)
            return;

        SceneUtil::FindByNameVisitor findVisitor("Bip01 Sheath");
        mHolsteredShield->getNode()->accept(findVisitor);
        osg::Group* shieldNode = findVisitor.mFoundNode;

        // If mesh author declared an empty sheath node, use transformation from this node, but use the common shield
        // mesh. This approach allows to tweak shield position without need to store the whole shield mesh in the _sh
        // file.
        if (shieldNode && !shieldNode->getNumChildren())
        {
            osg::ref_ptr<osg::Node> fallbackNode = mResourceSystem->getSceneManager()->getInstance(mesh, shieldNode);
            if (isEnchanted)
                SceneUtil::addEnchantedGlow(shieldNode, mResourceSystem, glowColor);
        }
    }

    bool ActorAnimation::useShieldAnimations() const
    {
        if (!Settings::game().mShieldSheathing)
            return false;

        const MWWorld::Class& cls = mPtr.getClass();
        if (!cls.hasInventoryStore(mPtr))
            return false;

        if (getTextKeyTime("shield: equip attach") < 0 || getTextKeyTime("shield: unequip detach") < 0)
            return false;

        const MWWorld::InventoryStore& inv = cls.getInventoryStore(mPtr);
        const MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        const MWWorld::ConstContainerStoreIterator shield = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedLeft);
        if (weapon != inv.end() && shield != inv.end() && shield->getType() == ESM::Armor::sRecordId
            && !getSheathedShieldMesh(*shield).empty())
        {
            auto type = weapon->getType();
            if (type == ESM::Weapon::sRecordId)
            {
                const MWWorld::LiveCellRef<ESM::Weapon>* ref = weapon->get<ESM::Weapon>();
                const ESM::RefId weaponType = ref->mBase->mData.mType;
                return !(MWMechanics::getWeaponType(weaponType)->mFlags & ESM::WeaponType::TwoHanded);
            }
            else if (type == ESM::Lockpick::sRecordId || type == ESM::Probe::sRecordId)
                return true;
        }

        return false;
    }

    osg::Group* ActorAnimation::getBoneByName(std::string_view boneName) const
    {
        if (!mObjectRoot)
            return nullptr;

        SceneUtil::FindByNameVisitor findVisitor(boneName);
        mObjectRoot->accept(findVisitor);

        return findVisitor.mFoundNode;
    }

    std::string_view ActorAnimation::getHolsteredWeaponBoneName(const MWWorld::ConstPtr& weapon)
    {
        if (weapon.isEmpty())
            return {};

        auto type = weapon.getClass().getType();
        if (type == ESM::Weapon::sRecordId)
        {
            const MWWorld::LiveCellRef<ESM::Weapon>* ref = weapon.get<ESM::Weapon>();
            const ESM::RefId weaponType = ref->mBase->mData.mType;
            return MWMechanics::getWeaponType(weaponType)->mSheathingBone;
        }

        return {};
    }

    void ActorAnimation::resetControllers(osg::Node* node)
    {
        if (node == nullptr)
            return;

        // This is used to avoid playing animations intended for equipped weapons on holstered weapons.
        SceneUtil::ForceControllerSourcesVisitor removeVisitor(std::make_shared<NullAnimationTime>());
        node->accept(removeVisitor);
    }

    void ActorAnimation::updateHolsteredWeapon(bool showHolsteredWeapons)
    {
        if (!Settings::game().mWeaponSheathing)
            return;

        if (!mPtr.getClass().hasInventoryStore(mPtr))
            return;

        mScabbard.reset();

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getType() != ESM::Weapon::sRecordId)
            return;

        // Since throwing weapons stack themselves, do not show such weapon itself
        const ESM::RefId type = weapon->get<ESM::Weapon>()->mBase->mData.mType;
        auto weaponClass = MWMechanics::getWeaponType(type)->mWeaponClass;
        if (weaponClass == ESM::WeaponType::Thrown)
            showHolsteredWeapons = false;

        const VFS::Path::Normalized mesh = weapon->getClass().getCorrectedModel(*weapon);
        if (mesh.empty())
            return;

        const std::string_view boneName = getHolsteredWeaponBoneName(*weapon);
        if (boneName.empty())
            return;

        // If the scabbard is not found, use the weapon mesh as fallback.
        const VFS::Path::Normalized scabbardName = addSuffixBeforeExtension(mesh, "_sh");
        const bool isEnchanted = !weapon->getClass().getEnchantment(*weapon).empty();
        if (!mResourceSystem->getVFS()->exists(scabbardName))
        {
            if (showHolsteredWeapons)
            {
                const osg::Vec4f glowColor
                    = isEnchanted ? weapon->getClass().getEnchantmentColor(*weapon) : osg::Vec4f();
                mScabbard = attachMesh(mesh, boneName, isEnchanted ? &glowColor : nullptr);
                if (mScabbard && weaponClass == ESM::WeaponType::Ranged)
                    resetControllers(mScabbard->getNode());
            }

            return;
        }

        mScabbard = attachMesh(scabbardName, boneName);

        if (!mScabbard || !mScabbard->getNode())
            return;

        if (weaponClass == ESM::WeaponType::Ranged)
            resetControllers(mScabbard->getNode());

        SceneUtil::FindByNameVisitor findVisitor("Bip01 Weapon");
        mScabbard->getNode()->accept(findVisitor);
        osg::Group* weaponNode = findVisitor.mFoundNode;

        if (!weaponNode)
            return;

        // When we draw weapon, hide the Weapon node from sheath model.
        // Otherwise add the enchanted glow to it.
        if (!showHolsteredWeapons)
        {
            weaponNode->setNodeMask(0);
        }
        else
        {
            // If mesh author declared empty weapon node, use transformation from this node, but use the common weapon
            // mesh. This approach allows to tweak weapon position without need to store the whole weapon mesh in the
            // _sh file.
            if (!weaponNode->getNumChildren())
            {
                osg::ref_ptr<osg::Node> fallbackNode
                    = mResourceSystem->getSceneManager()->getInstance(mesh, weaponNode);

                if (weaponClass == ESM::WeaponType::Ranged)
                    resetControllers(fallbackNode);
            }

            if (isEnchanted)
            {
                osg::Vec4f glowColor = weapon->getClass().getEnchantmentColor(*weapon);
                mGlowUpdater = SceneUtil::addEnchantedGlow(weaponNode, mResourceSystem, glowColor);
            }
        }
    }

    void ActorAnimation::updateQuiver()
    {
        if (!Settings::game().mWeaponSheathing)
            return;

        if (!mPtr.getClass().hasInventoryStore(mPtr))
            return;

        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getType() != ESM::Weapon::sRecordId)
            return;

        const VFS::Path::NormalizedView mesh = weapon->getClass().getModel(*weapon);
        std::string_view boneName = getHolsteredWeaponBoneName(*weapon);
        if (mesh.empty() || boneName.empty())
            return;

        osg::Group* ammoNode = getBoneByName("Bip01 Ammo");
        if (!ammoNode)
            return;

        // Special case for throwing weapons - they do not use ammo, but they stack themselves
        bool suitableAmmo = false;
        MWWorld::ConstContainerStoreIterator ammo = weapon;
        unsigned int ammoCount = 0;
        const ESM::RefId type = weapon->get<ESM::Weapon>()->mBase->mData.mType;
        const auto& weaponType = MWMechanics::getWeaponType(type);
        if (weaponType->mWeaponClass == ESM::WeaponType::Thrown)
        {
            ammoCount = ammo->getCellRef().getCount();
            osg::Group* throwingWeaponNode = getBoneByName(weaponType->mAttachBone);
            if (throwingWeaponNode && throwingWeaponNode->getNumChildren())
                ammoCount--;

            suitableAmmo = true;
        }
        else
        {
            ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);
            if (ammo == inv.end())
                return;

            ammoCount = ammo->getCellRef().getCount();
            bool arrowAttached = isArrowAttached();
            if (arrowAttached)
                ammoCount--;

            suitableAmmo = ammo->get<ESM::Weapon>()->mBase->mData.mType == weaponType->mAmmoType;
        }

        if (!suitableAmmo)
            return;

        // We should not show more ammo than equipped and more than quiver mesh has
        ammoCount = std::min(ammoCount, ammoNode->getNumChildren());

        // Remove existing ammo nodes
        for (unsigned int i = 0; i < ammoNode->getNumChildren(); ++i)
        {
            osg::ref_ptr<osg::Group> arrowNode = ammoNode->getChild(i)->asGroup();
            if (!arrowNode->getNumChildren())
                continue;

            osg::ref_ptr<osg::Node> arrowChildNode = arrowNode->getChild(0);
            arrowNode->removeChild(arrowChildNode);
        }

        // Add new ones
        osg::Vec4f glowColor = ammo->getClass().getEnchantmentColor(*ammo);
        const VFS::Path::Normalized model(ammo->getClass().getCorrectedModel(*ammo));
        for (unsigned int i = 0; i < ammoCount; ++i)
        {
            osg::ref_ptr<osg::Group> arrowNode = ammoNode->getChild(i)->asGroup();
            osg::ref_ptr<osg::Node> arrow = mResourceSystem->getSceneManager()->getInstance(model, arrowNode);
            if (!ammo->getClass().getEnchantment(*ammo).empty())
                mGlowUpdater = SceneUtil::addEnchantedGlow(std::move(arrow), mResourceSystem, glowColor);
        }
    }

    void ActorAnimation::itemAdded(const MWWorld::ConstPtr& item, int /*count*/)
    {
        if (item.getType() == ESM::Light::sRecordId)
        {
            const ESM::Light* light = item.get<ESM::Light>()->mBase;
            if (!(light->mData.mFlags & ESM::Light::Carry))
            {
                addHiddenItemLight(item, light);
            }
        }

        if (!mPtr.getClass().hasInventoryStore(mPtr))
            return;

        // If the count of equipped ammo or throwing weapon was changed, we should update quiver
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getType() != ESM::Weapon::sRecordId)
            return;

        MWWorld::ConstContainerStoreIterator ammo = inv.end();
        const ESM::RefId type = weapon->get<ESM::Weapon>()->mBase->mData.mType;
        if (MWMechanics::getWeaponType(type)->mWeaponClass == ESM::WeaponType::Thrown)
            ammo = weapon;
        else
            ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);

        if (ammo != inv.end() && item.getCellRef().getRefId() == ammo->getCellRef().getRefId())
            updateQuiver();
    }

    void ActorAnimation::itemRemoved(const MWWorld::ConstPtr& item, int /*count*/)
    {
        if (item.getType() == ESM::Light::sRecordId)
        {
            ItemLightMap::iterator iter = mItemLights.find(item);
            if (iter != mItemLights.end())
            {
                if (!item.getCellRef().getCount())
                {
                    removeHiddenItemLight(item);
                }
            }
        }

        if (!mPtr.getClass().hasInventoryStore(mPtr))
            return;

        // If the count of equipped ammo or throwing weapon was changed, we should update quiver
        const MWWorld::InventoryStore& inv = mPtr.getClass().getInventoryStore(mPtr);
        MWWorld::ConstContainerStoreIterator weapon = inv.getSlot(MWWorld::InventoryStore::Slot_CarriedRight);
        if (weapon == inv.end() || weapon->getType() != ESM::Weapon::sRecordId)
            return;

        MWWorld::ConstContainerStoreIterator ammo = inv.end();
        const ESM::RefId type = weapon->get<ESM::Weapon>()->mBase->mData.mType;
        if (MWMechanics::getWeaponType(type)->mWeaponClass == ESM::WeaponType::Thrown)
            ammo = weapon;
        else
            ammo = inv.getSlot(MWWorld::InventoryStore::Slot_Ammunition);

        if (ammo != inv.end() && item.getCellRef().getRefId() == ammo->getCellRef().getRefId())
            updateQuiver();
    }

    void ActorAnimation::addHiddenItemLight(const MWWorld::ConstPtr& item, const ESM::Light* esmLight)
    {
        if (mItemLights.find(item) != mItemLights.end())
            return;

        bool exterior = mPtr.isInCell() && mPtr.getCell()->getCell()->isExterior();

        osg::Vec4f ambient(1, 1, 1, 1);
        osg::ref_ptr<SceneUtil::LightSource> lightSource
            = SceneUtil::createLightSource(SceneUtil::LightCommon(*esmLight), Mask_Lighting, exterior, ambient);

        mInsert->addChild(lightSource);

        if (mLightListCallback && mPtr == MWMechanics::getPlayer())
            mLightListCallback->getIgnoredLightSources().insert(lightSource.get());

        mItemLights.insert(std::make_pair(item, lightSource));
    }

    void ActorAnimation::removeHiddenItemLight(const MWWorld::ConstPtr& item)
    {
        ItemLightMap::iterator iter = mItemLights.find(item);
        if (iter == mItemLights.end())
            return;

        if (mLightListCallback && mPtr == MWMechanics::getPlayer())
        {
            std::set<SceneUtil::LightSource*>::iterator ignoredIter
                = mLightListCallback->getIgnoredLightSources().find(iter->second.get());
            if (ignoredIter != mLightListCallback->getIgnoredLightSources().end())
                mLightListCallback->getIgnoredLightSources().erase(ignoredIter);
        }

        mInsert->removeChild(iter->second);
        mItemLights.erase(iter);
    }

    void ActorAnimation::removeFromScene()
    {
        removeFromSceneImpl();
        Animation::removeFromScene();
    }

    void ActorAnimation::removeHiddenItemLights()
    {
        for (const auto& [item, light] : mItemLights)
        {
            if (mLightListCallback)
                mLightListCallback->getIgnoredLightSources().erase(light.get());
            while (light->getNumParents() > 0)
                light->getParent(0)->removeChild(light);
        }
        mItemLights.clear();
    }

    void ActorAnimation::removeFromSceneImpl()
    {
        for (const auto& [k, v] : mItemLights)
            mInsert->removeChild(v);
        if (mSlopeParent && mSlopeTransform)
            mSlopeParent->removeChild(mSlopeTransform);
        if (mFootIkParent && mFootIkTransform)
            mFootIkParent->removeChild(mFootIkTransform);
    }

    namespace
    {
        SceneUtil::CreatureSlope::Shape slopeShape()
        {
            switch (Settings::game().mActorCollisionShapeType)
            {
                case DetourNavigator::CollisionShapeType::RotatingBox:
                    return SceneUtil::CreatureSlope::Shape::RotatingBox;
                case DetourNavigator::CollisionShapeType::Cylinder:
                    return SceneUtil::CreatureSlope::Shape::Cylinder;
                case DetourNavigator::CollisionShapeType::Aabb:
                    break;
            }
            return SceneUtil::CreatureSlope::Shape::Aabb;
        }
    }

    void ActorAnimation::addFootIkController()
    {
        // (kept across a rebuild that found no legs for a moment: the next takes over from the last there was)
        if (mFootIk)
            mFootIkLast = mFootIk;
        mFootIk = nullptr;
        if (!mFootIkTransform)
            return;
        // Each leg bone must be posed afresh every frame by the animation, or the turns would pile up.
        auto animatedBone = [&](const std::string& name) -> osg::MatrixTransform* {
            auto found = getNodeMap().find(name);
            if (found == getNodeMap().end())
                return nullptr;
            for (osg::Callback* cb = found->second->getUpdateCallback(); cb != nullptr; cb = cb->getNestedCallback())
                if (dynamic_cast<NifAnimBlendController*>(cb) || dynamic_cast<BoneAnimBlendController*>(cb)
                    || dynamic_cast<SceneUtil::KeyframeController*>(cb))
                    return found->second.get();
            return nullptr;
        };
        auto bone = [&](const std::string& name) -> osg::MatrixTransform* {
            auto found = getNodeMap().find(name);
            return found == getNodeMap().end() ? nullptr : found->second.get();
        };
        auto root = getNodeMap().find("bip01");
        if (root == getNodeMap().end())
            return;
        // Hind legs (an NPC's legs): thigh, calf, foot, the guar's horselink riding with the calf; front legs of
        // creatures: upper arm, forearm, hand. A chain counts only if its animation moves every bone of it (the alit
        // walks on its "arms"; its thighs never move). With both, whether the front legs are legs is decided once the
        // creature is animated (updateFootIk). Knees bend forward, elbows back.
        std::vector<FootIkController::Leg> legs;
        const bool creature = mPtr.getType() == ESM::Creature::sRecordId;
        for (const bool front : { false, true })
        {
            if (front && !creature)
                break;
            std::vector<FootIkController::Leg> pair;
            for (const char* side : { "l", "r" })
            {
                const std::string prefix = std::string("bip01 ") + side + " ";
                FootIkController::Leg leg;
                leg.mThigh = animatedBone(prefix + (front ? "upperarm" : "thigh"));
                leg.mCalf = animatedBone(prefix + (front ? "forearm" : "calf"));
                leg.mFoot = animatedBone(prefix + (front ? "hand" : "foot"));
                if (!front)
                    leg.mToe = bone(prefix + "toe0");
                leg.mFront = front;
                leg.mBendHint = osg::Vec3f(0.f, front ? -1.f : 1.f, 0.f);
                if (leg.mThigh && leg.mCalf && leg.mFoot && leg.mThigh->getNumParents() > 0)
                    pair.push_back(leg);
            }
            if (pair.size() == 2)
                legs.insert(legs.end(), pair.begin(), pair.end());
        }
        static const bool log = std::getenv("OPENMW_FOOT_IK_LOG") != nullptr;
        if (log && mFootIkKind == FootIkKind::Unknown)
        {
            Log line(Debug::Info);
            line << "FootIk setup " << mPtr.getCellRef().getRefId() << " legs " << legs.size();
            // each leg's chain: the bones from the foot up to the thigh
            for (const FootIkController::Leg& leg : legs)
            {
                line << " |";
                for (const osg::Node* n = leg.mFoot; n != nullptr && n != leg.mThigh->getParent(0);
                     n = n->getNumParents() > 0 ? n->getParent(0) : nullptr)
                    line << " " << n->getName();
            }
            if (legs.empty())
                for (const char* name : { "bip01 l thigh", "bip01 l calf", "bip01 l foot", "bip01 l upperarm",
                         "bip01 l forearm", "bip01 l hand" })
                    line << " | " << name << (bone(name) ? (animatedBone(name) ? " animated" : " still") : " missing");
        }
        if (legs.empty())
            return;
        // Controllers are rebuilt whenever the animation changes: the kind, bends and ground found so far stay.
        if (mFootIkKind == FootIkKind::Upright && legs.size() > 2)
            legs.resize(2);
        if (mFootIkHints.size() == legs.size())
            for (std::size_t i = 0; i < legs.size(); ++i)
                legs[i].mBendHint = mFootIkHints[i];
        mFootIk = new FootIkController(mObjectRoot.get(), legs);
        if (mFootIkLast)
            mFootIk->takeOver(*mFootIkLast);
        mFootIkLast = mFootIk;
        root->second->addUpdateCallback(mFootIk);
        mActiveControllers.emplace_back(root->second, mFootIk);
        if (mFootIkGround.size() != legs.size())
        {
            mFootIkGround.assign(legs.size(), 0.f);
            mFootIkNormal.assign(legs.size(), osg::Vec3f(0.f, 0.f, 1.f));
            mFootIkHit.assign(legs.size(), 0.f);
            mFootIkHitNormal.assign(legs.size(), osg::Vec3f(0.f, 0.f, 1.f));
            mFootIkProbes.assign(legs.size(), osg::Vec3f());
            mFootIkProbed = false;
        }
    }

    void ActorAnimation::addPostureController()
    {
        mPosture = nullptr;
        if (!mPostureState || mPostureState->mBones.empty())
            return;
        auto root = getNodeMap().find("bip01");
        if (root == getNodeMap().end())
            return;
        std::map<std::string, osg::ref_ptr<osg::MatrixTransform>> bones;
        for (const auto& [name, layers] : mPostureState->mBones)
        {
            auto found = getNodeMap().find(name);
            if (found != getNodeMap().end())
                bones[name] = found->second;
        }
        if (bones.empty())
            return;
        mPosture = new PostureController(mObjectRoot.get(), mPostureState, bones);
        root->second->addUpdateCallback(mPosture);
        mActiveControllers.emplace_back(root->second, mPosture);
    }

    void ActorAnimation::setBoneTurn(
        std::string_view bone, const std::optional<osg::Vec3f>& degrees, float seconds, std::string_view layer)
    {
        if (!mPostureState)
            mPostureState = std::make_shared<PostureState>();
        const bool newBone = mPostureState->setTurn(bone, degrees, seconds, layer);
        // a new bone needs the controller rebuilt to reach it
        if (newBone || !mPosture)
        {
            if (mPosture)
            {
                auto root = getNodeMap().find("bip01");
                if (root != getNodeMap().end())
                    root->second->removeUpdateCallback(mPosture);
                mActiveControllers.erase(std::remove_if(mActiveControllers.begin(), mActiveControllers.end(),
                                             [this](const auto& c) { return c.second == mPosture; }),
                    mActiveControllers.end());
            }
            addPostureController();
        }
    }

    osg::MatrixTransform* ActorAnimation::getLayerRoot()
    {
        if (auto found = getNodeMap().find("bip01"); found != getNodeMap().end())
            return found->second.get();
        // Scribs, crabs, netch, cliff racers: the highest bone the clips move.
        osg::MatrixTransform* highest = nullptr;
        std::size_t depth = std::numeric_limits<std::size_t>::max();
        for (const auto& [node, controller] : mActiveControllers)
        {
            osg::Transform* transform = node->asTransform();
            osg::MatrixTransform* bone = transform ? transform->asMatrixTransform() : nullptr;
            const osg::NodePathList paths = node->getParentalNodePaths(mObjectRoot.get());
            if (bone && !paths.empty() && paths.front().size() < depth)
            {
                highest = bone;
                depth = paths.front().size();
            }
        }
        return highest;
    }

    void ActorAnimation::addBoneSprings()
    {
        osg::MatrixTransform* root = mSprings && mSprings->isNeeded() ? getLayerRoot() : nullptr;
        if (root == nullptr)
            return;
        std::array<int, sNumBlendMasks> priorities;
        priorities.fill(-1);
        for (const auto& [name, state] : mStates)
            for (std::size_t group = 0; group < sNumBlendMasks; ++group)
                if (state.blendMaskContains(group))
                    priorities[group] = std::max(priorities[group], state.mPriority[static_cast<BoneGroup>(group)]);
        mSprings->setClipPriorities(priorities);
        root->addUpdateCallback(mSprings);
        mActiveControllers.emplace_back(root, mSprings);
    }

    void ActorAnimation::dropBody(const BodyDrop& drop)
    {
        if (mFalling || getLayerRoot() == nullptr || !mPtr.getClass().getCreatureStats(mPtr).isDead())
            return;
        const MWPhysics::RayCastingInterface* rays = MWBase::Environment::get().getWorld()->getRayCasting();
        const auto findGround = [rays](const osg::Vec3f& from, const osg::Vec3f& to) -> std::optional<LimpBody::Ground> {
            constexpr int solid
                = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap | MWPhysics::CollisionType_Door;
            const MWPhysics::RayCastingResult hit = rays->castRay(from, to, solid);
            if (!hit.mHit)
                return std::nullopt;
            return LimpBody::Ground{ hit.mHitPos, hit.mHitNormal };
        };
        mFalling = new FallingBody(
            mSlopeParent ? mSlopeParent : mInsert, mObjectRoot, findBodyJoints(getBones(), getFlesh()), findGround, drop);
        resetActiveGroups(); // puts its callback outside the others
    }

    BodyPose ActorAnimation::getRestingPose() const
    {
        return mFalling ? mFalling->getRestingPose() : BodyPose();
    }

    void ActorAnimation::addFallingBody()
    {
        if (mFalling && !mPtr.getClass().getCreatureStats(mPtr).isDead())
            mFalling = nullptr; // brought back to life
        osg::MatrixTransform* root = mFalling ? getLayerRoot() : nullptr;
        if (root == nullptr)
            return;
        root->addUpdateCallback(mFalling);
        mActiveControllers.emplace_back(root, mFalling);
    }

    void ActorAnimation::updateBoneSprings()
    {
        if (!mSprings || !mSprings->isNeeded())
            return;
        bindBoneSprings();
        const osg::Vec3f away
            = mPtr.getRefData().getPosition().asVec3() - MWMechanics::getPlayer().getRefData().getPosition().asVec3();
        mSprings->setPlace(away.length2() < 2500.f * 2500.f, MWBase::Environment::get().getWorld()->isOnGround(mPtr));
        mSprings->setWalk(Misc::rotateVec2f(mWalkVelocity, -mPtr.getRefData().getPosition().rot[2]));
    }

    void ActorAnimation::bindBoneSprings()
    {
        // (a creature walks on two legs or on four: foot IK finds out once it has seen it move)
        const std::size_t knownLegs = mFootIk ? mFootIk->getLegs().size() : 0;
        const osg::MatrixTransform* root = getLayerRoot();
        if (root == nullptr || (mSprings->isBound(mObjectRoot) && mSpringLegs == knownLegs))
            return;
        mSpringLegs = knownLegs;
        std::map<std::string, BoneSprings::Bone> bones;
        for (const std::string& name : mSprings->getBones())
            if (const auto found = getNodeMap().find(name); found != getNodeMap().end())
                bones[name] = BoneSprings::Bone{ found->second, detectBlendMask(found->second, name) };
        std::vector<FootIkController::Leg> legs;
        if (mFootIk)
            legs = mFootIk->getLegs();
        else
            for (const std::string side : { "bip01 l ", "bip01 r " })
            {
                const auto thigh = getNodeMap().find(side + "thigh");
                const auto calf = getNodeMap().find(side + "calf");
                const auto foot = getNodeMap().find(side + "foot");
                if (thigh == getNodeMap().end() || calf == getNodeMap().end() || foot == getNodeMap().end())
                    continue;
                FootIkController::Leg& leg = legs.emplace_back();
                leg.mThigh = thigh->second;
                leg.mCalf = calf->second;
                leg.mFoot = foot->second;
            }
        mSprings->bind(mObjectRoot, root, bones, legs);
    }

    BoneSprings& ActorAnimation::getSprings()
    {
        if (!mSprings)
            mSprings = new BoneSprings;
        return *mSprings;
    }

    void ActorAnimation::setBoneSpring(std::string_view bone, const std::optional<BoneSpring>& spring)
    {
        BoneSprings& springs = getSprings();
        const bool running = springs.isNeeded();
        springs.setSpring(Misc::StringUtils::lowerCase(bone), spring);
        if (springs.isNeeded() && !running)
            resetActiveGroups(); // puts its callback in its place among the others
    }

    void ActorAnimation::releaseBoneSprings()
    {
        if (mSprings)
            mSprings->release();
    }

    void ActorAnimation::setBodyShift(const osg::Vec3f& units, float seconds)
    {
        BoneSprings& springs = getSprings();
        const bool running = springs.isNeeded();
        springs.shiftBody(units, seconds);
        if (springs.isNeeded() && !running)
            resetActiveGroups();
    }

    void ActorAnimation::pushBody(const osg::Vec3f& velocity, const osg::Vec3f& at)
    {
        if (!mSprings || !mSprings->isNeeded())
            return;
        bindBoneSprings(); // a script may give the springs and the push in one frame
        mSprings->push(velocity, at);
    }

    void ActorAnimation::pushBone(std::string_view bone, const osg::Vec3f& velocity)
    {
        const std::string name = Misc::StringUtils::lowerCase(bone);
        lendBoneSpring(name);
        mSprings->pushBone(name, velocity);
    }

    void ActorAnimation::turnBone(std::string_view bone, const osg::Vec3f& degrees)
    {
        const std::string name = Misc::StringUtils::lowerCase(bone);
        lendBoneSpring(name);
        mSprings->turnBone(name, degrees * static_cast<float>(osg::PI / 180.0));
    }

    void ActorAnimation::lendBoneSpring(const std::string& bone)
    {
        BoneSprings& springs = getSprings();
        const bool running = springs.isNeeded();
        springs.lendSpring(bone);
        if (!running)
            resetActiveGroups();
        bindBoneSprings();
    }

    void ActorAnimation::clearBoneTurns()
    {
        if (!mPostureState)
            return;
        for (auto& [bone, layers] : mPostureState->mBones)
            layers.clear();
    }

    void ActorAnimation::addHandIkController()
    {
        mHandIk = nullptr;
        if (mHandBones)
            mHandBones->restore();
        if (!mHands || (!mHands->mHands[0].mTarget && !mHands->mHands[1].mTarget))
            return;
        auto root = getNodeMap().find("bip01");
        if (root == getNodeMap().end())
            return;
        const auto bone = [&](const std::string& name) -> osg::MatrixTransform* {
            const auto found = getNodeMap().find(name);
            return found == getNodeMap().end() ? nullptr : found->second.get();
        };
        const auto active = [&](BoneGroup group) -> const AnimState* {
            const auto found = mStates.find(getActiveGroup(group));
            return found == mStates.end() ? nullptr : &found->second;
        };
        std::array<HandIkController::Arm, 2> arms;
        for (std::size_t side = 0; side < arms.size(); ++side)
        {
            HandIkController::Arm& arm = arms[side];
            const std::string prefix = side == 0 ? "bip01 l " : "bip01 r ";
            arm.mUpperArm = bone(prefix + "upperarm");
            arm.mForearm = bone(prefix + "forearm");
            arm.mHand = bone(prefix + "hand");
            if (!arm.mUpperArm || !arm.mForearm || !arm.mHand || arm.mUpperArm->getNumParents() == 0)
            {
                arm = HandIkController::Arm();
                continue;
            }
            if (osg::MatrixTransform* const clavicle = bone(prefix + "clavicle");
                clavicle == arm.mUpperArm->getParent(0))
                arm.mClavicle = clavicle;
            for (int digit = 0; digit < 5; ++digit)
                for (int joint = 0; joint < 3; ++joint)
                    if (osg::MatrixTransform* finger = bone(prefix + "finger" + std::to_string(digit)
                            + (joint == 0 ? std::string() : std::to_string(joint))))
                        arm.mFingers.push_back({ finger, digit, joint });
            const BoneGroup group = side == 0 ? BoneGroup_LeftArm : BoneGroup_RightArm;
            if (const AnimState* state = active(group))
            {
                arm.mPriority = state->mPriority[group];
                arm.mGroup = state->mGroupname;
            }
            if (const AnimState* state = active(BoneGroup_Torso))
                arm.mPriority = std::max(arm.mPriority, state->mPriority[BoneGroup_Torso]);
        }
        if (!mHandBones)
            mHandBones = std::make_shared<HandIkBones>();
        // the first-person view is taken from the camera node, a child of the head
        osg::MatrixTransform* const eyes = bone("camera") ? bone("camera") : bone("bip01 head");
        mHandIk = new HandIkController(
            mObjectRoot.get(), eyes, mHands, mHandBones, std::move(arms), mPtr.getCellRef().getRefId().toString());
        root->second->addUpdateCallback(mHandIk);
        mActiveControllers.emplace_back(root->second, mHandIk);
    }

    void ActorAnimation::followHands(const ActorAnimation& other)
    {
        mHands = other.mHands;
        if (!mHandIk && mHands && (mHands->mHands[0].mTarget || mHands->mHands[1].mTarget))
            resetActiveGroups();
    }

    void ActorAnimation::setHandTarget(
        std::size_t side, std::optional<HandTarget> target, std::optional<float> release)
    {
        if (!Settings::game().mHandIk)
            return;
        if (!mHands)
        {
            if (!target)
                return;
            mHands = std::make_shared<HandIkState>();
        }
        HandIkState::Hand& hand = mHands->mHands.at(side);
        if (!target)
        {
            hand.mReleased = true;
            if (hand.mTarget && release)
                hand.mTarget->mRelease = *release;
            return;
        }
        if (!hand.mPrevious)
            hand.mPrevious = std::move(hand.mTarget);
        hand.mTarget = std::move(target);
        hand.mReleased = false;
        // the hands have to be the last to turn the bones, so all the controllers go on again in order
        if (!mHandIk)
            resetActiveGroups();
    }

    const HandIkState::Hand* ActorAnimation::getHandTarget(std::size_t side) const
    {
        return mHands && mHands->mHands.at(side).mTarget ? &mHands->mHands[side] : nullptr;
    }

    namespace
    {
        float approachLift(const MWPhysics::RayCastingInterface& rays, osg::Vec3f ankle, const osg::Vec3f& forward,
            float floor, float body, float clearance, bool planted)
        {
            // A locked foot can rest on an edge. Only a swinging foot anticipates the next one.
            constexpr int mask = MWPhysics::CollisionType_World;
            const float lead = planted ? 0.f : 48.f;
            ankle.z() = floor + 3.f;
            const auto face = rays.castRay(ankle - forward * 15.f, ankle + forward * (15.f + lead), mask);
            if (!face.mHit || face.mHitNormal * forward > -0.98f || face.mHitObject.isEmpty()
                || face.mHitObject.getType() != ESM::Static::sRecordId)
                return 0.f;
            const osg::Vec3f inside = face.mHitPos + forward * 3.f;
            const auto top = rays.castRay(inside + osg::Vec3f(0, 0, 10), inside, mask);
            if (!top.mHit || top.mHitObject != face.mHitObject || top.mHitNormal.z() < 0.999f
                || top.mHitPos.z() - floor > 10.f)
                return 0.f;
            const float distance = (face.mHitPos - ankle) * forward;
            const float t = std::clamp((15.f + lead - distance) / std::max(lead, 1.f), 0.f, 1.f);
            return (top.mHitPos.z() - body + clearance) * t * t * (3.f - 2.f * t);
        }
    }

    void ActorAnimation::applyFootIkDrop()
    {
        const float drop = mFootIkDropEased * mFootIkWeight;
        // First person lowers just the hips so the arms and weapon stay in view.
        mFootIk->setHipDrop(mFootIkFirstPerson ? drop : 0.f);
        mFootIkDrop = mFootIkFirstPerson ? 0.f : drop;
        mFootIkTransform->setMatrix(osg::Matrix::translate(0.f, 0.f, mFootIkDrop));
    }

    void ActorAnimation::rebaseFootIk(const osg::Vec3f& movement)
    {
        if (!mFootIk || !mFootIk->isActive() || mFootIkFirstPerson)
            return;
        const auto group = getActiveGroup(BoneGroup_LowerBody);
        if (group != "walkforward" && !group.starts_with("walkforward_"))
            return;

        // Physics moves the parent after the leg solve. Keep the same world support for this draw and the next solve.
        mFootIkCentre -= movement.z();
        mFootIkDropEased -= movement.z();
        for (float& ground : mFootIkGround)
            ground -= movement.z();
        mFootIkProbed = false;
        applyFootIkDrop();
    }

    void ActorAnimation::updateFootIk(float duration)
    {
        if (!mFootIkTransform)
            return;
        // Rays under each foot, for actors on the ground near the player: the body lowered to the lowest foot's
        // ground (it stands on its collision box, which rests on the highest ground under it), the other legs bent to
        // their own ground, feet turned to their slopes while planted. Ground is measured from the body's own ground
        // plane (tilted on a slope for creatures on all fours). Eased in and out over a few frames; taken at once
        // after a teleport.
        MWBase::World* world = MWBase::Environment::get().getWorld();
        const osg::Vec3f origin = mPtr.getRefData().getPosition().asVec3();
        const MWMechanics::CreatureStats& stats = mPtr.getClass().getCreatureStats(mPtr);
        const MWWorld::Ptr player = MWMechanics::getPlayer();
        const bool wanted = mFootIk && mFootIkAllowed && mFootIkKind != FootIkKind::None && mPtr.isInCell()
            && !stats.isDead()
            && !stats.getKnockedDown() && world->isOnGround(mPtr) && !world->isSwimming(mPtr)
            && !world->isFlying(mPtr)
            && (origin - player.getRefData().getPosition().asVec3()).length2() < 2000.f * 2000.f;
        const bool moved = (origin - mFootIkPosition).length2() > 256.f * 256.f;
        mFootIkPosition = origin;
        mFootIkWeight += ((wanted ? 1.f : 0.f) - mFootIkWeight) * (1.f - std::exp(-duration / 0.15f));
        if (!wanted && mFootIkWeight < 0.01f)
        {
            mFootIkWeight = 0.f;
            if (mFootIk)
                mFootIk->setActive(false);
            if (!mFootIkTransform->getMatrix().isIdentity())
                mFootIkTransform->setMatrix(osg::Matrix::identity());
            mFootIkProbed = false;
            return;
        }
        if (!mFootIk)
            return;

        std::vector<FootIkController::Leg>& legs = mFootIk->getLegs();
        const std::size_t count = legs.size();
        const osg::Node* modelRoot = mObjectRoot.get();

        // A creature's kind, from its first 1.5 s animated on the ground: on all fours when its hands are on average
        // below 30% of its hip height (its front legs then are legs and it keeps half its slope tilt), else upright
        // like an NPC.
        if (mFootIkKind == FootIkKind::Unknown)
        {
            mFootIkAge += duration;
            const float hip = FootIkController::modelMatrix(legs[0].mThigh, modelRoot).getTrans().z();
            if (mFootIkAge > 0.3f && count == 4 && hip > 1.f)
            {
                const float hand = std::min(FootIkController::modelMatrix(legs[2].mFoot, modelRoot).getTrans().z(),
                    FootIkController::modelMatrix(legs[3].mFoot, modelRoot).getTrans().z());
                mFootIkHandRatio += hand / hip;
                ++mFootIkHandSamples;
            }
            if (mFootIkAge < 1.5f)
                return;
            mFootIkScale = std::clamp(hip / 50.f, 0.4f, 4.f);
            mFootIkKind = FootIkKind::Upright;
            if (count == 4)
            {
                if (mFootIkHandSamples > 0 && mFootIkHandRatio / mFootIkHandSamples < 0.3f)
                    mFootIkKind = FootIkKind::AllFours;
                else
                    legs.resize(2);
            }
            // Bend each leg the way its animation bends it.
            for (FootIkController::Leg& leg : legs)
            {
                const osg::Vec3f a = FootIkController::modelMatrix(leg.mThigh, modelRoot).getTrans();
                const osg::Vec3f b = FootIkController::modelMatrix(leg.mCalf, modelRoot).getTrans();
                const osg::Vec3f c = FootIkController::modelMatrix(leg.mFoot, modelRoot).getTrans();
                osg::Vec3f line = c - a;
                line.normalize();
                const osg::Vec3f offset = (b - a) - line * ((b - a) * line);
                if (std::abs(offset.y()) > 0.05f * (b - a).length())
                    leg.mBendHint = osg::Vec3f(0.f, offset.y() > 0.f ? 1.f : -1.f, 0.f);
            }
            mFootIkHints.clear();
            for (const FootIkController::Leg& leg : legs)
                mFootIkHints.push_back(leg.mBendHint);
            const std::size_t size = legs.size();
            mFootIkGround.resize(size, 0.f);
            mFootIkNormal.resize(size, osg::Vec3f(0.f, 0.f, 1.f));
            mFootIkHit.resize(size, 0.f);
            mFootIkHitNormal.resize(size, osg::Vec3f(0.f, 0.f, 1.f));
            mFootIkProbes.resize(size);
            mFootIkProbed = false;
            static const bool log = std::getenv("OPENMW_FOOT_IK_LOG") != nullptr;
            if (log)
                Log(Debug::Info) << "FootIk class " << mPtr.getCellRef().getRefId() << " kind "
                                 << static_cast<int>(mFootIkKind) << " legs " << legs.size() << " hip " << hip
                                 << " hands/hip "
                                 << (mFootIkHandSamples > 0 ? mFootIkHandRatio / mFootIkHandSamples : -1.f);
            if (mFootIkKind == FootIkKind::AllFours)
                mSlopeTiltShare = 0.5f;
            else if (mPtr.getType() == ESM::Creature::sRecordId)
                mSlopeTiltShare = 0.f;
            return;
        }

        // Under the middle of each foot (between the ankle and the ball of the foot), where it was last frame. Most
        // of a town stands still: while the actor keeps its place and heading and its feet stay within two units, the
        // ground found last stays (no rays).
        const float scale = mFootIkScale;
        std::vector<osg::Vec3f> probes(count);
        for (std::size_t i = 0; i < count; ++i)
        {
            probes[i] = FootIkController::modelMatrix(legs[i].mFoot, modelRoot).getTrans();
            if (legs[i].mToe)
                probes[i] = (probes[i] + FootIkController::modelMatrix(legs[i].mToe, modelRoot).getTrans()) * 0.5f;
        }
        const float yaw = mPtr.getRefData().getPosition().rot[2];
        bool still = mFootIkProbed && (origin - mFootIkProbeOrigin).length2() < 0.25f
            && std::abs(yaw - mFootIkProbeYaw) < 0.01f && mSlopeUpright;
        for (std::size_t i = 0; still && i < count; ++i)
            still = (probes[i] - mFootIkProbes[i]).length2() < 4.f * scale * scale;
        if (!still)
        {
            const osg::NodePathList paths = mObjectRoot->getParentalNodePaths();
            if (paths.empty())
                return;
            // Model to world without this transform's own lowering: the body's ground plane is model z = 0.
            const osg::Matrix toWorld
                = osg::Matrix::translate(0.f, 0.f, -mFootIkDrop) * osg::computeLocalToWorld(paths[0]);
            mFootIkToModel = toWorld.getRotate().inverse();
            mFootIkToWorld = toWorld;
            mFootIkProbes = probes;
            mFootIkProbeOrigin = origin;
            mFootIkProbeYaw = yaw;
            mFootIkProbed = true;
            const MWPhysics::RayCastingInterface* rays = world->getRayCasting();
            constexpr int mask
                = MWPhysics::CollisionType_World | MWPhysics::CollisionType_HeightMap | MWPhysics::CollisionType_Door;
            // and under the body's middle: what it stands on
            {
                const osg::Vec3f at = osg::Vec3f() * toWorld;
                const MWPhysics::RayCastingResult hit = rays->castRay(osg::Vec3f(at.x(), at.y(), at.z() + 50.f * scale),
                    osg::Vec3f(at.x(), at.y(), at.z() - 80.f * scale), { mPtr }, {}, mask);
                mFootIkCentreHit = hit.mHit ? std::clamp(hit.mHitPos.z() - at.z(), -60.f * scale, 50.f * scale) : 0.f;
            }
            for (std::size_t i = 0; i < count; ++i)
            {
                const osg::Vec3f at = probes[i] * toWorld;
                const float plane = osg::Vec3f(probes[i].x(), probes[i].y(), 0.f) * toWorld * osg::Vec3f(0, 0, 1);
                mFootIkHit[i] = 0.f;
                mFootIkHitNormal[i] = osg::Vec3f(0.f, 0.f, 1.f);
                const MWPhysics::RayCastingResult hit
                    = rays->castRay(osg::Vec3f(at.x(), at.y(), plane + 50.f * scale),
                        osg::Vec3f(at.x(), at.y(), plane - 80.f * scale), { mPtr }, {}, mask);
                if (hit.mHit)
                {
                    mFootIkHit[i] = std::clamp(hit.mHitPos.z() - plane, -60.f * scale, 50.f * scale);
                    mFootIkHitNormal[i] = hit.mHitNormal;
                }
            }
        }
        const osg::Quat& toModel = mFootIkToModel;
        const float blend = moved ? 1.f : 1.f - std::exp(-duration / 0.06f);
        mFootIkCentre += (mFootIkCentreHit - mFootIkCentre) * blend;
        for (std::size_t i = 0; i < count; ++i)
        {
            mFootIkGround[i] += (mFootIkHit[i] - mFootIkGround[i]) * blend;
            mFootIkNormal[i] += (mFootIkHitNormal[i] - mFootIkNormal[i]) * blend;
            mFootIkNormal[i].normalize();
        }
        // Which feet are planted: the animated ankle within 7 units of the lowest the animation has put it lately
        // (learnt only from frames the bones were posed; forgotten at 8 units a second).
        std::vector<float> planted(count, 1.f);
        for (std::size_t i = 0; i < count; ++i)
        {
            FootIkController::Leg& leg = legs[i];
            if (!leg.mAnimatedValid)
                continue;
            leg.mRestHeight = std::min(leg.mRestHeight + duration * 8.f * scale, leg.mAnimatedAnkle.z());
            planted[i]
                = 1.f - std::clamp((leg.mAnimatedAnkle.z() - leg.mRestHeight - 7.f * scale) / (12.f * scale), 0.f, 1.f);
        }
        // The body goes down to the lowest foot's ground (on all fours the second lowest: one paw over an edge does
        // not pull it down; a foot in the air counts less, so a stride does not bob it), but no further than 30% of
        // the hip height below the ground under its middle (on stairs that is a lower step too; on a rock's top a foot
        // over the edge just hangs), at most 40 units for two legs (a stair's step under the lower foot) and a third
        // of the hip height on all fours (they tilt too). It eases there over about 0.15 s.
        // A foot in the air counts as if its ground were up to 30 units higher (so support passes from foot to foot
        // smoothly as they lift and land).
        std::vector<float> sorted(count);
        for (std::size_t i = 0; i < count; ++i)
            sorted[i] = mFootIkGround[i] + (1.f - planted[i]) * 30.f * scale;
        std::sort(sorted.begin(), sorted.end());
        const bool allFours = mFootIkKind == FootIkKind::AllFours;
        const float lowest = allFours && count >= 2 ? sorted[1] : sorted[0];
        const float support = std::max(lowest, std::min(mFootIkCentre, 0.f) - 15.f * scale);
        mFootIkDropTarget = std::clamp(support, allFours ? -17.f * scale : -40.f * scale, 0.f);
        if (moved)
            mFootIkDropEased = mFootIkDropTarget;
        else
        {
            const float step = (mFootIkDropTarget - mFootIkDropEased) * (1.f - std::exp(-duration / 0.15f));
            const float limit = 80.f * scale * duration;
            mFootIkDropEased += std::clamp(step, -limit, limit);
        }
        const float drop = mFootIkDropEased;
        const float liftBlend = 1.f - std::exp(-duration / 0.07f);
        bool predict = false;
        if (wanted && !moved && !mFootIkFirstPerson && mPtr == player && count == 2 && duration > 0.f)
        {
            const auto group = getActiveGroup(BoneGroup_LowerBody);
            predict = (group == "walkforward" || group == "walkforward_base15") && !mStates.find(group)->second.mPose;
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            FootIkController::Leg& leg = legs[i];
            // A foot in the air follows its ground half as much (it would chase every bump it passes over); each
            // foot's lift eases over about 0.07 s.
            leg.mLiftTarget = std::clamp(mFootIkGround[i] - drop, -12.f * scale, 40.f * scale)
                * (0.5f + 0.5f * planted[i]) * mFootIkWeight;
            float edgeLift = 0.f;
            // Foot locking (after Unreal's foot placement): a foot planted (low, and its animated ankle moving under
            // 60 units a second in the world, x size; fully lifted from 160) for 0.08 s is held where it planted, so
            // it does not slide when the walk and the animation disagree; it lets go when it lifts or would be pulled
            // more than 12 units. Let go, it keeps the speed it had and eases back on a critically damped spring
            // (about 0.2 s): an ease that starts at full speed jerked the feet four times a second in a fight, where
            // the actor's speed crosses the threshold all the time (QA trace 2026-11-26: 370 releases in 140 s, the
            // foot thrown 150 units a second in one frame).
            if (mFootIkKind == FootIkKind::Upright && leg.mAnimatedValid)
            {
                if (mFootIkLocked.size() != count)
                {
                    mFootIkLocked.assign(count, 0);
                    mFootIkLock.assign(count, osg::Vec3f());
                    mFootIkAnkleWorld.assign(count, osg::Vec3f());
                    mFootIkSlide.assign(count, osg::Vec2f());
                    mFootIkSlideSpeed.assign(count, osg::Vec2f());
                    mFootIkPlantTime.assign(count, 0.f);
                }
                const osg::Vec3f ankle = leg.mAnimatedAnkle * mFootIkToWorld;
                osg::Vec3f step = ankle - mFootIkAnkleWorld[i];
                step.z() = 0.f;
                const float speed = duration > 0.f && !moved ? step.length() / duration : 1e6f;
                mFootIkAnkleWorld[i] = ankle;
                const float rest = 1.f - std::clamp((speed - 60.f * scale) / (100.f * scale), 0.f, 1.f);
                const float plant = planted[i] * rest;
                mFootIkPlantTime[i] = plant > 0.9f ? mFootIkPlantTime[i] + duration : 0.f;
                if (moved)
                    mFootIkLocked[i] = 0;
                else if (!mFootIkLocked[i] && mFootIkPlantTime[i] >= 0.08f && mFootIkSlide[i].length() < 1.5f * scale
                    && mFootIkSlideSpeed[i].length() < 20.f * scale)
                {
                    // once the eased foot has nearly settled (a moving foot stopped dead jerks), held where it is
                    // shown (a foot still easing back would snap to the bare animation)
                    mFootIkLocked[i] = 1;
                    mFootIkLock[i] = ankle
                        + mFootIkToWorld.getRotate() * osg::Vec3f(mFootIkSlide[i].x(), mFootIkSlide[i].y(), 0.f);
                    if (predict && mFootIkWeight > 0.99f)
                    {
                        // Keep the point below the ankle in the foot's own frame so the heel can roll.
                        const auto foot = FootIkController::modelMatrix(leg.mFoot, modelRoot);
                        const auto sole = osg::Matrix::transform3x3(
                            osg::Vec3f(0.f, 0.f, -leg.mRestHeight), osg::Matrix::inverse(foot));
                        leg.mPlant = FootIkController::Plant{ mFootIkLock[i], sole };
                    }
                }
                osg::Vec3f pull;
                if (mFootIkLocked[i])
                {
                    pull = mFootIkLock[i] - ankle;
                    pull.z() = 0.f;
                    if (pull.length() > 12.f * scale || plant < 0.3f)
                    {
                        mFootIkLocked[i] = 0;
                        pull = osg::Vec3f();
                    }
                }
                const osg::Vec3f pullModel = toModel * pull;
                const osg::Vec2f target(pullModel.x(), pullModel.y());
                // held exactly while locked (its rate kept); let go, a critically damped spring from that rate
                // (the exact step: x' = (x + (v + w x) t) e^-wt, v' = (v - w (v + w x) t) e^-wt)
                const osg::Vec2f before = mFootIkSlide[i];
                if (moved)
                {
                    mFootIkSlide[i] = target;
                    mFootIkSlideSpeed[i] = osg::Vec2f();
                }
                else if (mFootIkLocked[i])
                {
                    mFootIkSlide[i] = target;
                    osg::Vec2f rate = duration > 0.f ? (target - before) / duration : osg::Vec2f();
                    const float most = 200.f * scale; // a pull that jumps (a lock taken) is not a speed
                    if (rate.length() > most)
                        rate *= most / rate.length();
                    mFootIkSlideSpeed[i] = rate;
                }
                else if (duration > 0.f)
                {
                    constexpr float w = 20.f;
                    const osg::Vec2f x = before - target;
                    const osg::Vec2f v = mFootIkSlideSpeed[i];
                    const osg::Vec2f k = v + x * w;
                    const float e = std::exp(-w * duration);
                    mFootIkSlide[i] = target + (x + k * duration) * e;
                    mFootIkSlideSpeed[i] = (v - k * (w * duration)) * e;
                }
                leg.mSlide = mFootIkSlide[i] * mFootIkWeight;
                if (predict)
                {
                    const bool fixed = mFootIkLocked[i];
                    const osg::Vec3f forward(std::sin(yaw), std::cos(yaw), 0.f);
                    // At toe-off the heel rises before the foot advances. Keep the swinging toe clear
                    // until the ankle slows for heel strike, through the same filter as the terrain lift.
                    const float advance = fixed ? 0.f : step * forward / duration;
                    const float rising = (leg.mAnimatedAnkle.z() - leg.mRestHeight - 4.f) / 7.f;
                    const float clearance = 3.5f * std::clamp(std::max(rising, (advance - 100.f) / 100.f), 0.f, 1.f);
                    leg.mLiftTarget += clearance * mFootIkWeight;
                    // The edge bypasses the lift filter. Give it the same eased clearance at heel strike.
                    leg.mClearance += (clearance - leg.mClearance) * liftBlend;
                    const float floor = origin.z() + std::min({ mFootIkCentreHit, mFootIkHit[0], mFootIkHit[1], -1.f });
                    edgeLift = approachLift(*world->getRayCasting(), fixed ? mFootIkLock[i] : ankle, forward,
                        floor, origin.z() + drop, leg.mClearance, advance < 100.f);
                }
            }
            else
                leg.mSlide = osg::Vec2f();
            if (!predict || i >= mFootIkLocked.size() || !mFootIkLocked[i])
                leg.mPlant.reset();
            if (!predict)
                leg.mClearance = 0.f;
            const float previousLift = leg.mLift;
            leg.mLift = moved ? leg.mLiftTarget : leg.mLift + (leg.mLiftTarget - leg.mLift) * liftBlend;
            if (edgeLift > 0.f)
                leg.mLift = std::max(leg.mLift, std::min(previousLift + 100.f * duration, edgeLift * mFootIkWeight));
            // A planted foot turns to the slope, at most 30 degrees.
            const osg::Vec3f normal = toModel * mFootIkNormal[i];
            const float angle = std::min(std::acos(std::clamp(normal.z(), -1.f, 1.f)), osg::DegreesToRadians(30.f));
            osg::Vec3f axis = osg::Vec3f(0.f, 0.f, 1.f) ^ normal;
            const float weight = planted[i] * mFootIkWeight;
            if (axis.normalize() > 1e-4f && angle * weight > 1e-3f)
                leg.mTilt = osg::Quat(angle * weight, axis);
            else
                leg.mTilt = osg::Quat();
        }
        applyFootIkDrop();
        mFootIk->setActive(true);

        // OPENMW_FOOT_IK_TRACE=<record id>: every frame for that actor (QA: jitter while walking)
        static const char* trace = std::getenv("OPENMW_FOOT_IK_TRACE");
        if (trace != nullptr && mPtr.getCellRef().getRefId() == ESM::RefId::stringRefId(trace))
        {
            Log log(Debug::Info);
            log << "FootIkTrace " << mFootIkAge << " z " << origin.z() << " drop " << mFootIkDrop << " w "
                << mFootIkWeight << " g " << (world->isOnGround(mPtr) ? 1 : 0) << " yaw " << yaw;
            for (std::size_t i = 0; i < count; ++i)
            {
                log << " | " << mFootIkGround[i] << " " << legs[i].mLift << " "
                    << legs[i].mAnimatedAnkle.z() - legs[i].mRestHeight << " p " << planted[i] << " s "
                    << legs[i].mSlide.length();
                // foot locking: locked, the animated ankle and where the foot is held (world x y)
                if (i < mFootIkLocked.size())
                {
                    const osg::Vec3f held = mFootIkAnkleWorld[i]
                        + mFootIkToWorld.getRotate() * osg::Vec3f(legs[i].mSlide.x(), legs[i].mSlide.y(), 0.f);
                    log << " " << static_cast<int>(mFootIkLocked[i]) << " " << mFootIkAnkleWorld[i].x() << " "
                        << mFootIkAnkleWorld[i].y() << " " << held.x() << " " << held.y();
                }
            }
        }
        mFootIkAge += duration;
        static const bool log = std::getenv("OPENMW_FOOT_IK_LOG") != nullptr;
        if (log && (mFootIkLogTimer -= duration) <= 0.f)
        {
            mFootIkLogTimer = 1.f;
            Log(Debug::Info) << "FootIk " << mPtr.getCellRef().getRefId() << " kind "
                             << static_cast<int>(mFootIkKind) << " legs " << count << " scale " << scale << " ground "
                             << mFootIkGround[0] << " " << mFootIkGround[1]
                             << (count == 4 ? " " + std::to_string(mFootIkGround[2]) + " "
                                         + std::to_string(mFootIkGround[3])
                                            : std::string())
                             << " drop " << drop << " lift " << legs[0].mLift << " " << legs[1].mLift << " ankle "
                             << legs[0].mAnimatedAnkle.z() << " " << legs[1].mAnimatedAnkle.z() << " weight "
                             << mFootIkWeight;
        }
    }

    void ActorAnimation::updateSlopePose(float duration)
    {
        if (!mSlopeTransform || mFalling) // a body that falls finds the ground by itself
            return;
        const bool dead = mPtr.getClass().getCreatureStats(mPtr).isDead();
        if (!dead && !mSlopeAliveEligible)
        {
            // Living NPCs and bipeds stay upright; only reset once (after a resurrection).
            if (!mSlopeUpright)
            {
                mSlope.reset();
                mSlopeSink = mSlopeSinkResidual = 0.f;
                mSlopeOnTerrain = false;
                mSlopeNormal.set(0.f, 0.f, 1.f);
                mSlopeTransform->setMatrix(osg::Matrix::identity());
                mSlopeUpright = true;
            }
            return;
        }
        mSlopeUpright = false;

        const auto& position = mPtr.getRefData().getPosition();
        const osg::Vec3f origin = position.asVec3();
        if ((origin - mPreviousSlopePosition).length2() > 256.f * 256.f)
        {
            mSlope.reset();
            mSlopeSinkResidual = 0.f;
        }
        mPreviousSlopePosition = origin;
        const osg::Quat yaw(position.rot[2], osg::Vec3f(0.f, 0.f, -1.f));
        MWBase::World* world = MWBase::Environment::get().getWorld();

        SceneUtil::CreatureSlope::Params params = mSlopeParams;
        if (dead)
            params.mMaxLean = params.mCorpseMaxLean;

        osg::Vec3f normal(0.f, 0.f, 1.f);
        float sink = 0.f;
        bool onTerrain = false;
        if (params.mEnabled)
        {
            const std::optional<osg::Vec3f> contact = world->getActorVisualGroundNormal(mPtr);
            const osg::Vec3f halfExtents = world->getHalfExtents(mPtr);
            const MWWorld::CellStore* cell = mPtr.getCell();
            if (contact && cell->isExterior())
            {
                // Terrain: fit the footprint and measure the real gap under the origin. Both are
                // continuous while walking, unlike the contact triangle and the hull's step height.
                const ESM::RefId worldspace = cell->getCell()->getWorldSpace();
                const float sinYaw = std::sin(position.rot[2]);
                const float cosYaw = std::cos(position.rot[2]);
                const osg::Vec3f forward(sinYaw, cosYaw, 0.f);
                const osg::Vec3f right(cosYaw, -sinYaw, 0.f);
                const float halfLength = std::max(halfExtents.y(), 8.f);
                const float halfWidth = std::max(halfExtents.x(), 8.f);
                auto height = [&](const osg::Vec3f& point) { return world->getTerrainHeightAt(point, worldspace); };
                const float gap = origin.z() - height(origin);
                const osg::Vec3f fitted = SceneUtil::CreatureSlope::footprintNormal(forward, right, halfLength,
                    halfWidth, height(origin + forward * halfLength), height(origin - forward * halfLength),
                    height(origin + right * halfWidth), height(origin - right * halfWidth));
                // Standing on terrain rather than a static above it: the origin is no higher than
                // the upright hull can rest on this plane.
                const float bound
                    = SceneUtil::CreatureSlope::restingGap(halfExtents, slopeShape(), yaw, fitted) + 16.f;
                if (gap > -8.f && gap < bound)
                {
                    onTerrain = true;
                    normal = fitted;
                    // The physics hull keeps a fixed ground offset even on flat ground.
                    sink = params.mSink * std::max(0.f, gap - 1.f);
                }
            }
            if (!onTerrain && contact)
                normal = *contact;
        }
        // Creatures on all fours with foot IK tilt half the slope (their legs take the rest); upright ones not at all.
        if (!dead && mFootIkWeight > 0.f && mSlopeTiltShare < 1.f)
        {
            const float share = 1.f - mFootIkWeight * (1.f - mSlopeTiltShare);
            normal = osg::Vec3f(0.f, 0.f, 1.f) * (1.f - share) + normal * share;
            normal.normalize();
        }
        const osg::Quat tilt = mSlope.update(normal, yaw, duration, params);
        mSlopeNormal = normal;
        if (!onTerrain && params.mSink > 0.f)
            sink = mSlope.sinkOffset(world->getHalfExtents(mPtr), slopeShape(), yaw, params);
        // Changing between the terrain and contact sources blends instead of popping.
        if (onTerrain != mSlopeOnTerrain)
            mSlopeSinkResidual = mSlopeSink - sink;
        mSlopeOnTerrain = onTerrain;
        if (std::isfinite(duration) && duration > 0.f)
            mSlopeSinkResidual *= std::exp(-15.f * std::min(duration, 0.1f));
        mSlopeSink = sink + mSlopeSinkResidual;
        mSlopeTransform->setMatrix(osg::Matrix::rotate(tilt) * osg::Matrix::translate(0.f, 0.f, -mSlopeSink));
        if (mSlopeDebug && duration > 0.f)
        {
            mSlopeLogTimer += duration;
            if (mSlopeLogTimer >= 1.f)
            {
                mSlopeLogTimer = 0.f;
                const osg::Vec3f renderedUp = yaw * (tilt * osg::Vec3f(0.f, 0.f, 1.f));
                Log(Debug::Info) << "SLOPE_POSE id=" << mPtr.getCellRef().getRefId()
                                 << " pos=" << position.pos[0] << "," << position.pos[1] << "," << position.pos[2]
                                 << " normal=" << normal.x() << "," << normal.y() << "," << normal.z()
                                 << " renderedUp=" << renderedUp.x() << "," << renderedUp.y() << ","
                                 << renderedUp.z() << " sink=" << mSlopeSink << " terrain=" << onTerrain
                                 << " dead=" << dead;
            }
        }
    }

    std::optional<Animation::GroundAlignmentState> ActorAnimation::getGroundAlignment() const
    {
        if (!mSlopeTransform)
            return std::nullopt;
        return GroundAlignmentState{ mSlopeParams, mSlopeNormal, mSlope.worldUp(), mSlopeSink, mSlopeOnTerrain };
    }

    bool ActorAnimation::setGroundAlignment(const SceneUtil::CreatureSlope::Params& params)
    {
        if (!mSlopeTransform)
            return false;
        mSlopeParams = params;
        return true;
    }
}
