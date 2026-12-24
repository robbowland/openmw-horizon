---
-- Defines functions that allow control of character animations.
-- Note that for some methods, such as @{openmw.animation#playBlended} you should use the associated methods on the 
-- [AnimationController](interface_animation.html) interface rather than invoking this API directly.
-- @context local
-- @module animation
-- @usage local anim = require('openmw.animation')

--- Possible @{#Priority} values
-- @field [parent=#animation] #Priority PRIORITY

--- `animation.PRIORITY`
-- @type Priority
-- @field #number Default "0"
-- @field #number WeaponLowerBody "1"
-- @field #number SneakIdleLowerBody "2"
-- @field #number SwimIdle "3"
-- @field #number Jump "4"
-- @field #number Movement "5"
-- @field #number Hit "6"
-- @field #number Weapon "7"
-- @field #number Block "8"
-- @field #number Knockdown "9"
-- @field #number Torch "10"
-- @field #number Storm "11"
-- @field #number Death "12" 
-- @field #number Scripted "13" Special priority used by scripted animations. When any animation with this priority is present, all animations without this priority are paused.

--- Possible @{#BlendMask} values
-- @field [parent=#animation] #BlendMask BLEND_MASK

--- `animation.BLEND_MASK`
-- @type BlendMask
-- @field #number LowerBody "1" All bones from 'Bip01 pelvis' and below
-- @field #number Torso "2" All bones from 'Bip01 Spine1' and up, excluding arms
-- @field #number LeftArm "4" All bones from 'Bip01 L Clavicle' and out
-- @field #number RightArm "8" All bones from 'Bip01 R Clavicle' and out
-- @field #number UpperBody "14" All bones from 'Bip01 Spine1' and up, including arms
-- @field #number All "15" All bones

--- Possible @{#BoneGroup} values
-- @field [parent=#animation] #BoneGroup BONE_GROUP

--- `animation.BONE_GROUP`
-- @type BoneGroup
-- @field #number LowerBody "1" All bones from 'Bip01 pelvis' and below
-- @field #number Torso "2" All bones from 'Bip01 Spine1' and up, excluding arms
-- @field #number LeftArm "3" All bones from 'Bip01 L Clavicle' and out
-- @field #number RightArm "4" All bones from 'Bip01 R Clavicle' and out


---
-- Check if the object has an animation object or not
-- @function [parent=#animation] hasAnimation
-- @param openmw.core#GameObject actor
-- @return #boolean

---
-- Skips animations for one frame, equivalent to mwscript's SkipAnim.
-- Can only be used on self.
-- @function [parent=#animation] skipAnimationThisFrame
-- @param openmw.core#GameObject actor

---
-- Get the absolute position within the animation track of the given text key
-- @function [parent=#animation] getTextKeyTime
-- @param openmw.core#GameObject actor
-- @param #string text key
-- @return #number

---
-- Check if the given animation group is currently playing
-- @function [parent=#animation] isPlaying
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #boolean

---
-- Get the current absolute time of the given animation group if it is playing, or -1 if it is not playing.
-- @function [parent=#animation] getCurrentTime
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #number

---
-- Check whether the animation is a looping animation or not. This is determined by a combination 
-- of groupName, some of which are hardcoded to be looping, and the presence of loop start/stop keys.
-- The groupNames that are hardcoded as looping are the following, as well as per-weapon-type suffixed variants of each.
-- "walkforward", "walkback", "walkleft", "walkright", "swimwalkforward", "swimwalkback", "swimwalkleft", "swimwalkright", 
-- "runforward", "runback", "runleft", "runright", "swimrunforward", "swimrunback", "swimrunleft", "swimrunright", 
-- "sneakforward", "sneakback", "sneakleft", "sneakright", "turnleft", "turnright", "swimturnleft", "swimturnright",
-- "spellturnleft", "spellturnright", "torch", "idle", "idle2", "idle3", "idle4", "idle5", "idle6", "idle7", "idle8", 
-- "idle9", "idlesneak", "idlestorm", "idleswim", "jump", "inventoryhandtohand", "inventoryweapononehand", 
-- "inventoryweapontwohand", "inventoryweapontwowide"
-- @function [parent=#animation] isLoopingAnimation
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #boolean


---
-- Cancels and removes the animation group from the list of active animations.
-- Can only be used on self.
-- @function [parent=#animation] cancel
-- @param openmw.core#GameObject actor
-- @param #string groupName

---
-- Enables or disables looping for the given animation group. Looping is enabled by default.
-- Can only be used on self.
-- @function [parent=#animation] setLoopingEnabled
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @param #boolean enabled

---
-- Returns the completion of the animation, or nil if the animation group is not active.
-- @function [parent=#animation] getCompletion
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #number, #nil

---
-- Returns the remaining number of loops, not counting the current loop, or nil if the animation group is not active.
-- @function [parent=#animation] getLoopCount
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #number, #nil

---
-- Get the current playback speed of an animation group, or nil if the animation group is not active.
-- @function [parent=#animation] getSpeed
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #number, #nil

---
-- Modifies the playback speed of an animation group.
-- Note that this is not sticky and only affects the speed until the currently playing sequence ends.
-- Can only be used on self.
-- @function [parent=#animation] setSpeed
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @param #number speed The new animation speed, where speed=1 is normal speed.

---
-- Clears all animations currently in the animation queue. This affects animations played by mwscript, @{openmw.animation#playQueued}, and ai packages, but does not affect animations played using @{openmw.animation#playBlended}.
-- Can only be used on self.
-- @function [parent=#animation] clearAnimationQueue
-- @param openmw.core#GameObject actor
-- @param #boolean clearScripted whether to keep animation with priority Scripted or not.

---
-- Acts as a slightly extended version of MWScript's LoopGroup. Plays this animation exclusively
-- until it ends, or the queue is cleared using #clearAnimationQueue. Use #clearAnimationQueue and the `startkey` option
-- to imitate the behavior of LoopGroup's play modes.
-- Can only be used on self.
-- @function [parent=#animation] playQueued
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @param #table options A table of play options.  Can contain:
--
--   * `loops` - a number >= 0, the number of times the animation should loop after the first play (default: infinite).
--   * `speed` - a floating point number >= 0, the speed at which the animation should play (default: 1);
--   * `startKey` - the animation key at which the animation should start (default: "start")
--   * `stopKey` - the animation key at which the animation should end (default: "stop")
--   * `forceLoop` - a boolean, to set if the animation should loop even if it's not a looping animation (default: false)
-- 
-- @usage -- Play death1 without waiting. Equivalent to playgroup, death1, 1
-- anim.clearAnimationQueue(self, false)
-- anim.playQueued(self, 'death1')
-- 
-- @usage -- Play an animation group with custom start/stop keys
-- anim.clearAnimationQueue(self, false)
-- anim.playQueued(self, 'spellcast', { startKey = 'self start', stopKey = 'self stop' })
--

---
-- Play an animation directly. You probably want to use the [AnimationController](interface_animation.html) interface, which will trigger relevant handlers, 
-- instead of calling this directly. Note that the still hardcoded character controller may at any time and for any reason alter
-- or cancel currently playing animations, so making your own calls to this function either directly or through the [AnimationController](interface_animation.html)
-- interface may be of limited utility. For now, use openmw.animation#playQueued to script your own animations.
-- Can only be used on self.
-- @function [parent=#animation] playBlended
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @param #table options A table of play options. Can contain:
--
--   * `loops` - a number >= 0, the number of times the animation should loop after the first play (default: 0).
--   * `priority` - Either a single #Priority value that will be assigned to all bone groups. Or a table mapping bone groups to its priority (default: PRIORITY.Default).
--   * `blendMask` - A mask of which bone groups to include in the animation (Default: BLEND_MASK.All).
--   * `autoDisable` - If true, the animation will be immediately  removed upon finishing, which means information will not be possible to query once completed. (Default: true)
--   * `speed` - a floating point number >= 0, the speed at which the animation should play (default: 1)
--   * `startKey` - the animation key at which the animation should start (default: "start")
--   * `stopKey` - the animation key at which the animation should end (default: "stop")
--   * `startPoint` - a floating point number 0 <= value <= 1, starting completion of the animation (default: 0)
--   * `forceLoop` - a boolean, to set if the animation should loop even if it's not a looping animation (default: false)

---
-- Check if the actor's animation has the given animation group or not.
-- @function [parent=#animation] hasGroup
-- @param openmw.core#GameObject actor
-- @param #string groupName
-- @return #boolean 

---
-- Check if the actor's skeleton has the given bone or not
-- @function [parent=#animation] hasBone
-- @param openmw.core#GameObject actor
-- @param #string boneName
-- @return #boolean 

---
-- Where one of the actor's bones is and how it is turned, in the world, as last drawn
-- @function [parent=#animation] getBoneTransform
-- @param openmw.core#GameObject actor
-- @param #string boneName
-- @return openmw.util#Transform nil without such a bone
-- @usage local shoulder = anim.getBoneTransform(self, 'Bip01 R UpperArm') * util.vector3(0, 0, 0)

---
-- Set visual ground (slope) alignment parameters for an actor. With `[Game] creature slope
-- alignment` enabled, every actor except the player has a slope pose: living walking, non-bipedal,
-- non-flying creatures are posed, and every actor's corpse is posed; living NPCs and bipeds stay
-- upright. Returns false when the actor has no slope pose. Omitted fields keep their current values.
-- Changes are applied on the next frame and last until the actor's animation is rebuilt, so
-- scripts should reapply them in onActive.
-- @function [parent=#animation] setGroundAlignment
-- @param openmw.core#GameObject actor
-- @param #table options A table of optional fields:
--
--   * `enabled` - a boolean; false returns the model upright (default: true)
--   * `maxLean` - a number of degrees, 0 to 45, capping the visible lean (default: 25)
--   * `maxSupport` - a number of degrees, 0 to 60; steeper support normals are ignored (default: 45)
--   * `responsiveness` - a number per second, 0.1 to 60, of the exponential pose approach (default: 10)
--   * `sink` - a number 0 to 2; the fraction of the upright collision shape's slope gap to lower
--     the model by, so it meets the slope instead of hovering (default: 0). On exterior terrain the
--     gap is measured under the origin and the lean follows a plane fitted to the footprint; on
--     statics and in interiors both come from the physics contact.
--   * `corpseMaxLean` - a number of degrees, 0 to 45, replacing `maxLean` once the actor is dead
--     (default: 35)
-- @return #boolean true if the actor has a slope pose
-- @usage animation.setGroundAlignment(self, { sink = 1, maxLean = 20 })

---
-- Get an actor's ground alignment parameters and current pose, or nil if it has no slope pose.
-- @function [parent=#animation] getGroundAlignment
-- @param openmw.core#GameObject actor
-- @return #table `enabled`, `maxLean`, `maxSupport`, `responsiveness`, `sink`, `corpseMaxLean`, plus `normal` (support
-- normal this frame), `up` (smoothed rendered up direction), `sinkOffset` (units lowered) and
-- `onTerrain` (true when the pose is fitted to terrain rather than the physics contact)

---
-- Give a bone weight: a spring that starts every frame from the pose the animation, bone turns and foot IK left. The
-- feet, and a hand that grips a two-handed weapon, go back to their places afterwards. Nothing swings in the
-- first-person view, or more than 2500 units from the player.
-- Set it once and again only to change it; setting it anew keeps the swing under way.
-- @function [parent=#animation] setBoneSpring
-- @param openmw.self#Self actor
-- @param #string bone Any bone but the skeleton's root
-- @param #table options What the spring is like; `nil` takes it away once it has settled. Can contain:
--
--   * `frequency` - a number, swings a second: low for something heavy or slack, high for something stiff (default: 2).
--   * `damping` - a number 0 to 1; 1 comes back without passing the pose, 0.3 passes it a few times (default: 0.6).
--   * `lag` - a number; how far it is left behind when what carries it speeds up, stops or turns: 0 not at all, 1 like
--     something hanging free (default: 1).
--   * `sink` - a number; the same for speeding up and stopping upwards or downwards, as in a leap or a landing (default:
--     as `lag`).
--   * `lean` - a number 0 to 1; how far it turns the way the actor speeds up, or into a turn, for as long as that lasts:
--     the share of the angle that would balance it (default: 0).
--   * `level` - a number 0 to 1; how much of the swing of the bones that carry it this bone takes back, as a head does
--     that stays level (default: 0).
--   * `limit` - a number of degrees it nears but never passes (default: 15).
--   * `shift` - a number of units the bone may also move, for the pelvis: it sinks as the body lands and leans over the
--     feet (default: 0).
--   * `give` - a number; its share when the body is pushed, next to the other bones that carry the struck place
--     (default: 1).
--   * `follows` - a string, "bone": shaken by its parent bone's movement in the world, clips included, for tails, ears
--     and scabbards; or "actor": only by the actor's own walking, stopping, turning, jumping and landing, for trunk and
--     arms (default: "bone").
--   * `below` - a @{#Priority}; the bone rests while a clip of this priority or higher plays on its part of the body.
--     Pushes still show (default: it never rests).
--   * `weightAt` - an @{openmw.util#Vector3} in the bone's own frame, where its weight sits: farther out swings slower
--     to the same jolt (default: the next bone).
--   * `hinge` - an @{openmw.util#Vector3}, for an elbow or a knee: the one axis it bends about, in the frame of the bone
--     that carries it, (0, 0, 1) on the skeletons people use. It never opens past straight (default: it turns any way).
--   * `grips` - a string, for a hand: the bone name of the hand holding the same haft. This hand keeps its place to it.
-- @usage -- a tail that whips
-- for _, bone in ipairs({ 'Bip01 Tail1', 'Bip01 Tail2', 'Bip01 Tail3' }) do
--     animation.setBoneSpring(self, bone, { frequency = 1.5, damping = 0.35, limit = 25 })
-- end

---
-- Push the body, as a blow or a shove does: the struck place starts to move with the given velocity, the bones that
-- carry it give way with it, and their springs bring them back.
-- @function [parent=#animation] pushBody
-- @param openmw.self#Self actor
-- @param openmw.util#Vector3 velocity World space, units a second. Can be nil with `turn`.
-- @param #table options Must contain `at` or `bone`:
--
--   * `at` - an @{openmw.util#Vector3}, the struck place in the world: the nearest bone with a spring takes the push.
--   * `bone` - a string, the bone struck. Without a spring of its own it gets a plain one until it has settled.
--   * `turn` - an @{openmw.util#Vector3}; with `bone`, a twitch in degrees a second about the model's x, y and z axes.
-- @usage animation.pushBody(self, attack.direction * 200, { at = attack.hitPos })

---
-- Let a dead body fall by its weight, over its death animation: it lands on slopes, stairs and rocks as they are, and a
-- blow carries it along. Its joints bend only so far from the animation's pose. It stays as it has fallen while its
-- actor is active: keep `getRestingPose` and give it back. Does nothing to the living, or twice.
-- @function [parent=#animation] dropBody
-- @param openmw.self#Self actor
-- @param #table options A table with any of:
--
--   * `seconds` - a number: how long the muscles take to give way (default: 0.5).
--   * `velocity` - an @{openmw.util#Vector3}, world space, units a second: how the body moved when it died, as at a run.
--   * `push` - an @{openmw.util#Vector3}, world space, units a second: how the struck place starts to move.
--   * `at` - an @{openmw.util#Vector3}, the struck place in the world, for `push`.
--   * `pose` - a table from `getRestingPose`: it fell before, and lies like this.

---
-- How a dropped body has come to rest. A script can save it.
-- @function [parent=#animation] getRestingPose
-- @param openmw.core#GameObject actor
-- @return #table The bones' names, each with an @{openmw.util#Transform} against the bone it hangs from; nil while the
-- body falls, and for one that `dropBody` never let go.

---
-- Move the body over feet that stay planted: weight on one leg, a crouch before a leap. The knees bend for it.
-- @function [parent=#animation] setBodyShift
-- @param openmw.self#Self actor
-- @param openmw.util#Vector3 units Model space: x to the right, y ahead, z up. `nil` brings the body back.
-- @param #number seconds About the time it takes (default: 0.4).

---
-- Mix a second KF's joint rotations into the current movement on self.
-- Both KFs use the same absolute sample time. The movement keeps its travel, events and priority.
-- Requires NIF bones and smooth animation transitions. The pose ends with the movement state.
-- @function [parent=#animation] setMovementPose
-- @param openmw.self#Self actor
-- @param #string group Lower-body movement with ordinary start and stop keys.
-- @param #string pose KF group authored for the same skeleton, timing and foot contacts.
-- @param #number weight 0 releases this pose and 1 applies its rotations fully.
-- @return #boolean Whether the state accepted the request. A different pose cannot replace an active one.

---
-- Return the current mix for this movement and pose, or zero when absent.
-- @function [parent=#animation] getMovementPoseWeight
-- @param openmw.core#GameObject actor
-- @param #string group
-- @param #string pose
-- @return #number

---
-- Get the current active animation for a bone group
-- @function [parent=#animation] getActiveGroup
-- @param openmw.core#GameObject actor
-- @param #number boneGroup Bone group enum, see @{openmw.animation#BONE_GROUP}
-- @return #string 

---
-- Adds a spell-casting glow to the actor.
-- Can only be used on self.
-- @function [parent=#animation] addGlow
-- @param openmw.core#GameObject actor
-- @param #table options A table of parameters. Must contain the following required parameters:
--
--   * `color` - the @{openmw.util#Color} of the glow.
--   * `duration` - a finite duration in seconds. A negative value makes the glow permanent.
--
-- @usage
-- local util = require('openmw.util')
-- animation.addGlow(self, { color = util.color.rgb(1, 0, 0), duration = 1.5 })

---
-- Plays a VFX on the actor.
-- Can only be used on self. Can also be evoked by sending an AddVfx event to the target actor.
-- @function [parent=#animation] addVfx
-- @param openmw.core#GameObject actor
-- @param #string model path (normally taken from a record such as @{openmw.types#StaticRecord.model} or similar)
-- @param #table options optional table of parameters. Can contain:
--
--   * `loop` - boolean, if true the effect will loop until removed (default: false).
--   * `boneName` - name of the bone to attach the vfx to. (default: "")
--   * `particleTextureOverride` - name of the particle texture to use. (default: "")
--   * `vfxId` - a string ID that can be used to remove the effect later, using #removeVfx, and to avoid duplicate effects. The default value of "" can have duplicates. To avoid interaction with the engine, use unique identifiers unrelated to magic effect IDs. The engine uses this identifier to add and remove magic effects based on what effects are active on the actor. If this is set equal to the @{openmw.core#MagicEffectId} identifier of the magic effect being added, for example core.magic.EFFECT_TYPE.FireDamage, then the engine will remove it once the fire damage effect on the actor reaches 0. (Default: "").
--   * `useAmbientLight` - boolean, vfx get a white ambient light attached in Morrowind. If false don't attach this. (default: true)
--   * `autoTransform` - boolean, if true, the engine will auto-calculate the transform. (default: true)
--   * `transform` - relative transform (openmw.util#Transform) applied to the vfx. If autoTransform is true this will be applied on top of it.
--
-- @usage local mgef = core.magic.effects.records[myEffectName]
-- anim.addVfx(self, 'VFX_Hands', {boneName = 'Bip01 L Hand', particleTextureOverride = mgef.particle, loop = mgef.continuousVfx, vfxId = mgef.id..'_myuniquenamehere'})
-- -- later:
-- anim.removeVfx(self, mgef.id..'_myuniquenamehere')
-- 
-- @usage -- Add vfx to another actor using an event
-- local mgef = core.magic.effects.records[myEffectName]
-- target:sendEvent('AddVfx', {
--   model = types.Static.record(mgef.hitStatic).model,
--   options = {
--     vfxId = mgef.id,
--     particleTextureOverride = mgef.particle,
--     loop = false,
--     transform = util.transform.move(100, 0, 0)
--   }
-- })
--


---
-- Removes a specific VFX.
-- Can only be used on self.
-- @function [parent=#animation] removeVfx
-- @param openmw.core#GameObject actor
-- @param #string vfxId a string ID that uniquely identifies the VFX to remove

---
-- Removes all vfx from the actor.
-- Can only be used on self.
-- @function [parent=#animation] removeAllVfx
-- @param openmw.core#GameObject actor


---
-- Turns a bone over whatever animation plays: a posture or a short gesture. The turn is made in the actor's own frame
-- about the bone's pivot, after the animation has posed the bone and before the feet are fitted to the ground.
-- Can only be used on self.
--
-- Scripts that turn the same bone each name a `layer`. The layers of a bone are applied one after another in the order
-- of their names, whichever script called last: the unnamed layer first, then `'aim'`, then `'breath'`. Each layer eases at its own pace.
--
-- A turn stays until its layer is set again. A call without `degrees` eases that layer out and leaves the others.
-- All layers end at once when the actor leaves the loaded cells or is disabled, and when Lua scripts are reloaded, so set
-- a lasting turn in `onActive`. A change of equipment or of the player's view keeps them. Removing a script from an
-- actor does not end its turns: ease them out first.
-- @function [parent=#animation] setBoneTurn
-- @param openmw.core#GameObject actor
-- @param #string boneName
-- @param openmw.util#Vector3 degrees (optional) about the actor's own axes: x pitch (positive leans back and lifts the chin), y roll (positive to the actor's right) and z yaw (positive turns left).
-- @param #number seconds (optional, 0.3) About the time to reach the turn; 0 takes it at once.
-- @param #string layer (optional) This script's name for its own share of the turn.
-- @usage -- Look down, whatever the race's own posture is
-- anim.setBoneTurn(self, 'Bip01 Head', util.vector3(-20, 0, 0), 0.4, 'wounded')
-- -- later:
-- anim.setBoneTurn(self, 'Bip01 Head', nil, 0.4, 'wounded')

---
-- What a hand is sent to: a table for @{#animation.setHandTarget}. Points and directions are in the axes of the world or,
-- with `object` or `bone`, of that. Seen from an object, the actor itself included, a place keeps the world's units:
-- `object.rotation:inverse() * (place - object.position)`. `follow` and `elbow` are in the actor's own axes, x to the
-- right, y ahead, z up, and `follow` in the units of a body of height 1.
-- @type HandTarget
-- @field openmw.util#Vector3 position The point touched.
-- @field openmw.util#Vector3 normal (optional) Out of the surface: the palm lies against it. Without it the animation's own wrist stays.
-- @field openmw.util#Vector3 palm (optional) Where the palm faces, when it doesn't lie flat on the surface: a wall right beside him he can only touch with the fingers, the palm ahead and down.
-- @field openmw.util#Vector3 fingers (optional) Where the fingers point; by default on from the forearm, and up a wall.
-- @field #any object (optional) What carries the target: a door, a beast, or the actor itself (its place and heading).
-- @field #string bone (optional) A bone or attachment node: of the actor, or of `object`.
-- @field #boolean pin (optional) With `object` or `bone`: the target is given in the axes of the world all the same, and is carried from where that is now.
-- @field openmw.util#Vector3 to (optional) The hand slides along the line from `position` to here, level with `follow`.
-- @field openmw.util#Vector3 follow (optional) A point measured from the shoulder, without its rise and fall at every step. Without `to`, with a normal: the hand slides over the surface with it. As far towards it as the arm gets.
-- @field #number swing (optional) With `follow`: how much that point goes ahead and back with the animation's own swing of the arm, from 0 (default) to 1, where it goes as far as the hand is ahead of the shoulder or behind it: a hand on a wall keeps time with the steps.
-- @field #number stick (optional) With `follow`: the hand stays where it came down until that point is this many units on, then steps after it.
-- @field #boolean meets (optional) With `follow` and `normal`: the surface is on its way, and the hand waits at that point until it is there.
-- @field #string touch (optional) What touches: `'palm'` (default), `'fingers'`, `'grip'` (the middle of what a closing hand holds) or `'wrist'`.
-- @field #number turn (optional) From 0, the animation's wrist, to 1 (default), the palm on the surface as far as a wrist turns.
-- @field #number curl (optional) Degrees each finger joint bends: 0 flat, about 60 a fist. Without it the animation's fingers stay.
-- @field openmw.util#Vector3 elbow (optional) Where the elbow points; by default down and a little out.
-- @field #number weight (optional) 0 to 1 (default).
-- @field #number seconds (optional, 0.3) About the time to get there, or from the last target to this one.
-- @field #number release (optional) And back to the animation; by default the same.
-- @field #number below (optional) Gives way to an animation of this priority or higher on the arm or the torso; default `PRIORITY.Hit`.
-- @field #string group (optional) Only while this animation plays on the arm.
-- @field #boolean toward (optional) Out of reach, the hand goes for the target along the line of sight instead of letting go.

---
-- Sends one of the actor's hands to something it touches, over whatever animation plays, and keeps it there every frame while
-- the actor or the thing moves. Set it once; the engine does the following. Needs the setting `[Game] hand ik`.
-- Can only be used on self.
-- @function [parent=#animation] setHandTarget
-- @param openmw.core#GameObject actor
-- @param #string side `'left'` or `'right'`
-- @param #HandTarget target (optional) Without it the hand lets go.
-- @param #number seconds (optional) When letting go: about how long it takes; by default the target's own `release`.
-- @usage -- both palms against the wall before you
-- local hit = nearby.castRay(chest, chest + ahead * 60, { ignore = self })
-- if hit.hit then
--     for side, out in pairs({ left = -1, right = 1 }) do
--         anim.setHandTarget(self, side, { position = hit.hitPos, normal = hit.hitNormal, follow = util.vector3(4 * out, 27, -6) })
--     end
-- end

---
-- What a hand with a target is doing. Can only be used on self.
-- @function [parent=#animation] getHandTarget
-- @param openmw.core#GameObject actor
-- @param #string side `'left'` or `'right'`
-- @return #table nil without a target; else `weight` (0 to 1), `reaches` (the target is within reach), `touches` (the hand is on it),
-- `stretch` (its distance from the shoulder over the arm's length), `transform` (the hand bone's place and turn in the world) and
-- `place` (where the touching part of the hand is in the world)




return nil
