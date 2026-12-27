/* probe_box.glsl -- How much a box probe counts at a point (local patch 64, see patches.md).
 *
 * Needs ubo/env.glsl.
 */

// 1 inside its box, falling to 0 over `fade` outside it. local: P from the box's middle, along its axes
float E_ProbeBoxWeight(E_ProbeBox probe, vec3 local)
{
    vec3 outside = max(abs(local) - probe.halfSize.xyz, vec3(0.0));
    float weight = clamp(1.0 - length(outside) * probe.center.w, 0.0, 1.0);
    return weight * weight * (3.0 - 2.0 * weight) * probe.halfSize.w;
}

vec3 E_ProbeBoxLocal(E_ProbeBox probe, vec3 P)
{
    vec3 rel = P - probe.center.xyz;
    return vec3(dot(rel, probe.axisX.xyz), dot(rel, probe.axisY.xyz), dot(rel, cross(probe.axisX.xyz, probe.axisY.xyz)));
}

// How much of a point's reflection the box probes give together
float E_ProbeBoxCover(vec3 P)
{
    float open = 1.0;
    for (int i = 0; i < uNumProbeBoxes && open > 0.001; ++i)
    {
        open *= 1.0 - E_ProbeBoxWeight(uProbeBoxes[i], E_ProbeBoxLocal(uProbeBoxes[i], P));
    }
    return 1.0 - open;
}
