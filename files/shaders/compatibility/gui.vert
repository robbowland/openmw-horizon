#version 120

varying vec2 diffuseMapUV;
varying vec4 passColor;

void main()
{
    // Identity on the screen's GUI camera; a GUI layer drawn into a texture flips its rows.
    gl_Position = gl_ModelViewProjectionMatrix * vec4(gl_Vertex.xyz, 1.0);
    diffuseMapUV = gl_MultiTexCoord0.xy;
    passColor = gl_Color;
}
