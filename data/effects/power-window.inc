// OBS Fang Effects. Copyright (C) 2026 Design Buff LLC.
// GPL-3.0-or-later with the additional terms in ADDITIONAL-TERMS.
// SPDX-License-Identifier: GPL-3.0-or-later
//
// Power window shape, shared by Power Blur (power-blur.effect) and the
// Power Key's safety box (power-key.effect): a rectangle with rounded corners
// or an ellipse, rotated, with Resolve style inner and outer feather. All
// lengths in output pixels. Set by src/power-window.c.

uniform float2 frame_size;
uniform float2 mask_center;
uniform float2 mask_half;
uniform float2 mask_rot;       // cos(angle), sin(angle)
uniform float mask_round;      // corner radius for the rectangle
uniform float feather_in;      // soft falloff inside the edge
uniform float feather_out;     // soft falloff outside the edge
uniform int mask_shape;        // 0 rectangle, 1 ellipse

float sd_round_box(float2 p, float2 b, float r)
{
	float2 q = abs(p) - b + float2(r, r);
	return length(max(q, float2(0.0, 0.0))) + min(max(q.x, q.y), 0.0) - r;
}

// Close approximation of the signed distance to an ellipse. Exact on the axes
// and good enough near the edge, which is where the feather lives.
float sd_ellipse(float2 p, float2 ab)
{
	float2 r = max(ab, float2(0.001, 0.001));
	float k0 = length(p / r);
	float k1 = length(p / (r * r));
	return (k1 > 0.00001) ? (k0 * (k0 - 1.0) / k1) : -min(r.x, r.y);
}

// Pixel position in the shape's own frame: centred and unrotated.
float2 mask_local(float2 px)
{
	float2 d = px - mask_center;
	return float2(d.x * mask_rot.x + d.y * mask_rot.y,
		      -d.x * mask_rot.y + d.y * mask_rot.x);
}

// Signed distance in pixels: negative inside the shape, positive outside.
float shape_distance(float2 p)
{
	if (mask_shape == 1)
		return sd_ellipse(p, mask_half);

	return sd_round_box(p, mask_half, mask_round);
}

float mask_distance(float2 px)
{
	return shape_distance(mask_local(px));
}

// Resolve style softness: fully on at `feather_in` pixels inside the edge,
// fully off at `feather_out` pixels outside it.
float mask_weight(float d)
{
	float a = -feather_in;
	float b = feather_out;

	if (b - a < 0.0001)
		return (d <= 0.0) ? 1.0 : 0.0;

	return 1.0 - smoothstep(a, b, d);
}

// 1 inside the shape, 0 outside, feathered, at a UV position.
float window_weight(float2 uv)
{
	return mask_weight(mask_distance(uv * frame_size));
}
