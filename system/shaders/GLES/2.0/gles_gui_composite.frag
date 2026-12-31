/*
 *  Copyright (C) 2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

precision mediump float;
#if __VERSION__ >= 300
in highp vec2 v_tex;
out highp vec4 fragColor;
#define sampleGui texture
#else
varying vec2 v_tex;
#define fragColor gl_FragColor
#define sampleGui texture2D
#endif
uniform highp sampler2D u_samp;       // GUI FBO texture (sRGB, rendered by GUI shaders)
uniform highp sampler2D u_lutDegamma; // sRGB -> linear LUT (IEC 61966-2-1)
uniform sampler2D u_lutTF;      // linear -> PQ LUT (256 entries, sdrPeak baked in)
uniform highp float u_ootfGamma; // HLG OOTF or negative SDR target gamma
                                // PQ: 0.0 (use LUT path instead)
uniform bool u_sdrBT2020;
uniform bool u_unpremultiplyGui;
uniform bool u_mergePQGui;
uniform bool u_inputPQ;         // CB1 subtitle layer already contains BT.2020 PQ.
uniform highp vec2 u_outputRange; // CB1 exact bit-depth scale and black code.
uniform highp float u_playerLedScale;
uniform highp mat3 u_playerLedGui, u_playerLedSubtitles;

// BT.709 -> BT.2020 color space conversion matrix (applied in linear light)
const highp mat3 bt709_to_bt2020 = mat3(
  0.6274,  0.0691,  0.0164,
  0.3293,  0.9195,  0.0880,
  0.0433,  0.0114,  0.8956
);

// Match the 256 LUT samples generated at i / 255.
highp vec3 LutCoord(highp vec3 value)
{
  return value * (255.0 / 256.0) + (0.5 / 256.0);
}

void main()
{
  highp vec4 gui = sampleGui(u_samp, v_tex);

  // Skip pixels the GUI never wrote to. Blend unit would still preserve video
  // bit-exactly via DST*(1-0)+garbage*0=DST, but discard makes it structural
  // and avoids the tone-map math, BO read and BO write for those pixels.
  if (gui.a == 0.0)
    discard;

  if (u_inputPQ)
  {
    if (u_playerLedScale > 0.0)
    {
      highp vec3 q = pow(clamp(gui.rgb / gui.a, 0.0, 1.0), vec3(32.0 / 2523.0));
      highp vec3 l = pow(max(q - 3424.0 / 4096.0, 0.0) /
                          (2413.0 / 128.0 - (2392.0 / 128.0) * q), vec3(16384.0 / 2610.0));
      fragColor = vec4(clamp(u_playerLedSubtitles * l * u_playerLedScale, 0.0, 1.0) * gui.a,
                          gui.a);
      return;
    }
    fragColor = vec4(gui.rgb * u_outputRange.x + gui.a * u_outputRange.y, gui.a);
    return;
  }

  // Convert the native SDR GUI's straight colors before the final SRC_ALPHA blend.
  highp vec3 rgb = (u_unpremultiplyGui || u_mergePQGui) ? clamp(gui.rgb / gui.a, 0.0, 1.0) : gui.rgb;
  // sRGB -> linear via LUT (IEC 61966-2-1 EOTF, replaces inline pow)
  highp vec3 degammaCoord = LutCoord(rgb);
  highp vec3 linear = vec3(
    sampleGui(u_lutDegamma, vec2(degammaCoord.r, 0.5)).r,
    sampleGui(u_lutDegamma, vec2(degammaCoord.g, 0.5)).r,
    sampleGui(u_lutDegamma, vec2(degammaCoord.b, 0.5)).r
  );

  if (u_playerLedScale > 0.0)
  {
    fragColor = vec4(clamp(u_playerLedGui * linear * (0.0203 * u_playerLedScale), 0.0, 1.0),
                     gui.a);
    return;
  }

  // SDR overlays follow the film's gamut before encoding its target gamma.
  if (u_ootfGamma < 0.0)
  {
    if (u_sdrBT2020) linear = bt709_to_bt2020 * linear;
    highp vec3 result = pow(max(linear, vec3(0.0)), vec3(-1.0 / u_ootfGamma));
#if defined(KODI_LIMITED_RANGE)
    if (!u_unpremultiplyGui) result = result * ((235.0 - 16.0) / 255.0) + (16.0 / 255.0);
#endif
    fragColor = vec4(result * u_outputRange.x + u_outputRange.y, gui.a);
    return;
  }

  // BT.709 -> BT.2020 gamut mapping
  linear = bt709_to_bt2020 * linear;

  highp vec3 result;

  if (u_ootfGamma > 0.0)
  {
    // HLG path: direct computation following libplacebo pl_color_delinearize.
    // BT.2100 reference display: 1000 nits. GUI white (linear 1.0) = 203 nits
    // (BT.2408 reference white) should map to 75% HLG signal.
    //
    // Step 1: normalize to display-peak-relative units
    // Step 2: inverse OOTF with 12x prescale for OETF input domain
    // Step 3: HLG OETF (ARIB STD-B67) piecewise: sqrt for <=1, log for >1
    const float csp_max = 1000.0 / 203.0; // display peak in ref-white units
    const float HLG_A = 0.17883277;
    const float HLG_B = 0.28466892;
    const float HLG_C = 0.55991073;

    vec3 scene = linear / csp_max;
    float Y = dot(scene, vec3(0.2627, 0.6780, 0.0593));
    scene *= 12.0 * pow(max(1e-6, Y), (1.0 - u_ootfGamma) / u_ootfGamma);

    // HLG OETF piecewise (threshold at scene-light 1.0)
    vec3 lo = vec3(0.5) * sqrt(max(scene, vec3(0.0)));
    vec3 hi = vec3(HLG_A) * log(max(scene - vec3(HLG_B), vec3(1e-6))) + vec3(HLG_C);
    result = mix(lo, hi, step(vec3(1.0), scene));
  }
  else if (u_unpremultiplyGui)
  {
    // The first linear LUT interval spans almost 0.8 nit. Encode the
    // player-led HDR10 overlay directly at the same 203-nit reference white.
    highp vec3 p = pow(clamp(linear, 0.0, 1.0) * 0.0203, vec3(2610.0 / 16384.0));
    result = pow((3424.0 / 4096.0 + (2413.0 / 128.0) * p) /
                 (1.0 + (2392.0 / 128.0) * p), vec3(2523.0 / 32.0));
  }
  else
  {
    // PQ path: LUT lookup (sdrPeak baked into LUT range)
    highp vec3 tfCoord = LutCoord(linear);
    result = vec3(
      sampleGui(u_lutTF, vec2(tfCoord.r, 0.5)).r,
      sampleGui(u_lutTF, vec2(tfCoord.g, 0.5)).r,
      sampleGui(u_lutTF, vec2(tfCoord.b, 0.5)).r
    );
  }

  // Limited-range encoding at the BO write boundary. Canonical normalized
  // ratios (bit-depth-agnostic in float space; BO write quantizes to the
  // active surface bit depth).
#ifdef KODI_LIMITED_RANGE
  result = result * ((235.0 - 16.0) / 255.0) + (16.0 / 255.0);
#endif

  fragColor = vec4(result * u_outputRange.x + u_outputRange.y, gui.a);
}
