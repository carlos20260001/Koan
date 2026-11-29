// Copyright 2026, Koan contributors. All rights reserved.
// Distributed under the terms of the MIT License.
#version 450

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;

layout(push_constant) uniform Transform {
	mat4 clip;		// projection * view * model
	mat4 model;
} transform;

layout(location = 0) out vec3 worldNormal;
layout(location = 1) out vec3 worldPosition;

void main()
{
	worldPosition = (transform.model * vec4(inPosition, 1.0)).xyz;
	worldNormal = mat3(transform.model) * inNormal;
	gl_Position = transform.clip * vec4(inPosition, 1.0);
}
