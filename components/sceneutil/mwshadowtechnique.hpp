// clang-format off
/* This file is based on OpenSceneGraph's include/osgShadow/ViewDependentShadowMap.
 * Where applicable, any changes made are covered by OpenMW's GPL 3 license, not the OSGPL.
 * The original copyright notice is listed below.
 */

/* -*-c++-*- OpenSceneGraph - Copyright (C) 1998-2011 Robert Osfield
 *
 * This library is open source and may be redistributed and/or modified under
 * the terms of the OpenSceneGraph Public License (OSGPL) version 0.0 or
 * (at your option) any later version.  The full license is in LICENSE file
 * included with this distribution, and on the openscenegraph.org website.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * OpenSceneGraph Public License for more details.
*/

#ifndef COMPONENTS_SCENEUTIL_MWSHADOWTECHNIQUE_H
#define COMPONENTS_SCENEUTIL_MWSHADOWTECHNIQUE_H 1

#include <array>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include <osg/Camera>
#include <osg/MatrixTransform>
#include <osg/observer_ptr>
#include <osg/PolygonOffset>

#include <osgShadow/ShadowTechnique>

#include <components/shader/shadermanager.hpp>

#include "shadowreuse.hpp"

// NOLINTBEGIN(readability-identifier-naming)

namespace SceneUtil {

    class Light;

    /** ViewDependentShadowMap provides an base implementation of view dependent shadow mapping techniques.*/
    class MWShadowTechnique : public osgShadow::ShadowTechnique
    {
    public:
        MWShadowTechnique();

        MWShadowTechnique(const MWShadowTechnique& vdsm, const osg::CopyOp& copyop = osg::CopyOp::SHALLOW_COPY);

        META_Object(SceneUtil, MWShadowTechnique)

        /** initialize the ShadowedScene and local cached data structures.*/
        void init() override;

        /** run the update traversal of the ShadowedScene and update any loca chached data structures.*/
        void update(osg::NodeVisitor& nv) override;

        /** run the cull traversal of the ShadowedScene and set up the rendering for this ShadowTechnique.*/
        void cull(osgUtil::CullVisitor& cv) override;

        /** Resize any per context GLObject buffers to specified size. */
        void resizeGLObjectBuffers(unsigned int maxSize) override;

        /** If State is non-zero, this function releases any associated OpenGL objects for
        * the specified graphics context. Otherwise, releases OpenGL objects
        * for all graphics contexts. */
        void releaseGLObjects(osg::State* = 0) const override;

        /** Clean scene graph from any shadow technique specific nodes, state and drawables.*/
        void cleanSceneGraph() override;

        virtual void enableShadows();

        virtual void disableShadows(bool setDummyState = false);

        virtual void enableDebugHUD();

        virtual void disableDebugHUD();

        virtual void setSplitPointUniformLogarithmicRatio(double ratio);

        virtual void setSplitPointDeltaBias(double bias);

        virtual void setPolygonOffset(float factor, float units);

        virtual void setMaximumShadowMapDistance(float distance);

        virtual void setShadowFadeStart(float shadowFadeStart);

        virtual void enableFrontFaceCulling();

        virtual void disableFrontFaceCulling();

        /// Compile dedicated opaque and alpha-tested shadow-caster programs.
        virtual void setupCastingShader(Shader::ShaderManager &shaderManager);

        class ComputeLightSpaceBounds : public osg::NodeVisitor, public osg::CullStack
        {
        public:
            ComputeLightSpaceBounds();

            void apply(osg::Node& node) override final;
            void apply(osg::Group& node) override;

            void apply(osg::Drawable& drawable) override final;
            void apply(osg::Geometry& drawable) override;

            void apply(osg::Billboard&) override;

            void apply(osg::Projection&) override;

            void apply(osg::Transform& transform) override final;
            void apply(osg::MatrixTransform& transform) override;

            void apply(osg::Camera&) override;

            void updateBound(const osg::BoundingBox& bb);

            void update(const osg::Vec3& v);

            void reset() override;

            osg::BoundingBox _bb;
        };

        struct Frustum
        {
            Frustum(osgUtil::CullVisitor* cv, double minZNear, double maxZFar);
            void setCustomClipSpace(const osg::BoundingBoxd& clipCornersOverride);
            void init();

            osg::Matrixd projectionMatrix;
            osg::Matrixd modelViewMatrix;

            bool useCustomClipSpace;
            osg::BoundingBoxd customClipSpace;

            typedef std::vector<osg::Vec3d> Vertices;
            Vertices corners;

            typedef std::vector<unsigned int> Indices;
            typedef std::vector<Indices> Faces;
            Faces faces;

            typedef std::vector<Indices> Edges;
            Edges edges;

            osg::Vec3d eye;
            osg::Vec3d centerNearPlane;
            osg::Vec3d centerFarPlane;
            osg::Vec3d center;
            osg::Vec3d frustumCenterLine;
        };

        /** Custom frustum callback allowing the application to request shadow maps covering a
        * different furstum than the camera normally would cover, by customizing the corners of the clip space. */
        struct CustomFrustumCallback : osg::Referenced
        {
            /** The callback operator.
            * Output the custum frustum to the boundingBox variable.
            * If sharedFrustumHint is set to a valid cull visitor, the shadow maps of that cull visitor will be re-used instead of recomputing new shadow maps 
            * Note that the customClipSpace bounding box will be uninitialized when this operator is called. If it is not initalized, or a valid shared frustum hint set,
            * the resulting shadow map may be invalid. */
            virtual void operator()(osgUtil::CullVisitor& cv, osg::BoundingBoxd& customClipSpace, osgUtil::CullVisitor*& sharedFrustumHint) = 0;
        };
        typedef std::vector< osg::ref_ptr<osg::Uniform> > Uniforms;

        // forward declare
        class ViewDependentData;

        struct LightData : public osg::Referenced
        {
            LightData(ViewDependentData* vdd);

            virtual void setLightData(osg::RefMatrix* lm, std::shared_ptr<const Light> l, const osg::Matrixd& modelViewMatrix);

            ViewDependentData*                  _viewDependentData;

            osg::ref_ptr<osg::RefMatrix>        lightMatrix;
            std::shared_ptr<const Light>        light;

            osg::Vec4d                          lightPos;
            osg::Vec3d                          lightPos3;
            osg::Vec3d                          lightDir;
            bool                                directionalLight;

            typedef std::vector<unsigned int> ActiveTextureUnits;
            ActiveTextureUnits                   textureUnits;
        };

        typedef std::list< osg::ref_ptr<LightData> > LightDataList;

        struct ShadowData : public osg::Referenced
        {
            ShadowData(ViewDependentData* vdd);

            virtual void releaseGLObjects(osg::State* = 0) const;

            void updateTextureSize();

            ViewDependentData*                  _viewDependentData;

            unsigned int                        _textureUnit;
            unsigned int                        _sm_i;
            osg::ref_ptr<osg::Texture2D>        _texture;
            osg::ref_ptr<osg::Camera>           _camera;
            // Before perspective adjustment; needed to remap a reused cascade
            // into the current eye space (including the other uniform slot).
            osg::Matrixd                       _validRegionViewProjection;
            // Staggered updates: when this map's texture was last rendered (-1 = never).
            double                             _lastRenderTime = -1.0;
            unsigned int                       _lastRenderFrame = 0;
            // The camera's view when the map was drawn: a reused map covers only that view.
            osg::Matrixd                       _drawnView;

            // Near map cache (local; after HDRP's mixed cached shadows): the near cascade's world drawn into
            // _staticTexture at the update interval (_staticCamera); every frame _copyNode writes it into the map and
            // the people are drawn on top, with the matrices the cache was drawn with.
            void setupStaticCache();
            osg::ref_ptr<osg::Texture2D>        _staticTexture;
            osg::ref_ptr<osg::Camera>           _staticCamera;
            osg::ref_ptr<osg::Node>             _copyNode;
            bool                                _staticValid = false;
            osg::Matrixd                        _cacheView;
            osg::Matrixd                        _cacheProjection;
            osg::Polytope                       _cachePolytope;

            // Indoor shadow occlusion: the casters' floor heights (the casting pass's colour) and, from the
            // occlusion pass, per texel the depth of the first world surface behind the casters and the floor
            // height of the caster in front of it.
            void setupOcclusion();
            osg::ref_ptr<osg::Texture2D>        _floorTexture;
            osg::ref_ptr<osg::Texture2D>        _occlusionTexture;
            osg::ref_ptr<osg::Camera>           _occlusionCamera;
        };

        typedef std::list< osg::ref_ptr<ShadowData> > ShadowDataList;


        class ViewDependentData : public osg::Referenced
        {
        public:
            ViewDependentData(MWShadowTechnique* vdsm);

            const MWShadowTechnique* getViewDependentShadowMap() const { return _viewDependentShadowMap; }

            LightDataList& getLightDataList() { return _lightDataList; }

            ShadowDataList& getShadowDataList() { return _shadowDataList; }

            osg::StateSet* getStateSet(unsigned int traversalNumber) { return _stateset[traversalNumber % 2].get(); }

            virtual void releaseGLObjects(osg::State* = 0) const;

            unsigned int numValidShadows(void) const { return _numValidShadows; }

            void setNumValidShadows(unsigned int numValidShadows) { _numValidShadows = numValidShadows; }

        protected:
            friend class MWShadowTechnique;
            virtual ~ViewDependentData() {}

            MWShadowTechnique*          _viewDependentShadowMap;

            std::array<osg::ref_ptr<osg::StateSet>, 2> _stateset;

            LightDataList               _lightDataList;
            ShadowDataList              _shadowDataList;
            std::array<Uniforms, 2>     _uniforms;

            unsigned int _numValidShadows = 0;
            mutable ShadowReuse _shadowReuse;
            unsigned int _shadowRevision = 0;
            osg::Matrixd _reuseProjection;
        };

        virtual ViewDependentData* createViewDependentData(osgUtil::CullVisitor* cv);

        ViewDependentData* getViewDependentData(osgUtil::CullVisitor* cv);

        void copyShadowMap(osgUtil::CullVisitor& cv, ViewDependentData* lhs, ViewDependentData* rhs);

        void setCustomFrustumCallback(CustomFrustumCallback* cfc);

        void copyShadowStateSettings(osgUtil::CullVisitor& cv, ViewDependentData* vdd);

        virtual void createShaders();

        virtual bool selectActiveLights(osgUtil::CullVisitor* cv, ViewDependentData* vdd) const;

        virtual osg::Polytope computeLightViewFrustumPolytope(Frustum& frustum, LightData& positionedLight);

        virtual bool computeShadowCameraSettings(Frustum& frustum, LightData& positionedLight, osg::Matrixd& projectionMatrix, osg::Matrixd& viewMatrix);

        virtual bool cropShadowCameraToMainFrustum(Frustum& frustum, osg::Camera* camera, double viewNear, double viewFar, std::vector<osg::Plane>& planeList);

        virtual bool adjustPerspectiveShadowMapCameraSettings(osgUtil::RenderStage* renderStage, Frustum& frustum, LightData& positionedLight, osg::Camera* camera, double viewNear, double viewFar);
        
        virtual void assignShadowStateSettings(osgUtil::CullVisitor& cv, osg::Camera* camera, unsigned int sm_i, Uniforms& uniforms);
        
        virtual void assignValidRegionSettings(osgUtil::CullVisitor& cv, osg::Camera* camera, unsigned int sm_i, Uniforms& uniforms);

        virtual void cullShadowReceivingScene(osgUtil::CullVisitor* cv) const;

        virtual void cullShadowCastingScene(osgUtil::CullVisitor* cv, osg::Camera* camera, unsigned int mask = ~0u) const;

        void cullShadowOcclusion(osgUtil::CullVisitor& cv, ShadowData& sd);

        void cullLampTiles(osgUtil::CullVisitor& cv);
        void prepareLampReceivers(osgUtil::CullVisitor& cv, ViewDependentData& vdd);
        void assignLampUniforms(osgUtil::CullVisitor& cv, Uniforms& uniforms) const;
        int getLampAtlasUnit() const;

        virtual osg::StateSet* prepareStateSetForRenderingShadow(ViewDependentData& vdd, unsigned int traversalNumber) const;

        void setWorldMask(unsigned int worldMask) { _worldMask = worldMask; }

        void setShadowUpdateInterval(unsigned int interval) { _shadowUpdateInterval = interval; }
        void setShadowReuseMaxAge(double seconds) { _shadowReuseMaxAge = seconds; }
        void setShadowSmallFeatureCullingPixelSize(float pixels) { _shadowSmallFeatureCullingPixelSize = pixels; }
        float getShadowSmallFeatureCullingPixelSize() const { return _shadowSmallFeatureCullingPixelSize; }
        void setStaggerShadowUpdates(bool stagger) { _staggerShadowUpdates = stagger; }
        void setNearMapEveryFrame(bool everyFrame) { _nearMapEveryFrame = everyFrame; }
        void setNearMapCache(bool cache) { _nearMapCache = cache; }
        void setNearCacheMasks(unsigned int staticMask, unsigned int dynamicMask)
        {
            _nearCacheStaticMask = staticMask;
            _nearCacheDynamicMask = dynamicMask;
        }
        void setFrustumExpansion(double base, double perSkip)
        {
            _frustumExpansionBase = base;
            _frustumExpansionPerSkip = perSkip;
        }
        void invalidateShadowMaps() { ++_shadowRevision; }

        /// Indoor shadow occlusion (setting): an extra pass per shadow map draws the world objects behind the
        /// casters, and receivers drop shadows from beyond them or from far below the caster's floor. The receiving
        /// shaders need the shadowOcclusion define and the texture units after the shadow maps.
        void setOcclusionEnabled(bool enabled);
        bool isOcclusionEnabled() const { return _occlusionEnabled; }
        /// Whether the pass runs: indoors, where only actors cast.
        void setOcclusionActive(bool active) { _occlusionActive = active; }
        bool isOcclusionRunning() const { return _occlusionEnabled && _occlusionActive && _enableShadows; }
        void setOcclusionTraversalMask(unsigned int mask) { _occlusionTraversalMask = mask; }
        osg::Texture2D* getFallbackOcclusionTexture() const { return _fallbackOcclusionTexture.get(); }
        osg::ref_ptr<osg::StateSet> getOrCreateOcclusionBinStateSet();

        /// Lamp shadows: actors shadowed from their lamps (MWRender::LampShadows chooses them). Indoors in lamp mode the
        /// cascades are not drawn; each tile renders the actors from one lamp into a cell of one depth atlas, bound on
        /// the first shadow-map unit, and receivers dim only that lamp's light (lib/light/lampshadows.glsl).
        struct LampTileSpec
        {
            osg::Vec3f mEye; // the lamp
            osg::Vec3f mCenter; // the actors' bounding sphere
            float mRadius = 0.f;
            float mReach = 0.f; // how far past the actors a shadow is drawn (the lamp's radius)
            float mFloor = 0.f; // nothing below this height is shadowed by the tile
            // the actors' nodes: the tile culls these alone (no walk of the whole scene, which cost about 0.8 ms of cull
            // time outdoors for six tiles, and no other actors in its view); the whole scene when empty
            std::vector<osg::ref_ptr<osg::Node>> mCasters;
            // When set, the view the casters were fitted to (MWRender::LampShadows): towards mCenter, this half angle,
            // these planes; otherwise a view onto the bounding sphere.
            float mHalfAngle = 0.f;
            float mNear = 0.f;
            float mFar = 0.f;
        };
        static constexpr unsigned int sMaxLampTiles = 6;
        static constexpr unsigned int sLampAtlasColumns = 4;
        static constexpr unsigned int sLampTileSize = 512;
        /// Indoors the tiles replace the cascades; outdoors (torch time) they come on top of them.
        void setLampMode(bool lampMode, bool replacesCascades);
        bool isLampMode() const { return _lampMode; }
        void setLampTiles(std::vector<LampTileSpec> tiles) { _lampTileSpecs = std::move(tiles); }
        const std::vector<LampTileSpec>& getLampTiles() const { return _lampTileSpecs; }
        void setLampCasterMask(unsigned int mask) { _lampCasterMask = mask; }

        /// Static lamp shadows (lamp mode, indoors or outdoors at night): the world (walls, floors, objects, not actors)
        /// shadows the lamps near the player. Each lamp of a slot has six depth maps (a cube, one per axis direction) in
        /// one atlas, drawn when the slot gets the lamp or the lamp moves, then refreshed a face at a time; receivers
        /// compare their distance along the face's axis with them (lib/light/lampshadows.glsl), for every light of their
        /// light list with a slot.
        struct LampStaticSpec
        {
            int mLightId = -1; // -1: the slot is free
            osg::Vec3f mPosition;
            float mReach = 0.f; // the far plane (twice the light's radius, as Rafael's lighting)
            osg::observer_ptr<osg::Node> mExclude; // the lamp's own object (its housing would shadow everything)
            int mRank = 0; // the lamp's place by distance from the player: nearer lamps get their maps first
            // a light that moves (a torch someone carries): its faces are redrawn in turn where it is, each keeping the
            // origin it was drawn from (receivers project through that face's origin)
            bool mDynamic = false;
            // the player's own light: two faces a frame of its own; the lights others carry share two
            bool mPlayer = false;
            // no longer chosen: its shadows fade out, then the slot is free
            bool mLeaving = false;
        };
        static constexpr unsigned int sMaxLampDynamic = 4; // moving lights with slots: the player's and three carried
        static constexpr unsigned int sMaxLampStatics = 42; // six faces each, in a 16 x 16 atlas of faces
        static constexpr unsigned int sLampStaticColumns = 16;
        static constexpr unsigned int sLampStaticFaceSize = 256;
        // texels of each face drawn beyond its 90 degrees, so that the filter's taps at an edge stay inside its cell (the
        // softest filter reaches three texels from the point)
        static constexpr unsigned int sLampStaticBorder = 3;
        // nothing nearer the lamp casts (no depth clamp): the slab or fixture an invisible light sits in, the wall
        // behind a sconce
        static constexpr float sLampStaticNear = 16.f;
        void setLampStaticMode(bool enabled);
        bool isLampStaticMode() const { return _lampStaticMode; }
        /// One spec per slot (at most sMaxLampStatics), by slot.
        void setLampStatics(std::vector<LampStaticSpec> statics) { _lampStaticSpecs = std::move(statics); }
        void setLampStaticCasterMask(unsigned int mask) { _lampStaticCasterMask = mask; }
        int getLampStaticAtlasUnit() const;
        /// Something that casts into the static lamp maps moved, appeared or vanished (a door, an item someone dropped):
        /// the faces of the lamps that look towards where it was or is are drawn again, in turn. Any thread.
        void markLampStaticChange(const osg::BoundingSphere& bound);

        osg::ref_ptr<osg::StateSet> getOrCreateShadowsBinStateSet();
        /// The ShadowsBin prototype's name (registered on first use), for casters' bins of their own.
        const std::string& getOrCreateShadowsBinName();

    protected:
        virtual ~MWShadowTechnique();

        void assignValidRegionMatrix(osgUtil::CullVisitor& cv, const osg::Matrixd& lightViewProjection,
            unsigned int sm_i, Uniforms& uniforms);

        osg::ref_ptr<ComputeLightSpaceBounds>   _clsb;

        // By camera, or in stereo, where each eye has a cull visitor of its own, by cull visitor.
        typedef std::map< const osg::Object*, osg::ref_ptr<ViewDependentData> >  ViewDependentDataMap;
        mutable std::mutex                      _viewDependentDataMapMutex;
        ViewDependentDataMap                    _viewDependentDataMap;
        osg::ref_ptr<CustomFrustumCallback>     _customFrustumCallback;
        osg::BoundingBoxd                       _customClipSpace;

        osg::ref_ptr<osg::StateSet>             _shadowRecievingPlaceholderStateSet;

        osg::ref_ptr<osg::StateSet>             _shadowCastingStateSet;
        osg::ref_ptr<osg::PolygonOffset>        _polygonOffset;
        osg::ref_ptr<osg::Texture2D>            _fallbackBaseTexture;
        osg::ref_ptr<osg::Texture2D>            _fallbackShadowMapTexture;

        std::array<Uniforms, 2>                 _uniforms;
        osg::ref_ptr<osg::Program>              _program;

        bool                                    _enableShadows;
        bool                                    mSetDummyStateWhenDisabled;

        double                                  _splitPointUniformLogRatio = 0.5;
        double                                  _splitPointDeltaBias = 0.0;

        float                                   _polygonOffsetFactor = 1.1f;
        float                                   _polygonOffsetUnits = 4.0f;

        bool                                    _useFrontFaceCulling = true;

        float                                   _shadowFadeStart = 0.0f;

        unsigned int                            _worldMask = ~0u;

        unsigned int                            _shadowUpdateInterval = 1;
        double                                  _shadowReuseMaxAge = 0.040;
        float                                   _shadowSmallFeatureCullingPixelSize = 0.f;
        bool                                    _staggerShadowUpdates = false;
        bool                                    _nearMapEveryFrame = false;
        bool                                    _nearMapCache = false;
        unsigned int                            _nearCacheStaticMask = 0;
        unsigned int                            _nearCacheDynamicMask = 0;
        unsigned int                            _shadowRevision = 1;
        double                                  _frustumExpansionBase = 0.0;
        double                                  _frustumExpansionPerSkip = 0.0;

        bool                                    _occlusionEnabled = false;
        bool                                    _occlusionActive = false;
        unsigned int                            _occlusionTraversalMask = 0;
        osg::ref_ptr<osg::StateSet>             _occlusionStateSet;
        osg::ref_ptr<osg::Texture2D>            _fallbackOcclusionTexture;
        osg::ref_ptr<osg::NodeCallback>         _occlusionCullCallback;
        // the occlusion maps' samplers, applied only while occlusion runs
        std::array<Uniforms, 2>                 _occlusionUniforms;

        class DebugHUD final : public osg::Referenced
        {
        public:
            DebugHUD(int numberOfShadowMapsPerLight);

            void draw(osg::ref_ptr<osg::Texture2D> texture, unsigned int shadowMapNumber, const osg::Matrixd &matrix, osgUtil::CullVisitor& cv);

            void releaseGLObjects(osg::State* state = 0) const;

            void setFrustumVertices(osg::ref_ptr<osg::Vec3Array> vertices, unsigned int traversalNumber);
        protected:
            void addAnotherShadowMap();

            static const int sDebugTextureUnit = 0;

            std::vector<osg::ref_ptr<osg::Camera>> mDebugCameras;
            osg::ref_ptr<osg::Program> mDebugProgram;
            std::vector<osg::ref_ptr<osg::Node>> mDebugGeometry;
            std::vector<osg::ref_ptr<osg::Group>> mFrustumTransforms;
            std::array<std::vector<osg::ref_ptr<osg::Uniform>>, 2> mFrustumUniforms;
            std::array<osg::ref_ptr<osg::Geometry>, 2> mFrustumGeometries;
        };

        osg::ref_ptr<DebugHUD>                  _debugHud;
        std::array<osg::ref_ptr<osg::Program>, GL_ALWAYS - GL_NEVER + 1> _castingPrograms;
        osg::ref_ptr<osg::Program> _opaqueCastingProgram;
        const std::string _shadowsBinName = "ShadowsBin_" + std::to_string(reinterpret_cast<std::uint64_t>(this));
        osg::ref_ptr<osgUtil::RenderBin> _shadowsBin;
        osg::ref_ptr<osg::StateSet> _shadowsBinStateSet;
        const std::string _occlusionBinName = "ShadowOcclusionBin_" + std::to_string(reinterpret_cast<std::uint64_t>(this));
        osg::ref_ptr<osgUtil::RenderBin> _occlusionBin;
        osg::ref_ptr<osg::StateSet> _occlusionBinStateSet;

        bool                                    _lampMode = false;
        bool                                    _lampReplacesCascades = true;
        unsigned int                            _lampCasterMask = ~0u;
        osg::ref_ptr<osg::Texture2D>            _lampColour;
        std::vector<LampTileSpec>               _lampTileSpecs;
        // the tiles drawn this frame: atlas transform of each (view x projection x atlas cell), and its floor
        std::vector<osg::Matrixd>               _lampTileMatrices;
        std::vector<float>                      _lampTileFloors;
        unsigned int                            _lampFrame = ~0u;
        osg::ref_ptr<osg::Texture2D>            _lampAtlas;
        // One render-to-texture camera for the atlas (one framebuffer bind and clear a frame) and a nested camera per
        // tile with its own viewport and casters' bin: six separate passes cost about 2 ms of draw time outdoors.
        osg::ref_ptr<osg::Camera>               _lampAtlasCamera;
        std::vector<osg::ref_ptr<osg::Camera>>  _lampCameras;

        void cullLampStatics(osgUtil::CullVisitor& cv);
        void cullLampStaticFace(osgUtil::CullVisitor& cv, unsigned int slot, unsigned int face);
        struct LampStaticState
        {
            int mLightId = -1;
            osg::Vec3f mPosition;
            float mReach = 0.f;
            osg::observer_ptr<osg::Node> mExclude;
            unsigned int mDrawnFaces = 0; // a bit per face drawn since the slot got its lamp
            unsigned int mStaleFaces = 0; // a bit per drawn face that saw something change since
            bool mDynamic = false;
            osg::Vec3f mFaceOrigin[6]; // where each face was drawn from
            float mFade = 0.f; // how much of its shadow shows: up to 1 once drawn, down to 0 while leaving
        };
        bool                                    _lampStaticMode = false;
        unsigned int                            _lampStaticCasterMask = ~0u;
        std::vector<LampStaticSpec>             _lampStaticSpecs;
        std::vector<LampStaticState>            _lampStaticStates;
        unsigned int                            _lampStaticRefresh = 0; // the next face to refresh (slot x 6 + face)
        std::mutex                              _lampStaticChangesMutex;
        std::vector<osg::BoundingSphere>        _lampStaticChanges; // since the last cull
        unsigned int                            _lampStaticIdleFrames = 0; // frames since static mode went off
        osg::ref_ptr<osg::Texture2D>            _lampStaticAtlas;
        osg::ref_ptr<osg::Texture2D>            _lampStaticColour;
        // one camera per cell of the atlas (slot x 6 + face), its viewport fixed: the draw thread may still be using a
        // camera's viewport from the frame before
        std::vector<osg::ref_ptr<osg::Camera>>  _lampStaticCameras;
    };

}

// NOLINTEND(readability-identifier-naming)

#endif
// clang-format on
