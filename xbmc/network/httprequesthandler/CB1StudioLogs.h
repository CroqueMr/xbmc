/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace CB1::Studio
{
enum class PasteStatus { OK, FAILED, TIMEOUT };
struct PasteResult
{
  PasteStatus status{PasteStatus::FAILED};
  std::string response;
};

// The program and deadline are fixed by the native caller, never HTTP input.
PasteResult RunStudioPaste(std::string_view bytes, const char* program,
                           std::chrono::milliseconds timeout);

class StudioLogStore
{
public:
  using PasteRunner = std::function<PasteResult(std::string_view)>;
  StudioLogStore(std::filesystem::path current, std::filesystem::path previous,
                 PasteRunner paste);
  nlohmann::json Handle(const nlohmann::json& request);

private:
  struct Snapshot
  {
    std::filesystem::path path;
    std::string file, name, bytes, token;
    std::chrono::steady_clock::time_point expires;
  };

  nlohmann::json Prepare(const std::filesystem::path& path);
  nlohmann::json Share(const nlohmann::json& request);

  const std::filesystem::path m_current, m_previous;
  const PasteRunner m_paste;
  std::mutex m_share;
  std::optional<Snapshot> m_snapshot;
  std::chrono::steady_clock::time_point m_shareNext{};
};

// Called only by the authenticated CB1 Studio gateway.
nlohmann::json HandleStudioLogRequest(const nlohmann::json& request);
} // namespace CB1::Studio
