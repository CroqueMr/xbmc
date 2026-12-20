/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "VideoShaders/NativeCurveDomain.h"
#include "cores/VideoPlayer/CB1PeakExpansion.h"
#include <GLES3/gl3.h>
#include <array>
#include <libplacebo/shaders/colorspace.h>

// Own each candidate on the render EGL context. Destroy it on that same context.
class NativeToneCurve
{
public:
    explicit NativeToneCurve(uint64_t resourceRevision = 0) : m_resourceRevision(resourceRevision) {}
    NativeToneCurve(const NativeToneCurve&) = delete;
    NativeToneCurve& operator=(const NativeToneCurve&) = delete;
    ~NativeToneCurve();
    bool Prepare(Shaders::GLES::NativeCurveDomain domain, const pl_cb1_luminance_curve& profile,
                 const pl_cb1_hdr_mapping& base = {});
    uint64_t ResourceRevision() const { return m_resourceRevision; }
    bool Neutral() const { return !m_textures[0] && !m_stages[0] && !m_stages[1] && !m_stages[2] && !m_stages[3]; }
    bool Link(unsigned program, bool limited = false, int outputBits = 10) const;
    void Bind() const;
    void Unbind() const;
private:
    // Authored curve, optional luminance correction, exact imported LUT.
    const uint64_t m_resourceRevision;
    std::array<GLuint,3> m_textures{};
    float m_stages[4]{}, m_values[16]{};
    float m_calibration[9]{};
    float m_importedMin[3]{}, m_importedMax[3]{}, m_importedSize{};
    float m_peakNorm{}, m_inversePeakPQ{}, m_dynamicCap{};
    float m_luma[3]{};
};
