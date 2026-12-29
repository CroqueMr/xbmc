/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "NativeToneCurve.h"
#include "cores/VideoPlayer/CB1AdvancedTone.h"
#include "utils/SDROutputGamut.h"
#include <libplacebo/tone_mapping.h>
#include <algorithm>
#include <array>
#include <cstring>
#include <utility>
#include <vector>

namespace
{
constexpr GLuint LUT_UNIT = 5; // YUV 0–2, scaling 3, dither 4.
bool SupportsLuts(GLsizei width, GLuint highestUnit)
{
    GLint extensions{}, maxTexture{}, units{};
    glGetIntegerv(GL_NUM_EXTENSIONS, &extensions);
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTexture);
    glGetIntegerv(GL_MAX_TEXTURE_IMAGE_UNITS, &units);
    for (GLint i = 0; i < extensions; ++i) {
        const auto *name = reinterpret_cast<const char *>(glGetStringi(GL_EXTENSIONS, i));
        if (name && std::strcmp(name, "GL_OES_texture_float_linear") == 0)
            return maxTexture >= width && units > static_cast<GLint>(highestUnit);
    }
    return false;
}

bool Upload(GLuint& texture, GLuint unit, GLenum internal, GLenum format,
            GLsizei width, const float* data)
{
    if (glGetError() != GL_NO_ERROR)
        return false;
    glGenTextures(1, &texture);
    if (!texture)
        return false;
    glActiveTexture(GL_TEXTURE0 + unit);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexStorage2D(GL_TEXTURE_2D, 1, internal, width, 1);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, 1, format, GL_FLOAT, data);
    glBindTexture(GL_TEXTURE_2D, 0);
    glActiveTexture(GL_TEXTURE0);
    return glGetError() == GL_NO_ERROR;
}
}

NativeToneCurve::~NativeToneCurve()
{
    for (const auto texture:m_textures)
        if (texture)
            glDeleteTextures(1, &texture);
}

bool NativeToneCurve::Prepare(Shaders::GLES::NativeCurveDomain domain,
                              const pl_cb1_luminance_curve& profile,
                              const pl_cb1_hdr_mapping& base)
{
    using Shaders::GLES::NativeCurveDomain;
    if (domain == NativeCurveDomain::None)
        return false;
    const bool hdr = domain != NativeCurveDomain::Sdr709;
    const float sourcePeak = hdr ? 10000.0f : 100.0f;
    const float peak = domain == NativeCurveDomain::Hlg2020 ? 1000.0f : sourcePeak;
    const auto* p=profile.processing;
    if (!pl_cb1_processing_valid(p) || !pl_cb1_quick_tone_matches_peak(p, peak))
        return false;
    // The principal operator is defined in libplacebo's IPT path, not this native luma gain.
    if (pl_cb1_processing_value(p,PL_CB1_TWEAK_MAPPING) ||
        (profile.count && (profile.count < 2 || profile.count > 16 ||
         profile.source[profile.count - 1] != sourcePeak || profile.output[profile.count - 1] > peak)))
        return false;

    // Stage complete replacement resources. Failure leaves the accepted object intact.
    NativeToneCurve next;
    pl_tone_map_params tone{};
    tone.constants = {PL_TONE_MAP_CONSTANTS};
    tone.input_scaling = tone.output_scaling = PL_HDR_PQ;
    tone.input_max = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, sourcePeak);
    tone.output_max = pl_hdr_rescale(PL_HDR_NITS, PL_HDR_PQ, peak);
    next.m_peakNorm = pl_hdr_rescale(PL_HDR_PQ, PL_HDR_NORM, tone.output_max);
    next.m_inversePeakPQ = 1.0f / tone.output_max;
    const auto *prim = pl_raw_primaries_get(hdr ? PL_COLOR_PRIM_BT_2020 : PL_COLOR_PRIM_BT_709);
    const auto xyz = pl_get_rgb2xyz_matrix(prim);
    std::copy_n(xyz.m[1], 3, next.m_luma);

    next.m_stages[0]=pl_cb1_hdr_mapping_active(base) || pl_cb1_processing_luma_active(p);
    next.m_stages[1]=pl_cb1_processing_scalar_stage_active(p,PL_CB1_COLOR_MASK);
    next.m_stages[2]=pl_cb1_processing_scalar_stage_active(p,PL_CB1_CALIBRATION_MASK);
    next.m_stages[3]=p && p->lut_count;
    if (profile.count) {
        std::array<float, PL_CB1_DISPLAY_LUT_ENTRIES> gain;
        const auto status = pl_cb1_display_curve_lut(gain.data(), gain.size(), &profile, &tone);
        if (status == PL_CB1_DISPLAY_LUT_INVALID)
            return false;
        if (status == PL_CB1_DISPLAY_LUT_READY &&
            (!SupportsLuts(gain.size(), LUT_UNIT) ||
             !Upload(next.m_textures[0], LUT_UNIT, GL_R32F, GL_RED, gain.size(), gain.data())))
            return false;
    }
    if (next.m_stages[0]) {
        // Luminance uses the same fourth-root grid as libplacebo; calibration
        // is evaluated analytically to avoid sampling across the black cutoff.
        if (!SupportsLuts(PL_CB1_LUT_MAX, LUT_UNIT+1))
            return false;
        std::array<float, PL_CB1_LUT_MAX> scalar;
        for (unsigned i=0;i<PL_CB1_LUT_MAX;i++) {
            const float u=static_cast<float>(i)/(PL_CB1_LUT_MAX-1);
            const float x = u*u*u*u;
            scalar[i]=CB1::ToneCurves::SampleNativeBaseLuma(base, p, x, peak, profile.adaptive);
        }
        if (!Upload(next.m_textures[1],LUT_UNIT+1,GL_R32F,GL_RED,PL_CB1_LUT_MAX,scalar.data()))
            return false;
    }
    if (next.m_stages[2]) {
        for (unsigned c=0;c<3;c++) {
            next.m_calibration[c]=pl_cb1_processing_value(p,static_cast<pl_cb1_tweak>(PL_CB1_TWEAK_RED_GAIN+c));
            next.m_calibration[3+c]=pl_cb1_processing_value(p,static_cast<pl_cb1_tweak>(PL_CB1_TWEAK_RED_OFFSET+c));
        }
        next.m_calibration[6]=pl_cb1_processing_value(p,PL_CB1_TWEAK_WHITE_LEVEL);
        next.m_calibration[7]=pl_cb1_processing_value(p,PL_CB1_TWEAK_BLACK_LEVEL);
        next.m_calibration[8]=1.0f/pl_cb1_processing_value(p,PL_CB1_TWEAK_GAMMA);
    }
    if (next.m_stages[1])
        for (unsigned i=0;i<15;i++)
            next.m_values[i]=pl_cb1_processing_value(p,static_cast<pl_cb1_tweak>(PL_CB1_TWEAK_SATURATION+i));
    if (next.m_stages[3]) {
        // Do not bake .cube data into the fourth-root scalar grid. Each row must
        // retain its exact coordinate in the advertised per-channel input domain.
        if (!SupportsLuts(p->lut_count,LUT_UNIT+2))
            return false;
        std::vector<float> imported(4*p->lut_count,1.0f);
        for (unsigned i=0;i<p->lut_count;i++)
            std::copy_n(p->lut+3*i,3,imported.data()+4*i);
        if (!Upload(next.m_textures[2],LUT_UNIT+2,GL_RGBA32F,GL_RGBA,p->lut_count,imported.data()))
            return false;
        std::copy_n(p->lut_min,3,next.m_importedMin);
        std::copy_n(p->lut_max,3,next.m_importedMax);
        next.m_importedSize=p->lut_count;
    }
    std::swap(m_textures,next.m_textures);
    std::copy_n(next.m_stages,4,m_stages);
    std::copy_n(next.m_values,16,m_values);
    std::copy_n(next.m_calibration,9,m_calibration);
    std::copy_n(next.m_importedMin,3,m_importedMin);
    std::copy_n(next.m_importedMax,3,m_importedMax);
    m_importedSize=next.m_importedSize;
    m_dynamicCap = pl_cb1_dynamic_mapping(base.mode) ?
        base.target_peak / PL_COLOR_SDR_WHITE * (pl_cb1_mapping_limits_output(base) ? 1 : -1) : 0;
    m_peakNorm=next.m_peakNorm;
    m_inversePeakPQ=next.m_inversePeakPQ;
    std::copy_n(next.m_luma,3,m_luma);
    return true;
}

bool NativeToneCurve::Link(unsigned program, bool limited, int outputBits) const
{
    // Called after linking the corrected variant and on each accepted profile revision.
    if (!program)
        return false;
    GLint linked{}, prior{};
    glGetProgramiv(program, GL_LINK_STATUS, &linked);
    if (!linked)
        return false;
    if (Neutral())
        return true;
    const GLint lut = glGetUniformLocation(program, "cb1Gain");
    const GLint luma = glGetUniformLocation(program, "cb1Luma");
    const GLint peaks = glGetUniformLocation(program, "cb1Peaks");
    const GLint range = glGetUniformLocation(program, "cb1Range");
    const GLint hasCurve=glGetUniformLocation(program,"cb1HasCurve");
    const GLint stages=glGetUniformLocation(program,"cb1Stages");
    const GLint scalar=glGetUniformLocation(program,"cb1Scalar");
    const GLint colors=glGetUniformLocation(program,"cb1Values[0]");
    const GLint gain=glGetUniformLocation(program,"cb1CalibrationGain");
    const GLint offset=glGetUniformLocation(program,"cb1CalibrationOffset");
    const GLint levels=glGetUniformLocation(program,"cb1CalibrationLevels");
    const GLint imported=glGetUniformLocation(program,"cb1Imported");
    const GLint minimum=glGetUniformLocation(program,"cb1ImportedMin");
    const GLint maximum=glGetUniformLocation(program,"cb1ImportedMax");
    const GLint size=glGetUniformLocation(program,"cb1ImportedSize");
    const GLint cap=glGetUniformLocation(program,"cb1DynamicCap");
    if (lut < 0 || luma < 0 || peaks < 0 || range < 0 || hasCurve < 0 ||
        stages < 0 || scalar < 0 || colors < 0 || gain < 0 || offset < 0 || levels < 0 || imported < 0 ||
        minimum < 0 || maximum < 0 || size < 0)
        return false;
    glGetIntegerv(GL_CURRENT_PROGRAM, &prior);
    glUseProgram(program);
    glUniform1i(lut, LUT_UNIT);
    glUniform3fv(luma, 1, m_luma);
    glUniform2f(peaks, m_peakNorm, m_inversePeakPQ);
    // Native CConvertMatrix::GetYuvMat uses normalized ten-bit endpoints.
    const auto [span, black] = KODI::UTILS::SDROutputRange(limited, outputBits);
    glUniform2f(range, span, black);
    glUniform1f(hasCurve,m_textures[0]!=0);
    glUniform4fv(stages,1,m_stages);
    glUniform1i(scalar,LUT_UNIT+1);
    glUniform4fv(colors,4,m_values);
    glUniform3fv(gain,1,m_calibration);
    glUniform3fv(offset,1,m_calibration+3);
    glUniform3fv(levels,1,m_calibration+6);
    glUniform1i(imported,LUT_UNIT+2);
    glUniform3fv(minimum,1,m_importedMin);
    glUniform3fv(maximum,1,m_importedMax);
    glUniform1f(size,m_importedSize);
    if (cap >= 0)
        glUniform1f(cap,m_dynamicCap);
    // A previous program can have been deleted while still current during a
    // domain change; its name ceases to exist as soon as we bind this one.
    glUseProgram(prior && glIsProgram(prior) ? prior : 0);
    return glGetError() == GL_NO_ERROR;
}

void NativeToneCurve::Bind() const
{
    for (unsigned i=0;i<m_textures.size();i++) {
        if (!m_textures[i]) continue;
        glActiveTexture(GL_TEXTURE0 + LUT_UNIT+i);
        glBindTexture(GL_TEXTURE_2D, m_textures[i]);
        glBindSampler(LUT_UNIT+i, 0);
    }
    glActiveTexture(GL_TEXTURE0);
}

void NativeToneCurve::Unbind() const
{
    for (unsigned i=0;i<m_textures.size();i++) {
        if (!m_textures[i]) continue;
        glActiveTexture(GL_TEXTURE0 + LUT_UNIT+i);
        glBindTexture(GL_TEXTURE_2D, 0);
    }
    glActiveTexture(GL_TEXTURE0);
}
