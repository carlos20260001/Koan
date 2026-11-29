// Copyright 2026, Koan contributors. All rights reserved.
// Distributed under the terms of the MIT License.
#version 450

// GLTeapot's look: its red material under the two lights it turns on
// (ObjectView::AttachedToWindow), lit as fixed-function OpenGL does it --
// directional lights fixed to the eye, the viewer at infinity, GL's 0.2
// global ambient, and colours written as they are (no sRGB encoding).

layout(location = 0) in vec3 worldNormal;
layout(location = 1) in vec3 worldPosition;

layout(location = 0) out vec4 outColor;

// GLObject.cpp, materials[4] (red); shininess 0.6 * 128.
const vec3 kAmbient = vec3(0.1745, 0.03175, 0.03175);
const vec3 kDiffuse = vec3(0.61424, 0.10136, 0.10136);
const vec3 kSpecular = vec3(0.727811, 0.626959, 0.626959);
const float kShininess = 0.6 * 128.0;

// Light 0: white, from (0, 3, 3). Light 1: blue, from (-3, -3, 3). Both
// with dim white (0.25) ambient.
const vec3 kLightDirection[2] = vec3[2](
	normalize(vec3(0.0, 3.0, 3.0)), normalize(vec3(-3.0, -3.0, 3.0)));
const vec3 kLightColor[2] = vec3[2](vec3(1.0), vec3(0.0, 0.0, 1.0));
const vec3 kLightAmbient = vec3(0.25);
const vec3 kGlobalAmbient = vec3(0.2);
const vec3 kViewer = vec3(0.0, 0.0, 1.0);

void main()
{
	vec3 normal = normalize(worldNormal);
	// The model's normals face either way: light the side that is seen.
	if (dot(normal, kViewer) < 0.0)
		normal = -normal;

	vec3 color = kGlobalAmbient * kAmbient;
	for (int i = 0; i < 2; i++) {
		vec3 light = kLightDirection[i];
		float diffuse = dot(normal, light);
		color += kLightAmbient * kAmbient;
		if (diffuse > 0.0) {
			color += diffuse * kLightColor[i] * kDiffuse;
			vec3 halfway = normalize(light + kViewer);
			float specular = pow(max(dot(normal, halfway), 0.0), kShininess);
			color += specular * kLightColor[i] * kSpecular;
		}
	}
	outColor = vec4(min(color, vec3(1.0)), 1.0);
}
