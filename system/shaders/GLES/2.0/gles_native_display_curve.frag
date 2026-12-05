/* SPDX-License-Identifier: GPL-2.0-or-later */
precision highp float;
uniform highp vec2 cb1Range;
uniform highp sampler2D cb1Gain;
uniform highp vec3 cb1Luma;
uniform highp vec2 cb1Peaks;
#ifdef CB1_NATIVE_PROCESSING
uniform highp float cb1HasCurve, cb1DynamicCap;
uniform highp vec4 cb1Stages;
uniform highp sampler2D cb1Scalar;
uniform highp vec4 cb1Values[4];
uniform highp vec3 cb1CalibrationGain, cb1CalibrationOffset, cb1CalibrationLevels;
uniform highp sampler2D cb1Imported;
uniform highp vec3 cb1ImportedMin, cb1ImportedMax;
uniform highp float cb1ImportedSize;

// Same normalized linear stages and texture coordinates as libplacebo.
// The shader's RGB is still in the native circuit's nits / 203 domain.
highp vec3 cb1NativeProfile(highp vec3 rgb)
{
    rgb /= cb1Peaks.x;
    float y=0.0;
    vec3 chroma=vec3(0.0), bound=vec3(0.0);
    if (cb1Stages.x>0.5 || cb1Stages.y>0.5)
    {
        y=clamp(dot(rgb,cb1Luma),0.0,1.0);
        chroma=rgb-y;
        bound=max(chroma/max(1.0-y,1e-10),-chroma/max(y,1e-10));
        rgb=vec3(y)+chroma/max(1.0,max(bound.x,max(bound.y,bound.z)));
    }
    if (cb1Stages.x>0.5)
    {
        float u=sqrt(sqrt(y));
        float mapped=texture2D(cb1Scalar,vec2((4095.0*u+0.5)/4096.0,0.5)).r;
        chroma=y>0.0?(rgb-y)*(mapped/y):vec3(0.0);
        bound=max(chroma/max(1.0-mapped,1e-10),-chroma/max(mapped,1e-10));
        rgb=vec3(mapped)+chroma/max(1.0,max(bound.x,max(bound.y,bound.z)));
    }
    if (cb1Stages.y>0.5)
        rgb=cb1_processing_color(rgb,cb1Luma,cb1Values[0],cb1Values[1],cb1Values[2],cb1Values[3]);
    if (cb1Stages.z>0.5)
        rgb=cb1_processing_calibration(rgb,cb1CalibrationGain,cb1CalibrationOffset,cb1CalibrationLevels);
    if (cb1Stages.w>0.5)
    {
        vec3 u=clamp((rgb-cb1ImportedMin)/(cb1ImportedMax-cb1ImportedMin),0.0,1.0);
        u=((cb1ImportedSize-1.0)*u+0.5)/cb1ImportedSize;
        rgb=vec3(texture2D(cb1Imported,vec2(u.x,0.5)).r,
                 texture2D(cb1Imported,vec2(u.y,0.5)).g,
                 texture2D(cb1Imported,vec2(u.z,0.5)).b);
    }
    return rgb*cb1Peaks.x;
}
#endif

highp float cb1LumaPQ(highp float luma)
{
    float v = pow(max(luma, 0.0), 0.1593017578125);
    v = 1.0 - 0.1640625 * (1.0 - v) / (1.0 + 18.6875 * v);
    float v2=v*v, v4=v2*v2, v8=v4*v4, v16=v8*v8, v32=v16*v16, v64=v32*v32;
    return ((v64*v8)*v4)*v2*pow(v,0.84375);
}

#ifdef CB1_NATIVE_HLG
// BT.2100 HLG, 1000-nit reference display. Keep target-relative light for the shared LUT.
highp float cb1HlgScene(highp float signal)
{
    return signal <= 0.5 ? 4.0 * signal * signal :
        exp((signal - 0.55991073) / 0.17883277) + 0.28466892;
}

highp float cb1HlgSignal(highp float scene)
{
    return scene <= 1.0 ? 0.5 * sqrt(max(scene, 0.0)) :
        0.17883277 * log(scene - 0.28466892) + 0.55991073;
}
#endif

// rangeCode = normalized span and black offset already present in Kodi's film RGB.
highp vec4 cb1NativeCorrect(highp vec4 color, highp vec2 rangeCode)
{
    color.rgb = (color.rgb - vec3(rangeCode.y)) / rangeCode.x;
    vec3 rgb = max(color.rgb, 0.0);
#ifdef CB1_NATIVE_PQ
        rgb = pow(min(rgb,1.0),vec3(1.0/78.84375));
        rgb = max(rgb - 0.8359375,0.0) / (18.8515625 - 18.6875*rgb);
        rgb = pow(rgb,vec3(1.0/0.1593017578125));
        rgb *= vec3(49.26108374384236);
#elif defined(CB1_NATIVE_HLG)
        rgb = vec3(cb1HlgScene(rgb.r), cb1HlgScene(rgb.g), cb1HlgScene(rgb.b)) / 12.0;
        rgb *= (1000.0/203.0) * pow(max(dot(cb1Luma, rgb), 0.0), 0.2);
#else
        rgb = pow(rgb,vec3(2.4)) * 0.4926108419895172;
#endif
#ifdef CB1_NATIVE_PROCESSING
    if (cb1HasCurve>0.5)
#endif
    {
        float pq = cb1LumaPQ(dot(rgb,cb1Luma) * (203.0/10000.0));
        float u = clamp(pq*cb1Peaks.y,0.0,1.0);
        float gain = texture2D(cb1Gain,vec2((4095.0*u+0.5)/4096.0,0.5)).r;
        rgb *= min(gain,cb1Peaks.x/max(max(max(rgb.r,rgb.g),rgb.b),1e-8));
    }
#ifdef CB1_NATIVE_PROCESSING
    if (any(greaterThan(cb1Stages,vec4(0.5))))
        rgb=cb1NativeProfile(rgb);
    if (cb1DynamicCap > 0.0)
        rgb *= min(1.0, cb1DynamicCap / max(max(rgb.r,rgb.g),max(rgb.b,1e-8)));
#endif
#ifdef CB1_NATIVE_PQ
        rgb = max(rgb,0.0) * (1.0/49.261085510253906);
        rgb = pow(rgb,vec3(0.1593017578125));
        rgb = (0.8359375+18.8515625*rgb)/(1.0+18.6875*rgb);
        rgb = pow(rgb,vec3(78.84375));
#elif defined(CB1_NATIVE_HLG)
        rgb *= 203.0/1000.0;
        rgb *= 12.0 * pow(max(1e-6, dot(cb1Luma, rgb)), -1.0/6.0);
        rgb = vec3(cb1HlgSignal(rgb.r), cb1HlgSignal(rgb.g), cb1HlgSignal(rgb.b));
#else
        rgb = pow(max(rgb,0.0)*(203.0/100.0),vec3(1.0/2.4));
#endif
    color.rgb = rgb*rangeCode.x+rangeCode.y;
    return color;
}
precision mediump float;
