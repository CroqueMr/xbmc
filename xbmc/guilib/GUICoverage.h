// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// A translucent detail painted over an opaque panel must keep the panel
// opaque, even when the HDR compositor compensates standalone GUI alpha.
class CScopedGUICoverage
{
public:
  explicit CScopedGUICoverage(bool enable) : m_previous(m_active)
  {
    m_active = m_active || enable;
  }
  ~CScopedGUICoverage() { m_active = m_previous; }
  CScopedGUICoverage(const CScopedGUICoverage&) = delete;
  CScopedGUICoverage& operator=(const CScopedGUICoverage&) = delete;

  static bool Active() { return m_active; }

private:
  static inline thread_local bool m_active{false};
  const bool m_previous;
};
