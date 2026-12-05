/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
#include "network/httprequesthandler/IHTTPRequestHandler.h"
#include <cstdint>
#include <string>
class CHTTPStudioHandler : public IHTTPRequestHandler
{
public:
  CHTTPStudioHandler() = default;
  IHTTPRequestHandler* Create(const HTTPRequest& request) const override
  { return new CHTTPStudioHandler(request); }
  bool CanHandleRequest(const HTTPRequest& request) const override;
  static bool MatchesPath(const std::string& path);
  static int Preflight(const HTTPRequest& request);
  static void ServiceOwnerCommands();
  static void SetOwnerAccess(bool allowed);
  static uint64_t AccessEpoch();
  int GetPriority() const override { return 6; }
  MHD_RESULT HandleRequest() override;
  HttpResponseRanges GetResponseData() const override;
protected:
  explicit CHTTPStudioHandler(const HTTPRequest& request):IHTTPRequestHandler(request) {}
  bool appendPostData(const char* data,size_t size) override;
private:
  MHD_RESULT Reply(std::string response,const char* type,int status=MHD_HTTP_OK);
  std::string m_body,m_data;
  CHttpResponseRange m_range;
};
