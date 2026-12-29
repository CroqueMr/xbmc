"""Probe clip selection in the native M2TS stream scanner."""
import unittest
from test_bluray_menu import ROOT, run_cpp


class BlurayClip(unittest.TestCase):
    def test_scanner_prefers_authored_clip(self):
        cpp = (ROOT / "filesystem/bluray/M2TSParser.cpp").read_text()
        start = cpp.index("if (URIUtils::HasExtension(clipFile", cpp.index("CM2TSParser::GetStreamsFromFile("))
        run_cpp("""
#include <cassert>
#include <string>
struct CFile {
  static inline bool present;
  static bool Exists(const std::string&) {return present;}
};
struct URIUtils {
  static bool HasExtension(const std::string& p, const char* ext){return p.ends_with(ext);}
  static std::string ReplaceExtension(const std::string& p, const char* ext){
    return p.substr(0,p.rfind('.'))+ext;
  }
};
std::string pick(std::string clipFile){
""" + cpp[start:cpp.index("CFile file;", start)] + """
  return clipFile;
}
int main(){
  CFile::present=true;
  assert(pick("STREAM/00045.fmts")=="STREAM/00045.fmts");
  CFile::present=false;
  assert(pick("STREAM/00045.fmts")=="STREAM/00045.m2ts");
  assert(pick("STREAM/00045.m2ts")=="STREAM/00045.m2ts");
  assert(pick("STREAM/00045.ssif")=="STREAM/00045.ssif");
}
""")
