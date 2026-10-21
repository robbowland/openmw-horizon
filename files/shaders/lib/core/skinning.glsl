// GPU skinning, at most four bones per vertex. Each palette entry is a bone's inverse bind matrix times its
// skeleton-space matrix times the skin's transform, so the blend matches SceneUtil::RigGeometry's CPU skinning.
attribute vec4 aBoneIndex;
attribute vec4 aBoneWeight;
uniform mat4 bonePalette[64];

mat4 skinMatrix()
{
    return aBoneWeight.x * bonePalette[int(aBoneIndex.x)] + aBoneWeight.y * bonePalette[int(aBoneIndex.y)]
        + aBoneWeight.z * bonePalette[int(aBoneIndex.z)] + aBoneWeight.w * bonePalette[int(aBoneIndex.w)];
}
